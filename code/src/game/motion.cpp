#include "motion.hpp"

#include <e33/net/serialize.hpp>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <utility>

namespace e33::game::motion
{

namespace
{

template<typename Stream, typename V> bool vector(Stream& s, V& v)
{
	return s.f32(v.x) && s.f32(v.y) && s.f32(v.z);
}

template<typename Stream, typename R> bool rotator(Stream& s, R& r)
{
	return s.f32(r.pitch) && s.f32(r.yaw) && s.f32(r.roll);
}

template<typename Stream, typename C> bool color(Stream& s, C& c)
{
	return s.f32(c.r) && s.f32(c.g) && s.f32(c.b) && s.f32(c.a);
}

template<typename Stream> bool flag(Stream& s, bool& value)
{
	std::uint8_t byte = value ? 1 : 0;
	if (!s.u8(byte) || byte > 1)
	{
		return false;
	}
	value = byte != 0;
	return true;
}

// -1, 0 or 1 in one byte
template<typename Stream> bool sign(Stream& s, std::int8_t& value)
{
	auto byte = static_cast<std::uint8_t>(value);
	if (!s.u8(byte) || (byte > 1 && byte != 0xFF))
	{
		return false;
	}
	value = static_cast<std::int8_t>(byte);
	return true;
}

template<typename Stream> bool serialize(Stream& s, PresenceSample& p)
{
	return s.u64(p.map) && s.enumeration(p.state) && p.state <= Presence::riding;
}

template<typename Stream> bool serialize(Stream& s, MotionSample& m)
{
	return vector(s, m.location) && rotator(s, m.rotation) && vector(s, m.velocity) && vector(s, m.acceleration)
		   && s.f32(m.control_pitch) && s.f32(m.control_yaw) && s.u8(m.movement_mode) && s.u8(m.custom_mode)
		   && s.u8(m.gait) && s.u8(m.stance) && s.u8(m.rotation_mode) && s.u8(m.overlay) && s.u8(m.movement_state)
		   && s.u8(m.movement_action) && s.u8(m.teleports);
}

template<typename Stream> bool serialize(Stream& s, PoseSample& p)
{
	return s.u64(p.montage) && s.f32(p.montage_position) && s.f32(p.montage_rate) && s.u8(p.climbing_state)
		   && s.u8(p.climbing_direction) && s.f32(p.climbing_distance) && s.f32(p.climbing_time)
		   && s.u8(p.rope_direction) && s.u8(p.rope_step) && s.f32(p.ik_alpha) && flag(s, p.exploration_attack)
		   && flag(s, p.grapple_rope) && vector(s, p.grapple_location) && s.enumeration(p.rider_mode)
		   && p.rider_mode <= RiderMode::fly && sign(s, p.fly_input);
}

template<typename Stream> bool serialize(Stream& s, AimSample& a)
{
	return s.enumeration(a.ring) && a.ring <= Ring::trail && flag(s, a.coloured) && color(s, a.colour)
		   && s.f32(a.rotation_rate) && s.f32(a.glow) && s.u8(a.shots) && flag(s, a.hit) && vector(s, a.location)
		   && vector(s, a.direction) && color(s, a.shot_colour);
}

template<typename Stream> bool serialize(Stream& s, EnemySample& e)
{
	return s.u64(e.stamp_us) && vector(s, e.location) && s.f32(e.yaw) && s.f32(e.yaw_rate) && vector(s, e.velocity)
		   && s.u8(e.ai_state) && e.ai_state <= max_ai_state && s.u8(e.idle_state) && flag(s, e.stunned)
		   && s.u8(e.encounter) && s.u8(e.roaming) && s.u64(e.montage) && s.f32(e.montage_position)
		   && s.f32(e.montage_rate);
}

template<typename T> std::vector<std::byte> write(T sample)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	serialize(writer, sample);
	return out;
}

template<typename T> std::optional<T> read(std::span<const std::byte> bytes)
{
	net::Reader reader(bytes);
	T sample;
	if (!serialize(reader, sample) || !reader.at_end())
	{
		return std::nullopt;
	}
	return sample;
}

float lerp(float a, float b, float s) noexcept
{
	return a + (b - a) * s;
}

// From `a` to `b` along the shortest arc, in degrees.
float angle_delta(float a, float b) noexcept
{
	return std::fmod(std::fmod(b - a, 360.0f) + 540.0f, 360.0f) - 180.0f;
}

float lerp_angle(float a, float b, float s) noexcept
{
	return a + angle_delta(a, b) * s;
}

float wrap_angle(float a) noexcept
{
	return std::remainder(a, 360.0f);
}

Vector lerp(const Vector& a, const Vector& b, float s) noexcept
{
	return { lerp(a.x, b.x, s), lerp(a.y, b.y, s), lerp(a.z, b.z, s) };
}

// The location on the cubic through both samples with their velocities; `span_s` is the time between them.
float hermite(float p0, float v0, float p1, float v1, float s, float span_s) noexcept
{
	const float s2 = s * s;
	const float s3 = s2 * s;
	return (2 * s3 - 3 * s2 + 1) * p0 + (s3 - 2 * s2 + s) * span_s * v0 + (-2 * s3 + 3 * s2) * p1
		   + (s3 - s2) * span_s * v1;
}

MotionSample interpolate(const MotionSample& a, const MotionSample& b, float s, float span_s)
{
	MotionSample out = a;
	out.location = { hermite(a.location.x, a.velocity.x, b.location.x, b.velocity.x, s, span_s),
		hermite(a.location.y, a.velocity.y, b.location.y, b.velocity.y, s, span_s),
		hermite(a.location.z, a.velocity.z, b.location.z, b.velocity.z, s, span_s) };
	out.rotation = { lerp_angle(a.rotation.pitch, b.rotation.pitch, s), lerp_angle(a.rotation.yaw, b.rotation.yaw, s),
		lerp_angle(a.rotation.roll, b.rotation.roll, s) };
	out.velocity = lerp(a.velocity, b.velocity, s);
	out.acceleration = lerp(a.acceleration, b.acceleration, s);
	out.control_pitch = lerp_angle(a.control_pitch, b.control_pitch, s);
	out.control_yaw = lerp_angle(a.control_yaw, b.control_yaw, s);
	return out;
}

float seconds(std::uint64_t us) noexcept
{
	return static_cast<float>(static_cast<double>(us) / 1e6);
}

// A client's host time is its clock estimate, which may step back
std::uint64_t elapsed(std::uint64_t from_us, std::uint64_t to_us) noexcept
{
	return to_us > from_us ? to_us - from_us : 0;
}

// The first sample stamped after `t`.
template<typename D> auto after(const D& samples, std::uint64_t t)
{
	return std::ranges::upper_bound(samples, t, {}, &D::value_type::stamp_us);
}

float distance(const Vector& a, const Vector& b) noexcept
{
	const float dx = a.x - b.x;
	const float dy = a.y - b.y;
	const float dz = a.z - b.z;
	return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// The other fields as `a`'s: the latest at or before the time shown.
EnemySample interpolate(const EnemySample& a, const EnemySample& b, float s, float span_s)
{
	EnemySample out = a;
	out.location = { hermite(a.location.x, a.velocity.x, b.location.x, b.velocity.x, s, span_s),
		hermite(a.location.y, a.velocity.y, b.location.y, b.velocity.y, s, span_s),
		hermite(a.location.z, a.velocity.z, b.location.z, b.velocity.z, s, span_s) };
	// A steady turn may pass half a circle between two samples: `b` taken nearest to where `a`'s rate leads
	const float carried = a.yaw + a.yaw_rate * span_s;
	out.yaw = wrap_angle(hermite(a.yaw, a.yaw_rate, carried + angle_delta(carried, b.yaw), b.yaw_rate, s, span_s));
	out.yaw_rate = lerp(a.yaw_rate, b.yaw_rate, s);
	out.velocity = lerp(a.velocity, b.velocity, s);
	if (a.montage != 0)
	{
		out.montage_position += s * span_s * a.montage_rate;
	}
	return out;
}

} // namespace

std::vector<std::byte> encode(const PresenceSample& sample)
{
	return write(sample);
}

std::vector<std::byte> encode(const MotionSample& sample)
{
	return write(sample);
}

std::vector<std::byte> encode(const PoseSample& sample)
{
	return write(sample);
}

std::vector<std::byte> encode(const AimSample& sample)
{
	return write(sample);
}

std::vector<std::byte> encode(const EnemySample& sample)
{
	return write(sample);
}

std::optional<PresenceSample> decode_presence(std::span<const std::byte> bytes)
{
	return read<PresenceSample>(bytes);
}

std::optional<MotionSample> decode_motion(std::span<const std::byte> bytes)
{
	return read<MotionSample>(bytes);
}

std::optional<PoseSample> decode_pose(std::span<const std::byte> bytes)
{
	return read<PoseSample>(bytes);
}

std::optional<AimSample> decode_aim(std::span<const std::byte> bytes)
{
	return read<AimSample>(bytes);
}

std::optional<EnemySample> decode_enemy(std::span<const std::byte> bytes)
{
	return read<EnemySample>(bytes);
}

EnemySample extrapolate(const EnemySample& sample, std::uint64_t t_us)
{
	EnemySample out = sample;
	if (t_us <= sample.stamp_us)
	{
		return out;
	}
	const float ahead = seconds(t_us - sample.stamp_us);
	out.location.x += sample.velocity.x * ahead;
	out.location.y += sample.velocity.y * ahead;
	out.location.z += sample.velocity.z * ahead;
	out.yaw = wrap_angle(sample.yaw + sample.yaw_rate * ahead);
	if (sample.montage != 0)
	{
		out.montage_position += sample.montage_rate * ahead;
	}
	out.stamp_us = t_us;
	return out;
}

EnemyChange enemy_change(const EnemySample& last, const EnemySample& current)
{
	if (last.ai_state != current.ai_state || last.idle_state != current.idle_state || last.stunned != current.stunned
		|| last.encounter != current.encounter || last.roaming != current.roaming || last.montage != current.montage
		|| last.montage_rate != current.montage_rate)
	{
		return EnemyChange::discrete;
	}
	const EnemySample expected = extrapolate(last, current.stamp_us);
	if (distance(expected.location, current.location) > enemy_drift_cm)
	{
		return EnemyChange::moved;
	}
	if (std::abs(lerp_angle(expected.yaw, current.yaw, 1) - expected.yaw) > enemy_turn_deg)
	{
		return EnemyChange::turned;
	}
	if (current.montage != 0 && std::abs(expected.montage_position - current.montage_position) > enemy_montage_drift_s)
	{
		return EnemyChange::montage;
	}
	return EnemyChange::none;
}

std::string_view to_string(EnemyChange change) noexcept
{
	switch (change)
	{
		case EnemyChange::none:
			return "none";
		case EnemyChange::discrete:
			return "discrete";
		case EnemyChange::moved:
			return "moved";
		case EnemyChange::turned:
			return "turned";
		case EnemyChange::montage:
			return "montage";
	}
	return "?";
}

EnemySample EnemyTrack::sample(const EnemyRead& read, std::uint64_t now_us)
{
	const EnemySample& fields = read.fields;
	if (!m_moved || fields.location != m_moved->location || fields.yaw != m_moved->yaw)
	{
		Moved moved{ fields.location, fields.yaw, now_us };
		if (m_moved && now_us > m_moved->at_us)
		{
			const float since = seconds(now_us - m_moved->at_us);
			const float turn = angle_delta(m_moved->yaw, fields.yaw) / since;
			moved.yaw_rate = std::abs(turn) <= enemy_max_turn_deg_s ? turn : 0;
			// Steeper than its walk is a step or a placement, not a slope
			const float climb = (fields.location.z - m_moved->location.z) / since;
			moved.climb = std::abs(climb) <= std::hypot(fields.velocity.x, fields.velocity.y) ? climb : 0;
		}
		m_moved = moved;
	}
	EnemySample out = fields;
	out.stamp_us = now_us;
	const std::uint64_t moved_us = elapsed(m_moved->at_us, now_us);
	// Unchanged on a frame the game moved it: it stands, whatever velocity it was left with
	if (moved_us != 0 && (read.moves_every_us == 0 || moved_us > read.moves_every_us + enemy_move_slack_us))
	{
		out.velocity = {};
	}
	else
	{
		if (out.velocity.z == 0)
		{
			out.velocity.z = m_moved->climb;
		}
		out.yaw_rate = m_moved->yaw_rate;
		const float held = seconds(moved_us);
		out.location = { fields.location.x + out.velocity.x * held, fields.location.y + out.velocity.y * held,
			fields.location.z + out.velocity.z * held };
		out.yaw = wrap_angle(fields.yaw + out.yaw_rate * held);
	}

	if (fields.montage == 0 || read.animated)
	{
		m_montage.reset();
		return out;
	}
	// A mesh that does not tick holds its montage where it was: carried on along its rate, as it plays when seen
	if (!m_montage || m_montage->id != fields.montage || m_montage->position != fields.montage_position)
	{
		m_montage = Montage{ fields.montage, fields.montage_position, now_us };
	}
	out.montage_position += fields.montage_rate * seconds(elapsed(m_montage->at_us, now_us));
	return out;
}

void Playout::arrived(std::uint64_t stamp_us, std::uint64_t arrival_us)
{
	m_lateness.push_back({ arrival_us, arrival_us > stamp_us ? arrival_us - stamp_us : 0 });
	if (m_with_gaps && m_last_stamp_us)
	{
		m_gaps.push_back(stamp_us - *m_last_stamp_us);
		if (m_gaps.size() > 16)
		{
			m_gaps.pop_front();
		}
	}
	m_last_stamp_us = stamp_us;
}

void Playout::update(std::uint64_t now_us)
{
	const std::uint64_t elapsed_us = m_updated_us && now_us > *m_updated_us ? now_us - *m_updated_us : 0;
	m_updated_us = now_us;
	while (!m_lateness.empty() && m_lateness.front().arrival_us + lateness_window_us < now_us)
	{
		m_lateness.pop_front();
	}
	if (m_lateness.empty())
	{
		return;
	}
	std::uint64_t target_us = std::ranges::max(m_lateness, {}, &Late::lateness_us).lateness_us;
	if (!m_gaps.empty())
	{
		std::vector<std::uint64_t> gaps(m_gaps.begin(), m_gaps.end());
		std::ranges::nth_element(gaps, gaps.begin() + static_cast<std::ptrdiff_t>(gaps.size() / 2));
		target_us += gaps[gaps.size() / 2];
	}
	target_us = std::clamp(target_us, min_delay_us, max_delay_us);
	if (target_us >= m_delay_us)
	{
		m_delay_us = target_us;
		return;
	}
	const auto fall_us = static_cast<std::uint64_t>(static_cast<double>(m_delay_us) * 0.1 * seconds(elapsed_us));
	m_delay_us = std::max(target_us, m_delay_us > fall_us ? m_delay_us - fall_us : 0);
}

void EnemyBuffer::add(const EnemySample& sample, std::uint64_t arrival_us)
{
	if (!m_samples.empty() && sample.stamp_us <= m_samples.back().stamp_us)
	{
		return;
	}
	m_playout.arrived(sample.stamp_us, arrival_us);
	m_samples.push_back(sample);
	if (m_samples.size() > buffered)
	{
		m_samples.pop_front();
	}
}

void EnemyBuffer::add_from_new_driver(const EnemySample& sample, std::uint64_t arrival_us)
{
	while (!m_samples.empty() && m_samples.back().stamp_us >= sample.stamp_us)
	{
		m_samples.pop_back();
	}
	add(sample, arrival_us);
}

void EnemyBuffer::trim()
{
	while (m_samples.size() > 1)
	{
		m_samples.pop_front();
	}
}

std::optional<EnemyBuffer::Shown> EnemyBuffer::at(std::uint64_t now_us)
{
	m_playout.update(now_us);
	if (m_samples.empty())
	{
		return std::nullopt;
	}
	const std::uint64_t t = now_us > delay_us() ? now_us - delay_us() : 0;
	const auto next = after(m_samples, t);
	if (next == m_samples.begin())
	{
		return Shown{ m_samples.front(), false };
	}
	if (next == m_samples.end())
	{
		const EnemySample& newest = m_samples.back();
		return Shown{ extrapolate(newest, t), t > newest.stamp_us };
	}
	const EnemySample& a = *std::prev(next);
	const EnemySample& b = *next;
	const float span_s = seconds(b.stamp_us - a.stamp_us);
	Shown shown{ interpolate(a, b, seconds(t - a.stamp_us) / span_s, span_s), false };
	shown.sample.stamp_us = t;
	return shown;
}

void Buffer::add_motion(const MotionSample& sample, std::uint64_t stamp_us, std::uint64_t arrival_us)
{
	if (!m_motion.empty() && stamp_us <= m_motion.back().stamp_us)
	{
		return;
	}
	m_playout.arrived(stamp_us, arrival_us);
	m_motion.push_back({ sample, stamp_us });
	if (m_motion.size() > buffered)
	{
		m_motion.pop_front();
	}
}

void Buffer::add_pose(const PoseSample& sample, std::uint64_t stamp_us, std::uint64_t)
{
	if (!m_pose.empty() && stamp_us <= m_pose.back().stamp_us)
	{
		return;
	}
	m_pose.push_back({ sample, stamp_us });
	if (m_pose.size() > buffered)
	{
		m_pose.pop_front();
	}
}

void Buffer::add_aim(const AimSample& sample, std::uint64_t stamp_us)
{
	if (!m_aim.empty() && stamp_us <= m_aim.back().stamp_us)
	{
		return;
	}
	m_aim.push_back({ sample, stamp_us });
	if (m_aim.size() > buffered)
	{
		m_aim.pop_front();
	}
}

void Buffer::clear()
{
	std::deque<Timed<AimSample>> aim;
	if (!m_aim.empty())
	{
		aim.push_back(m_aim.back());
	}
	std::deque<Timed<PoseSample>> pose;
	if (!m_pose.empty())
	{
		Timed<PoseSample> kept = m_pose.back();
		kept.sample.montage = 0;
		kept.sample.montage_position = 0;
		kept.sample.montage_rate = 0;
		pose.push_back(kept);
	}
	*this = Buffer{};
	m_aim = std::move(aim);
	m_pose = std::move(pose);
}

std::optional<std::uint64_t> Buffer::newest_stamp_us() const noexcept
{
	if (m_motion.empty())
	{
		return std::nullopt;
	}
	return m_motion.back().stamp_us;
}

std::optional<Buffer::Shown> Buffer::at(std::uint64_t now_us)
{
	m_playout.update(now_us);
	if (m_motion.empty())
	{
		return std::nullopt;
	}
	const std::uint64_t t = now_us > delay_us() ? now_us - delay_us() : 0;
	Shown shown;

	const auto next = after(m_motion, t);
	if (next == m_motion.begin())
	{
		shown.motion = m_motion.front().sample;
	}
	else if (next == m_motion.end())
	{
		const Timed<MotionSample>& a = m_motion.back();
		shown.motion = a.sample;
		if (t > a.stamp_us)
		{
			shown.extrapolating = true;
			const float ahead = seconds(std::min(t - a.stamp_us, max_extrapolation_us));
			shown.motion.location.x += a.sample.velocity.x * ahead;
			shown.motion.location.y += a.sample.velocity.y * ahead;
			shown.motion.location.z += a.sample.velocity.z * ahead;
		}
	}
	else
	{
		const Timed<MotionSample>& a = *std::prev(next);
		const Timed<MotionSample>& b = *next;
		if (a.sample.teleports != b.sample.teleports)
		{
			shown.motion = a.sample;
		}
		else
		{
			const float span_s = seconds(b.stamp_us - a.stamp_us);
			const float s = seconds(t - a.stamp_us) / span_s;
			shown.motion = interpolate(a.sample, b.sample, s, span_s);
		}
	}

	if (!m_pose.empty())
	{
		const auto next_pose = after(m_pose, t);
		const bool started = next_pose != m_pose.begin();
		const Timed<PoseSample>& a = started ? *std::prev(next_pose) : m_pose.front();
		PoseSample pose = a.sample;
		if (started && pose.montage != 0 && t > a.stamp_us)
		{
			pose.montage_position += seconds(t - a.stamp_us) * pose.montage_rate;
		}
		if (started && next_pose != m_pose.end())
		{
			const Timed<PoseSample>& b = *next_pose;
			pose.ik_alpha = lerp(
				a.sample.ik_alpha, b.sample.ik_alpha, seconds(t - a.stamp_us) / seconds(b.stamp_us - a.stamp_us));
		}
		shown.pose = pose;
	}

	if (const auto next_aim = after(m_aim, t); next_aim != m_aim.begin())
	{
		shown.aim = std::prev(next_aim)->sample;
	}
	return shown;
}

} // namespace e33::game::motion
