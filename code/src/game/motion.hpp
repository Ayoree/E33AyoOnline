#pragma once

#include "net_id.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

// Motion streams and jitter buffers for avatars, free aim, world enemies and dialogue cameras.
namespace e33::game::motion
{

enum class Presence : std::uint8_t
{
	absent,
	walking,
	riding, // Esquie
};

// Esquie's movement mode, as its CurrentMovementMode numbers it.
enum class RiderMode : std::uint8_t
{
	normal,
	boat,
	fly,
};

struct Vector
{
	float x = 0;
	float y = 0;
	float z = 0;
	friend bool operator==(const Vector&, const Vector&) = default;
};

// Degrees, as UE's FRotator.
struct Rotator
{
	float pitch = 0;
	float yaw = 0;
	float roll = 0;
	friend bool operator==(const Rotator&, const Rotator&) = default;
};

struct PresenceSample
{
	std::uint64_t map = 0; // the XXH64 of the persistent level's path
	Presence state = Presence::absent;
	friend bool operator==(const PresenceSample&, const PresenceSample&) = default;
};

// EMovementMode::MOVE_Walking or MOVE_NavWalking.
[[nodiscard]] constexpr bool on_ground(std::uint8_t mode) noexcept
{
	return mode == 1 || mode == 2;
}

struct MotionSample
{
	Vector location;
	Rotator rotation;
	Vector velocity; // cm/s
	Vector acceleration;
	float control_pitch = 0;
	float control_yaw = 0;
	std::uint8_t movement_mode = 0; // EMovementMode
	std::uint8_t custom_mode = 0;
	// ALS
	std::uint8_t gait = 0;
	std::uint8_t stance = 0;
	std::uint8_t rotation_mode = 0;
	std::uint8_t overlay = 0;
	std::uint8_t movement_state = 0;
	std::uint8_t movement_action = 0;
	std::uint8_t teleports = 0; // counts the owner's jumps: no interpolation across one
	friend bool operator==(const MotionSample&, const MotionSample&) = default;
};

struct PoseSample
{
	std::uint64_t montage = 0; // the XXH64 of its path; 0 for none
	float montage_position = 0; // seconds
	float montage_rate = 0; // in real time: real_rate()
	std::uint8_t climbing_state = 0;
	std::uint8_t climbing_direction = 0;
	float climbing_distance = 0;
	float climbing_time = 0;
	std::uint8_t rope_direction = 0;
	std::uint8_t rope_step = 0;
	float ik_alpha = 0;
	bool exploration_attack = false;
	bool grapple_rope = false;
	Vector grapple_location;
	// Riding Esquie; both 0 while the pawn is not a BP_WorldMapCharacter_C
	RiderMode rider_mode = RiderMode::normal; // CurrentMovementMode
	std::int8_t fly_input = 0; // the sign of LastFlyInputUnscaled.Z
	friend bool operator==(const PoseSample&, const PoseSample&) = default;
};

// The arm ring as its owner's last call left it.
enum class Ring : std::uint8_t
{
	off,
	on,
	trail, // on, with its trail
};

// Linear RGBA, as UE's FLinearColor.
struct Color
{
	float r = 0;
	float g = 0;
	float b = 0;
	float a = 0;
	friend bool operator==(const Color&, const Color&) = default;
};

// A player's free aim in exploration: its arm ring and its shots.
struct AimSample
{
	Ring ring = Ring::off;
	// The ring's last colour change (FXArmRingChangeColor's values, which its timeline ends on) since the pawn came
	// or its ring was made anew
	bool coloured = false;
	Color colour;
	float rotation_rate = 0;
	float glow = 0;
	std::uint8_t shots = 0; // counts the owner's shots, wrapping
	// The last shot
	bool hit = false;
	Vector location;
	Vector direction;
	Color shot_colour;
	friend bool operator==(const AimSample&, const AimSample&) = default;
};

inline constexpr std::uint8_t no_index = 255;
inline constexpr std::uint8_t max_ai_state = 10; // E_AiStates' Invalid

// A world enemy as its driver has it.
struct EnemySample
{
	std::uint64_t stamp_us = 0; // the driver's host time when it was taken: the extrapolation starts there
	Vector location;
	float yaw = 0;
	float yaw_rate = 0; // degrees a second, in real time
	Vector velocity; // cm/s, in real time
	std::uint8_t ai_state = 0; // E_AiStates
	std::uint8_t idle_state = 0;
	bool stunned = false;
	std::uint8_t encounter = no_index; // the index in PossibleEncounters
	std::uint8_t roaming = no_index; // the roaming component's CurrentIndex
	std::uint64_t montage = 0; // as PoseSample's
	float montage_position = 0;
	float montage_rate = 0;
	friend bool operator==(const EnemySample&, const EnemySample&) = default;
};

inline constexpr std::size_t presence_size = 9;
inline constexpr std::size_t motion_size = 65;
inline constexpr std::size_t pose_size = 48;
inline constexpr std::size_t aim_size = 68;
inline constexpr std::size_t enemy_size = 61;

[[nodiscard]] std::vector<std::byte> encode(const PresenceSample& sample);
[[nodiscard]] std::vector<std::byte> encode(const MotionSample& sample);
[[nodiscard]] std::vector<std::byte> encode(const PoseSample& sample);
[[nodiscard]] std::vector<std::byte> encode(const AimSample& sample);
[[nodiscard]] std::vector<std::byte> encode(const EnemySample& sample);
[[nodiscard]] std::optional<PresenceSample> decode_presence(std::span<const std::byte> bytes);
[[nodiscard]] std::optional<MotionSample> decode_motion(std::span<const std::byte> bytes);
[[nodiscard]] std::optional<PoseSample> decode_pose(std::span<const std::byte> bytes);
[[nodiscard]] std::optional<AimSample> decode_aim(std::span<const std::byte> bytes);
[[nodiscard]] std::optional<EnemySample> decode_enemy(std::span<const std::byte> bytes);

// A montage's rate goes between machines in real time: a world's time runs at its effective time dilation, 0 while the
// game is paused, and an engage slows its machine's world for a moment.
[[nodiscard]] constexpr float real_rate(float play_rate, float time_scale) noexcept
{
	return play_rate * time_scale;
}
// The play rate that shows `real` in a world whose time runs at `time_scale`; a paused world plays nothing, so it is
// given `real` as it is.
[[nodiscard]] constexpr float play_rate(float real, float time_scale) noexcept
{
	return time_scale > 0 ? real / time_scale : real;
}

// The enemy stream's dead reckoning: a sample is sent again only past these.
inline constexpr float enemy_drift_cm = 5;
inline constexpr float enemy_turn_deg = 2;
inline constexpr float enemy_montage_drift_s = 0.05f;

// What makes the driver send a new sample, the first that holds in this order.
enum class EnemyChange : std::uint8_t
{
	none,
	discrete, // a field other than the location, the yaw and the montage's position
	moved,
	turned,
	montage, // the montage's position
};
inline constexpr std::size_t enemy_changes = 5;

// `sample` carried on to host time `t_us`: its location along its velocity, its yaw along its rate, its montage along
// its rate.
[[nodiscard]] EnemySample extrapolate(const EnemySample& sample, std::uint64_t t_us);
// Whether the driver sends `current` after `last`, and why: a discrete field differs, or `last` carried on to
// `current`'s stamp is off by more than the thresholds above.
[[nodiscard]] EnemyChange enemy_change(const EnemySample& last, const EnemySample& current);
[[nodiscard]] std::string_view to_string(EnemyChange change) noexcept;

// What a driver reads of its enemy each tick. Off its machine's screen the game moves an enemy every 0.2 s of game time
// and stops its mesh's tick.
struct EnemyRead
{
	EnemySample fields; // its velocity in real time, no yaw rate, no stamp
	std::uint64_t moves_every_us = 0; // its movement's tick interval in real time, 0 for every frame
	bool animated = true; // its mesh ticks: a montage's position moves on
};

// The game moves an enemy at the first frame past its interval.
inline constexpr std::uint64_t enemy_move_slack_us = 100'000;
// The movement turns at 180 degrees a second: a faster change between two reads is a snap, not a turn.
inline constexpr float enemy_max_turn_deg_s = 720;

// The driver's enemy between the game's updates of it: what the game last wrote, carried on from the read it changed at
// while the game has not moved it again, and the rates the game does not give, from the reads before.
class EnemyTrack
{
public:
	// The sample to judge against the last written, stamped `now_us`.
	[[nodiscard]] EnemySample sample(const EnemyRead& read, std::uint64_t now_us);

private:
	struct Moved
	{
		Vector location;
		float yaw = 0;
		std::uint64_t at_us = 0;
		float yaw_rate = 0;
		float climb = 0; // cm/s: a nav walk keeps the velocity's Z at 0 on a slope
	};
	struct Montage
	{
		std::uint64_t id = 0;
		float position = 0;
		std::uint64_t at_us = 0;
	};

	std::optional<Moved> m_moved;
	std::optional<Montage> m_montage;
};

inline constexpr std::uint64_t min_delay_us = 20'000;
inline constexpr std::uint64_t max_delay_us = 400'000;
inline constexpr std::uint64_t max_extrapolation_us = 250'000;
inline constexpr std::uint64_t lateness_window_us = 2'000'000;
inline constexpr std::size_t buffered = 64;

// The playout delay: the largest lateness of the last two seconds, plus, for a stream sent every tick, the median gap
// between its stamps. It rises at once and falls by at most a tenth of itself per second; with nothing arriving, it
// keeps its value.
class Playout
{
public:
	// `gaps` false for a dead-reckoned stream, whose gaps say nothing of the network.
	explicit Playout(bool gaps = true) noexcept : m_with_gaps(gaps)
	{}

	void arrived(std::uint64_t stamp_us, std::uint64_t arrival_us);
	void update(std::uint64_t now_us);
	[[nodiscard]] std::uint64_t delay_us() const noexcept
	{
		return m_delay_us;
	}

private:
	struct Late
	{
		std::uint64_t arrival_us = 0;
		std::uint64_t lateness_us = 0;
	};

	bool m_with_gaps = true;
	std::deque<Late> m_lateness;
	std::deque<std::uint64_t> m_gaps;
	std::optional<std::uint64_t> m_last_stamp_us;
	std::uint64_t m_delay_us = min_delay_us;
	std::optional<std::uint64_t> m_updated_us;
};

// One world enemy's samples by their own stamps, shown a playout delay behind: interpolated between two, carried on
// past the newest with no limit.
class EnemyBuffer
{
public:
	struct Shown
	{
		EnemySample sample;
		bool extrapolating = false;
	};

	// `arrival_us`: the host time of the tick that received it. One stamped at or before the newest is dropped.
	void add(const EnemySample& sample, std::uint64_t arrival_us);
	// A new driver's first sample: kept as the newest even when its clock puts it before the former driver's last.
	void add_from_new_driver(const EnemySample& sample, std::uint64_t arrival_us);
	// Only the newest is kept: a buffer of an enemy not shown here.
	void trim();

	// What to show at host time `now_us`; nullopt before the first sample. Moves the delay toward its target.
	[[nodiscard]] std::optional<Shown> at(std::uint64_t now_us);

	[[nodiscard]] std::uint64_t delay_us() const noexcept
	{
		return m_playout.delay_us();
	}
	[[nodiscard]] std::size_t samples() const noexcept
	{
		return m_samples.size();
	}
	[[nodiscard]] const EnemySample* newest() const noexcept
	{
		return m_samples.empty() ? nullptr : &m_samples.back();
	}

private:
	std::deque<EnemySample> m_samples;
	Playout m_playout{ false };
};

// One remote player's samples by their owner's stamp (host time), shown a playout delay behind.
class Buffer
{
public:
	struct Shown
	{
		MotionSample motion;
		std::optional<PoseSample> pose;
		// The newest at or before the playout time, none before the first
		std::optional<AimSample> aim;
		bool extrapolating = false;
	};

	// `arrival_us`: the host time of the tick that received it.
	void add_motion(const MotionSample& sample, std::uint64_t stamp_us, std::uint64_t arrival_us);
	void add_pose(const PoseSample& sample, std::uint64_t stamp_us, std::uint64_t arrival_us);
	void add_aim(const AimSample& sample, std::uint64_t stamp_us);
	// Keeps the newest aim and pose samples: their streams send them only when they change. The pose is kept without
	// its montage, which, playing on, changes the stream every tick and would play on here from its old stamp.
	void clear();

	// What to show at host time `now_us`; nullopt before the first motion sample. Moves the delay toward its target.
	[[nodiscard]] std::optional<Shown> at(std::uint64_t now_us);

	[[nodiscard]] std::uint64_t delay_us() const noexcept
	{
		return m_playout.delay_us();
	}
	[[nodiscard]] std::size_t motion_samples() const noexcept
	{
		return m_motion.size();
	}
	[[nodiscard]] std::optional<std::uint64_t> newest_stamp_us() const noexcept;
	[[nodiscard]] const MotionSample* newest() const noexcept
	{
		return m_motion.empty() ? nullptr : &m_motion.back().sample;
	}

private:
	template<typename T> struct Timed
	{
		T sample;
		std::uint64_t stamp_us = 0;
	};
	std::deque<Timed<MotionSample>> m_motion;
	std::deque<Timed<PoseSample>> m_pose;
	std::deque<Timed<AimSample>> m_aim;
	Playout m_playout;
};

} // namespace e33::game::motion
