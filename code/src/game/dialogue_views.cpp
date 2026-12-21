#include "dialogue_views.hpp"

#include <e33/core/log.hpp>
#include <e33/net/serialize.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <format>
#include <utility>

namespace e33::game
{

namespace
{

using Step = DialogueView::Step;
using Gender = DialogueView::Gender;
using Source = DialogueText::Source;
using TextAt = DialogueViews::TextAt;
using Type = DialogueViews::Type;

bool valid(Gender gender) noexcept
{
	return static_cast<std::uint8_t>(gender) <= static_cast<std::uint8_t>(Gender::neuter) || gender == Gender::none;
}

// A text on the wire: its source, its key for a keyed one, then the talker's string
template<typename Stream> bool serialize_text(Stream& s, DialogueText& text, std::size_t limit)
{
	if (!s.enumeration(text.source)
		|| static_cast<std::uint8_t>(text.source) > static_cast<std::uint8_t>(Source::localized))
	{
		return false;
	}
	if (text.source != Source::none
		&& (!s.string(text.id, max_dialogue_text_id) || !s.string(text.key, max_dialogue_text_key) || text.key.empty()
			|| (text.source == Source::table && text.id.empty())))
	{
		return false;
	}
	return s.string(text.text, limit);
}

// The view on the wire, after the event's talker
template<typename Stream> bool serialize_view(Stream& s, DialogueView& view)
{
	if (view.choices.size() > max_dialogue_choices)
	{
		return false;
	}
	auto count = static_cast<std::uint8_t>(view.choices.size());
	const bool head = s.u32(view.number) && s.enumeration(view.kind)
					  && (view.kind == DialogueView::Kind::dialogue || view.kind == DialogueView::Kind::question)
					  && s.enumeration(view.step)
					  && static_cast<std::uint8_t>(view.step) <= static_cast<std::uint8_t>(Step::battle)
					  && serialize(s, view.npc) && serialize_text(s, view.speaker, max_dialogue_name)
					  && serialize_text(s, view.line, max_dialogue_line) && s.enumeration(view.gender)
					  && valid(view.gender) && s.u8(count) && count <= max_dialogue_choices;
	if (!head)
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		view.choices.resize(count);
	}
	for (DialogueText& choice : view.choices)
	{
		if (!serialize_text(s, choice, max_dialogue_choice))
		{
			return false;
		}
	}
	std::int64_t picked = view.picked;
	if (!s.svarint(picked) || picked < -1 || picked >= static_cast<std::int64_t>(view.choices.size()))
	{
		return false;
	}
	view.picked = static_cast<std::int32_t>(picked);
	return true;
}

using Placement = SceneShot::Placement;
using How = ScenePlace::How;
using SceneKind = SceneEvent::Kind;

// A float that a reader rejects when it is not finite.
template<typename Stream> bool real(Stream& s, float& v)
{
	if (!s.f32(v))
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		return std::isfinite(v);
	}
	return true;
}

template<typename Stream> bool vec(Stream& s, motion::Vector& v)
{
	return real(s, v.x) && real(s, v.y) && real(s, v.z);
}

template<typename Stream> bool rot(Stream& s, motion::Rotator& r)
{
	return real(s, r.pitch) && real(s, r.yaw) && real(s, r.roll);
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

template<typename Stream> bool i32(Stream& s, std::int32_t& v)
{
	auto u = static_cast<std::uint32_t>(v);
	if (!s.u32(u))
	{
		return false;
	}
	v = static_cast<std::int32_t>(u);
	return true;
}

template<typename Stream> bool transform(Stream& s, SceneTransform& t)
{
	return vec(s, t.location) && rot(s, t.rotation);
}

bool placed(const NetId& id) noexcept
{
	return id.kind == Kind::placed;
}

bool placed_or_player(const NetId& id) noexcept
{
	return id.kind == Kind::placed || id.kind == Kind::player;
}

// A shot on the wire: placement, then for an owner or a world shot the transform, lens and cut count
template<typename Stream> bool serialize_shot(Stream& s, SceneShot& shot)
{
	if (!s.enumeration(shot.placement)
		|| static_cast<std::uint8_t>(shot.placement) > static_cast<std::uint8_t>(Placement::world))
	{
		return false;
	}
	if (shot.placement == Placement::own_view)
	{
		return true;
	}
	if (shot.placement == Placement::owner && (!serialize(s, shot.owner) || !placed_or_player(shot.owner)))
	{
		return false;
	}
	if (!transform(s, shot.transform) || !flag(s, shot.lens.cine))
	{
		return false;
	}
	if (shot.lens.cine)
	{
		if (!real(s, shot.lens.focal_length) || !real(s, shot.lens.aperture) || !real(s, shot.lens.sensor_width)
			|| !real(s, shot.lens.sensor_height) || !real(s, shot.lens.focus_distance))
		{
			return false;
		}
	}
	else if (!real(s, shot.lens.fov))
	{
		return false;
	}
	return s.u8(shot.cuts);
}

// A camera animation on the wire: its handle, sequence and FCameraAnimationParams
template<typename Stream> bool serialize_animation(Stream& s, SceneAnimation& a)
{
	return s.u32(a.handle) && s.string(a.sequence, max_scene_sequence) && !a.sequence.empty() && real(s, a.play_rate)
		   && real(s, a.scale) && s.u8(a.ease_in_type) && real(s, a.ease_in_duration) && s.u8(a.ease_out_type)
		   && real(s, a.ease_out_duration) && flag(s, a.loop) && i32(s, a.start_offset) && flag(s, a.random_start)
		   && real(s, a.duration_override) && s.u8(a.play_space) && rot(s, a.user_play_space);
}

// A `scene` message, after the number and kind
template<typename Stream> bool serialize_scene(Stream& s, SceneEvent& e)
{
	if (!s.u32(e.number) || !s.enumeration(e.kind))
	{
		return false;
	}
	switch (e.kind)
	{
		case SceneKind::shot:
			return serialize_shot(s, e.shot);
		case SceneKind::animation_start:
			return serialize_animation(s, e.animation);
		case SceneKind::animation_end:
			return s.u32(e.animation.handle);
		case SceneKind::line_animation:
			return serialize(s, e.line.speaker) && placed_or_player(e.line.speaker)
				   && s.bytes(e.line.params, max_scene_params) && !e.line.params.empty();
		case SceneKind::voice:
			return serialize(s, e.voice.speaker)
				   && (placed_or_player(e.voice.speaker) || e.voice.speaker.kind == Kind::none) && s.u16(e.voice.line)
				   && s.string(e.voice.sound, max_scene_sound);
		case SceneKind::place:
			return serialize(s, e.place.id) && placed(e.place.id) && transform(s, e.place.transform)
				   && flag(s, e.place.hidden) && flag(s, e.place.visible) && s.enumeration(e.place.how)
				   && static_cast<std::uint8_t>(e.place.how) <= static_cast<std::uint8_t>(How::seen);
	}
	return false;
}

// A `scene_state` message: the watcher, the dialogue, the shot, the looping animations, the placed
// speakers with their last line animation, and the line voiced last
template<typename Stream> bool serialize_scene_state(Stream& s, SceneState& st)
{
	if (!s.u8(st.watcher) || !s.u32(st.number) || !serialize_shot(s, st.shot))
	{
		return false;
	}
	auto animations = static_cast<std::uint8_t>(st.animations.size());
	if (!s.u8(animations) || animations > max_scene_animations)
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		st.animations.resize(animations);
	}
	for (SceneAnimation& a : st.animations)
	{
		if (!serialize_animation(s, a))
		{
			return false;
		}
	}
	auto speakers = static_cast<std::uint8_t>(st.speakers.size());
	if (!s.u8(speakers) || speakers > max_scene_state_speakers)
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		st.speakers.resize(speakers);
	}
	for (SceneStateSpeaker& sp : st.speakers)
	{
		if (!serialize(s, sp.id) || !placed(sp.id) || !transform(s, sp.transform) || !flag(s, sp.hidden)
			|| !flag(s, sp.visible) || !s.bytes(sp.line, max_scene_params))
		{
			return false;
		}
	}
	return s.u16(st.voiced);
}

float location_drift(const SceneTransform& a, const SceneTransform& b) noexcept
{
	const float dx = a.location.x - b.location.x;
	const float dy = a.location.y - b.location.y;
	const float dz = a.location.z - b.location.z;
	return std::sqrt(dx * dx + dy * dy + dz * dz);
}

float angle_drift(float from, float to) noexcept
{
	float d = std::fmod(to - from, 360.0f);
	if (d > 180.0f)
	{
		d -= 360.0f;
	}
	else if (d < -180.0f)
	{
		d += 360.0f;
	}
	return std::abs(d);
}

float rotation_drift(const SceneTransform& a, const SceneTransform& b) noexcept
{
	return std::max({ angle_drift(a.rotation.pitch, b.rotation.pitch), angle_drift(a.rotation.yaw, b.rotation.yaw),
		angle_drift(a.rotation.roll, b.rotation.roll) });
}

// A shot the same as the last sent, so no new shot is sent: the focus distance alone is the rig's automatic focus and
// does not count
bool same_shot(const SceneShot& a, const SceneShot& b) noexcept
{
	if (a.placement != b.placement || a.owner != b.owner || a.lens.cine != b.lens.cine)
	{
		return false;
	}
	if (a.lens.cine)
	{
		if (a.lens.focal_length != b.lens.focal_length || a.lens.aperture != b.lens.aperture
			|| a.lens.sensor_width != b.lens.sensor_width || a.lens.sensor_height != b.lens.sensor_height)
		{
			return false;
		}
	}
	else if (a.lens.fov != b.lens.fov)
	{
		return false;
	}
	if (a.placement == Placement::own_view)
	{
		return true;
	}
	return location_drift(a.transform, b.transform) <= scene_shot_cm
		   && rotation_drift(a.transform, b.transform) <= scene_shot_deg;
}

bool live(const DialogueView& view) noexcept
{
	return view.step != Step::ended;
}

bool step_of_its_own(Step step) noexcept
{
	return step == Step::characters || step == Step::trading || step == Step::battle;
}

// A rich text tag as the game's markup writes them: "<Name ...>", "<Name .../>" or "</>", on one line
std::size_t tag_end(std::string_view text, std::size_t at) noexcept
{
	if (at + 1 >= text.size() || (text[at + 1] != '/' && std::isalnum(static_cast<unsigned char>(text[at + 1])) == 0))
	{
		return std::string_view::npos;
	}
	const std::size_t end = text.find_first_of("<>\n", at + 1);
	return end != std::string_view::npos && text[end] == '>' ? end : std::string_view::npos;
}

// A text read on the talker as its view carries it: the string cleaned and cut, a key out of its bounds dropped
DialogueText own_text(DialogueText text, std::size_t limit)
{
	text.text = dialogue_text(text.text, limit);
	const bool keyed = text.source == Source::table ? !text.id.empty() : text.source == Source::localized;
	if (!keyed || text.id.size() > max_dialogue_text_id || text.key.empty() || text.key.size() > max_dialogue_text_key)
	{
		text.source = Source::none;
		text.id.clear();
		text.key.clear();
	}
	return text;
}

std::size_t limit_of(TextAt at) noexcept
{
	switch (at.part)
	{
		case TextAt::Part::speaker:
			return max_dialogue_name;
		case TextAt::Part::line:
			return max_dialogue_line;
		case TextAt::Part::choice:
			return max_dialogue_choice;
	}
	return 0;
}

std::string describe(TextAt at)
{
	switch (at.part)
	{
		case TextAt::Part::speaker:
			return "speaker";
		case TextAt::Part::line:
			return "line";
		case TextAt::Part::choice:
			return std::format("choice {}", at.choice + 1);
	}
	return "text";
}

// A view with nothing but its number, kind, step and NPC
DialogueView bare(std::uint32_t number, DialogueView::Kind kind, Step step, NetId npc)
{
	return DialogueView{ .number = number, .kind = kind, .step = step, .npc = npc };
}

} // namespace

std::string dialogue_text(std::string_view text, std::size_t limit)
{
	static constexpr std::array<std::pair<std::string_view, char>, 4> escapes{ {
		{ "&quot;", '"' },
		{ "&lt;", '<' },
		{ "&gt;", '>' },
		{ "&amp;", '&' },
	} };
	std::string out;
	// One byte past the limit tells where the cut goes
	for (std::size_t at = 0; at < text.size() && out.size() <= limit;)
	{
		if (text[at] == '<')
		{
			if (const std::size_t end = tag_end(text, at); end != std::string_view::npos)
			{
				at = end + 1;
				continue;
			}
		}
		if (text[at] == '&')
		{
			const auto escape = std::ranges::find_if(escapes,
				[&](const auto& entry)
				{
					return text.substr(at).starts_with(entry.first);
				});
			if (escape != escapes.end())
			{
				out.push_back(escape->second);
				at += escape->first.size();
				continue;
			}
		}
		out.push_back(text[at]);
		++at;
	}
	if (out.size() > limit)
	{
		std::size_t cut = limit;
		while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80)
		{
			--cut;
		}
		out.resize(cut);
	}
	return out;
}

DialogueViews::DialogueViews(Replicator& replicator, Context context)
	: m_replicator(replicator), m_context(std::move(context))
{}

void DialogueViews::dialogue_started(NetId npc)
{
	end_watch("a dialogue begins here");
	m_own = bare(++m_number, DialogueView::Kind::dialogue, Step::line, npc);
	m_scene_shot.reset();
	m_scene_animations.clear();
	m_scene_speakers.clear();
	m_scene_voiced = 0;
	m_scene_stated.clear();
	core::log::info("dialogue views: dialogue {} begins here, with {}", m_number, to_string(npc));
	publish();
}

void DialogueViews::dialogue_ended()
{
	if (m_own && live(*m_own))
	{
		core::log::info("dialogue views: {} {} ends here", to_string(m_own->kind), m_own->number);
		m_own = bare(m_own->number, m_own->kind, Step::ended, m_own->npc);
		publish();
	}
}

void DialogueViews::lines(DialogueText speaker, DialogueText line, Gender gender)
{
	DialogueView& view = own_or_question();
	view.step = Step::line;
	view.speaker = own_text(std::move(speaker), max_dialogue_name);
	view.line = own_text(std::move(line), max_dialogue_line);
	view.gender = valid(gender) ? gender : Gender::none;
	view.choices.clear();
	view.picked = -1;
	publish();
}

void DialogueViews::choices(std::span<const DialogueText> choices)
{
	DialogueView& view = own_or_question();
	view.step = Step::choice;
	view.choices.clear();
	for (const DialogueText& choice : choices.first(std::min(choices.size(), max_dialogue_choices)))
	{
		view.choices.push_back(own_text(choice, max_dialogue_choice));
	}
	view.picked = -1;
	publish();
}

void DialogueViews::choice_made(std::int32_t index)
{
	if (!m_own || !live(*m_own))
	{
		return;
	}
	m_own->picked = index >= 0 && static_cast<std::size_t>(index) < m_own->choices.size() ? index : -1;
	publish();
	if (m_own->kind == DialogueView::Kind::question)
	{
		dialogue_ended();
	}
}

void DialogueViews::step_started(Step step)
{
	if (!m_own || !live(*m_own) || !step_of_its_own(step))
	{
		return;
	}
	m_own->step = step;
	m_own->choices.clear();
	m_own->picked = -1;
	publish();
}

void DialogueViews::step_ended()
{
	if (m_own && step_of_its_own(m_own->step))
	{
		m_own->step = Step::line;
		publish();
	}
}

void DialogueViews::world_changed()
{
	dialogue_ended();
	end_watch("this machine's map changed");
}

std::optional<net::PlayerId> DialogueViews::press(NetId npc)
{
	if (npc.kind == Kind::none)
	{
		return std::nullopt;
	}
	for (const auto& [talker, other] : m_others)
	{
		if (!live(other.view) || other.view.npc != npc)
		{
			continue;
		}
		if (m_watch)
		{
			++m_counts.refused;
			m_notices.push_back({ Notice::Kind::busy, talker });
			core::log::info("dialogue views: a press on {} refused: player {} is talking to them, and this machine "
							"watches player {}",
				to_string(npc), talker, m_watch->talker);
			return talker;
		}
		begin_watch(talker, other.view, false);
		return talker;
	}
	return std::nullopt;
}

bool DialogueViews::talking(net::PlayerId player) const
{
	if (player == m_replicator.local())
	{
		return m_own && live(*m_own);
	}
	const auto found = m_others.find(player);
	return found != m_others.end() && live(found->second.view);
}

bool DialogueViews::talking_outside_battle() const
{
	return talking(m_replicator.local()) && m_own->step != Step::battle;
}

void DialogueViews::follow(std::optional<net::PlayerId> player)
{
	if (player == m_followed)
	{
		return;
	}
	if (m_watch && m_watch->followed)
	{
		end_watch("this machine's player no longer follows its talker");
	}
	m_followed = player;
	m_declined.reset();
}

void DialogueViews::stop_watching()
{
	if (m_watch && m_watch->followed)
	{
		m_declined = m_watch->number;
	}
	end_watch("this machine's player left it");
}

std::optional<net::PlayerId> DialogueViews::watching() const
{
	if (!m_watch)
	{
		return std::nullopt;
	}
	return m_watch->talker;
}

bool DialogueViews::watch_followed() const
{
	return m_watch && m_watch->followed;
}

std::optional<DialogueViews::Shown> DialogueViews::watched() const
{
	const auto found = m_watch ? m_others.find(m_watch->talker) : m_others.end();
	if (found == m_others.end())
	{
		return std::nullopt;
	}
	return shown_of(found->first, found->second);
}

std::vector<net::PlayerId> DialogueViews::watched_by() const
{
	std::vector<net::PlayerId> players;
	if (!m_own || !live(*m_own))
	{
		return players;
	}
	for (const auto& [player, talker] : m_watches)
	{
		if (talker == m_replicator.local())
		{
			players.push_back(player);
		}
	}
	return players;
}

bool DialogueViews::scene_watched() const
{
	if (!m_own || !live(*m_own))
	{
		return false;
	}
	const net::PlayerId local = m_replicator.local();
	return std::ranges::any_of(m_watches,
		[&](const auto& entry)
		{
			return entry.second == local;
		});
}

void DialogueViews::scene_tick(const SceneReads& reads)
{
	if (!m_own || !live(*m_own))
	{
		return;
	}
	const bool watched = scene_watched();
	const std::uint32_t number = m_own->number;

	// The shot: a new one at a changed camera, a view target change or a transform past the threshold
	if (!m_scene_shot || reads.shot_cut || !same_shot(*m_scene_shot, reads.shot))
	{
		SceneShot shot = reads.shot;
		shot.cuts = ++m_scene_cuts; // wraps as a u8
		m_scene_shot = shot;
		if (watched)
		{
			send_scene({ .number = number, .kind = SceneKind::shot, .shot = shot });
		}
	}

	// The camera animations: an end for each gone handle, a start for each new one
	for (const SceneAnimation& a : m_scene_animations)
	{
		const bool still = std::ranges::any_of(reads.animations,
			[&](const SceneAnimation& c)
			{
				return c.handle == a.handle;
			});
		if (!still && watched)
		{
			SceneEvent end{ .number = number, .kind = SceneKind::animation_end };
			end.animation.handle = a.handle;
			send_scene(end);
		}
	}
	for (const SceneAnimation& a : reads.animations)
	{
		const bool known = std::ranges::any_of(m_scene_animations,
			[&](const SceneAnimation& c)
			{
				return c.handle == a.handle;
			});
		if (!known && watched)
		{
			send_scene({ .number = number, .kind = SceneKind::animation_start, .animation = a });
		}
	}
	m_scene_animations = reads.animations;

	// The speakers: a hide, a jump or a rest, the walking left to the replayed animation; one that joins while
	// watched is sent whole, as a watcher's state has not got it
	for (auto& [id, track] : m_scene_speakers)
	{
		track.seen = false;
	}
	for (const SceneStateSpeaker& sp : reads.speakers)
	{
		if (!placed(sp.id))
		{
			continue;
		}
		SpeakerTrack& track = m_scene_speakers[sp.id];
		track.seen = true;
		if (!track.placed_known)
		{
			track.read = sp.transform;
			track.sent = sp.transform;
			track.hidden = sp.hidden;
			track.visible = sp.visible;
			track.moving = false;
			track.placed_known = true;
			if (watched)
			{
				send_scene({ .number = number,
					.kind = SceneKind::place,
					.place = { sp.id, sp.transform, sp.hidden, sp.visible, How::seen } });
			}
			continue;
		}
		std::optional<ScenePlace> place;
		if (sp.hidden != track.hidden || sp.visible != track.visible)
		{
			place = ScenePlace{ sp.id, sp.transform, sp.hidden, sp.visible, How::hide };
			track.sent = sp.transform;
			track.hidden = sp.hidden;
			track.visible = sp.visible;
			track.moving = false;
		}
		else if (location_drift(sp.transform, track.read) > scene_jump_cm)
		{
			place = ScenePlace{ sp.id, sp.transform, sp.hidden, sp.visible, How::jump };
			track.sent = sp.transform;
			track.moving = false;
		}
		else if (location_drift(sp.transform, track.read) > scene_still_cm
				 || rotation_drift(sp.transform, track.read) > scene_still_deg)
		{
			track.moving = true;
		}
		else if (track.moving)
		{
			if (location_drift(sp.transform, track.sent) > scene_rest_cm
				|| rotation_drift(sp.transform, track.sent) > scene_rest_deg)
			{
				place = ScenePlace{ sp.id, sp.transform, sp.hidden, sp.visible, How::rest };
				track.sent = sp.transform;
			}
			track.moving = false;
		}
		track.read = sp.transform;
		if (place && watched)
		{
			send_scene({ .number = number, .kind = SceneKind::place, .place = *place });
		}
	}
	std::erase_if(m_scene_speakers,
		[](const auto& entry)
		{
			return !entry.second.seen;
		});
}

void DialogueViews::scene_line_animation(NetId speaker, std::vector<std::byte> params)
{
	if (!m_own || !live(*m_own) || !placed_or_player(speaker) || params.empty() || params.size() > max_scene_params)
	{
		return;
	}
	if (placed(speaker))
	{
		m_scene_speakers[speaker].line = params;
	}
	if (scene_watched())
	{
		SceneEvent event{ .number = m_own->number, .kind = SceneKind::line_animation };
		event.line = { speaker, std::move(params) };
		send_scene(event);
	}
}

void DialogueViews::scene_voice(NetId speaker, std::uint16_t line, std::string sound)
{
	if (!m_own || !live(*m_own) || (!placed_or_player(speaker) && speaker.kind != Kind::none)
		|| sound.size() > max_scene_sound)
	{
		return;
	}
	m_scene_voiced = line;
	if (scene_watched())
	{
		SceneEvent event{ .number = m_own->number, .kind = SceneKind::voice };
		event.voice = { speaker, line, std::move(sound) };
		send_scene(event);
	}
}

SceneState DialogueViews::current_scene_state(net::PlayerId watcher) const
{
	SceneState state;
	state.watcher = watcher;
	state.number = m_own ? m_own->number : 0;
	state.shot = m_scene_shot.value_or(SceneShot{});
	for (const SceneAnimation& a : m_scene_animations)
	{
		if (a.loop)
		{
			state.animations.push_back(a);
		}
	}
	for (const auto& [id, track] : m_scene_speakers)
	{
		if (placed(id))
		{
			state.speakers.push_back({ id, track.sent, track.hidden, track.visible, track.line });
		}
	}
	state.voiced = m_scene_voiced;
	return state;
}

void DialogueViews::send_scene(const SceneEvent& event)
{
	const std::uint8_t type = static_cast<std::uint8_t>(Type::scene);
	std::vector<std::byte> scene;
	net::Writer writer(scene);
	SceneEvent sent = event;
	if (!serialize_scene(writer, sent))
	{
		core::log::warn("dialogue views: a scene change of kind {} could not be written", static_cast<int>(event.kind));
		return;
	}
	if (m_replicator.role() == Replicator::Role::host)
	{
		emit_scene(type, m_replicator.local(), scene);
		++m_counts.scene_sent;
	}
	else if (m_replicator.role() == Replicator::Role::client && m_replicator.live()
			 && m_replicator.request(*this, type, scene))
	{
		++m_counts.scene_sent;
	}
}

void DialogueViews::send_scene_state(net::PlayerId watcher)
{
	const std::uint8_t type = static_cast<std::uint8_t>(Type::scene_state);
	std::vector<std::byte> bytes;
	net::Writer writer(bytes);
	SceneState state = current_scene_state(watcher);
	if (!serialize_scene_state(writer, state))
	{
		core::log::warn("dialogue views: a scene state for player {} could not be written", watcher);
		return;
	}
	if (m_replicator.role() == Replicator::Role::host)
	{
		emit_scene(type, m_replicator.local(), bytes);
		++m_counts.scene_sent;
	}
	else if (m_replicator.role() == Replicator::Role::client && m_replicator.live()
			 && m_replicator.request(*this, type, bytes))
	{
		++m_counts.scene_sent;
	}
}

void DialogueViews::emit_scene(std::uint8_t type, net::PlayerId talker, std::span<const std::byte> scene)
{
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u8(talker);
	writer.raw(scene);
	m_replicator.emit(*this, type, payload, net::to_all, talker);
}

void DialogueViews::tick()
{
	publish();
	join_followed();
	// The talker: a scene state to each watcher that has come to this dialogue, forgotten when it stops
	if (m_own && live(*m_own))
	{
		for (const net::PlayerId watcher : watched_by())
		{
			if (m_scene_stated.insert(watcher).second)
			{
				send_scene_state(watcher);
			}
		}
		const std::vector<net::PlayerId> watchers = watched_by();
		std::erase_if(m_scene_stated,
			[&](const net::PlayerId watcher)
			{
				return std::ranges::find(watchers, watcher) == watchers.end();
			});
	}
	if (m_replicator.role() != Replicator::Role::host)
	{
		return;
	}
	const std::vector<net::PlayerId> clients
		= m_context.clients_in_game ? m_context.clients_in_game() : std::vector<net::PlayerId>{};
	std::vector<net::PlayerId> gone;
	for (const auto& [talker, other] : m_others)
	{
		if (live(other.view) && std::ranges::find(clients, talker) == clients.end())
		{
			gone.push_back(talker);
		}
	}
	for (const net::PlayerId talker : gone)
	{
		core::log::info("dialogue views: player {} is no longer in this game: its dialogue is over", talker);
		end_view(talker);
	}
}

std::vector<DialogueViews::Notice> DialogueViews::take_notices()
{
	return std::exchange(m_notices, {});
}

void DialogueViews::on_event(const wire::Event& event)
{
	const Type type = static_cast<Type>(event.type);
	net::Reader reader(event.payload);
	const net::PlayerId local = m_replicator.local();
	net::PlayerId talker = 0;
	if (!reader.u8(talker))
	{
		++m_counts.malformed;
		core::log::warn("dialogue views: a malformed event of type {} from the host was dropped", event.type);
		return;
	}
	if (type == Type::view)
	{
		DialogueView view;
		if (!serialize_view(reader, view) || !reader.at_end())
		{
			++m_counts.malformed;
			core::log::warn("dialogue views: a malformed view event from the host was dropped");
			return;
		}
		if (talker != local)
		{
			apply(talker, std::move(view));
		}
		return;
	}
	if (type == Type::scene)
	{
		SceneEvent scene;
		if (!serialize_scene(reader, scene) || !reader.at_end())
		{
			++m_counts.malformed;
			core::log::warn("dialogue views: a malformed scene event from the host was dropped");
			return;
		}
		if (talker != local)
		{
			apply_scene(talker, scene);
		}
		return;
	}
	if (type == Type::scene_state)
	{
		SceneState state;
		if (!serialize_scene_state(reader, state) || !reader.at_end() || state.watcher == talker)
		{
			++m_counts.malformed;
			core::log::warn("dialogue views: a malformed scene state event from the host was dropped");
			return;
		}
		if (talker != local)
		{
			apply_scene_state(talker, state);
		}
		return;
	}
	++m_counts.malformed;
	core::log::warn("dialogue views: an event of unknown type {} from the host was dropped", event.type);
}

void DialogueViews::on_request(net::PlayerId from, const wire::Request& request)
{
	const Type type = static_cast<Type>(request.type);
	const std::vector<net::PlayerId> clients
		= m_context.clients_in_game ? m_context.clients_in_game() : std::vector<net::PlayerId>{};
	const bool in_game = std::ranges::find(clients, from) != clients.end();
	net::Reader reader(request.payload);
	if (type == Type::view)
	{
		DialogueView view;
		if (!serialize_view(reader, view) || !reader.at_end())
		{
			++m_counts.malformed;
			core::log::warn("dialogue views: a malformed view request from player {} was dropped", from);
			return;
		}
		if (live(view) && !in_game)
		{
			core::log::info("dialogue views: player {}'s view dropped: it is not in this game", from);
			return;
		}
		// Relayed first: building its texts here may load a string table blocking
		emit(from, view);
		apply(from, std::move(view));
		return;
	}
	if (type == Type::scene)
	{
		SceneEvent scene;
		if (!serialize_scene(reader, scene) || !reader.at_end())
		{
			++m_counts.malformed;
			core::log::warn("dialogue views: a malformed scene request from player {} was dropped", from);
			return;
		}
		if (!in_game)
		{
			return;
		}
		emit_scene(static_cast<std::uint8_t>(Type::scene), from, request.payload);
		apply_scene(from, scene);
		return;
	}
	if (type == Type::scene_state)
	{
		SceneState state;
		if (!serialize_scene_state(reader, state) || !reader.at_end() || state.watcher == from)
		{
			++m_counts.malformed;
			core::log::warn("dialogue views: a malformed scene state request from player {} was dropped", from);
			return;
		}
		if (!in_game)
		{
			return;
		}
		emit_scene(static_cast<std::uint8_t>(Type::scene_state), from, request.payload);
		apply_scene_state(from, state);
		return;
	}
	++m_counts.malformed;
	core::log::warn("dialogue views: a request of unknown type {} from player {} was dropped", request.type, from);
}

void DialogueViews::on_state(
	NetId id, std::uint8_t stream, std::span<const std::byte> bytes, std::uint64_t /*host_time_us*/)
{
	if (id.kind != Kind::player || id.value > 0xFF)
	{
		return;
	}
	const auto player = static_cast<net::PlayerId>(id.value);
	if (player == m_replicator.local())
	{
		return;
	}
	if (stream == watch_stream)
	{
		net::Reader reader(bytes);
		net::PlayerId talker = no_talker;
		if (!reader.u8(talker) || !reader.at_end() || talker == player)
		{
			++m_counts.malformed;
			core::log::warn("dialogue views: player {}'s malformed watch was dropped", player);
			return;
		}
		const auto known = m_watches.find(player);
		const net::PlayerId before = known != m_watches.end() ? known->second : no_talker;
		if (talker == before)
		{
			return;
		}
		if (talker == no_talker)
		{
			m_watches.erase(player);
			core::log::info("dialogue views: player {} stops watching player {}", player, before);
		}
		else
		{
			m_watches[player] = talker;
			core::log::info("dialogue views: player {} watches player {}", player, talker);
		}
	}
}

void DialogueViews::write_state(std::vector<wire::StateEntry>& out)
{
	const NetId self = player_id(m_replicator.local());
	std::vector<std::byte> watch;
	net::Writer(watch).u8(m_watch ? m_watch->talker : no_talker);
	out.push_back({ self, watch_stream, 0, std::move(watch) });
}

void DialogueViews::reset()
{
	end_watch("the replication starts over");
	m_others.clear();
	m_watches.clear();
	// A dialogue under way here goes whole at the next tick the replication can carry it, and a fresh scene state to
	// each watcher that comes back
	m_sent.reset();
	m_scene_stated.clear();
}

void DialogueViews::player_left(net::PlayerId player)
{
	end_view(player);
	end_watch("its talker left", player);
	m_others.erase(player);
	m_watches.erase(player);
}

DialogueViews::View DialogueViews::view() const
{
	View view = m_counts;
	for (const auto& [talker, other] : m_others)
	{
		view.views.push_back(shown_of(talker, other));
	}
	view.watching = watching();
	for (const auto& [player, talker] : m_watches)
	{
		view.watchers.push_back({ player, talker });
	}
	if (m_watch)
	{
		const Watcher own{ m_replicator.local(), m_watch->talker };
		view.watchers.insert(std::ranges::upper_bound(view.watchers, own.player, {}, &Watcher::player), own);
	}
	if (m_own)
	{
		const net::PlayerId local = m_replicator.local();
		const auto at = std::ranges::find_if(view.views,
			[&](const Shown& shown)
			{
				return shown.talker > local;
			});
		view.views.insert(at, { local, *m_own });
	}
	return view;
}

DialogueView& DialogueViews::own_or_question()
{
	if (!m_own || !live(*m_own))
	{
		end_watch("a question begins here");
		m_own = bare(++m_number, DialogueView::Kind::question, Step::line, {});
		core::log::info("dialogue views: question {} begins here", m_number);
	}
	return *m_own;
}

void DialogueViews::publish()
{
	if (!m_own || m_own == m_sent)
	{
		return;
	}
	// An ended view nobody saw under way tells nothing
	if (!m_sent && !live(*m_own))
	{
		m_sent = m_own;
		return;
	}
	if (m_replicator.role() == Replicator::Role::host)
	{
		emit(net::host_player, *m_own);
	}
	else if (m_replicator.role() == Replicator::Role::client && m_replicator.live())
	{
		std::vector<std::byte> payload;
		net::Writer writer(payload);
		DialogueView sent = *m_own;
		if (!serialize_view(writer, sent)
			|| !m_replicator.request(*this, static_cast<std::uint8_t>(Type::view), payload))
		{
			return;
		}
	}
	else
	{
		return;
	}
	m_sent = m_own;
	++m_counts.sent;
}

void DialogueViews::emit(net::PlayerId talker, const DialogueView& view)
{
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	DialogueView sent = view;
	if (!writer.u8(talker) || !serialize_view(writer, sent))
	{
		core::log::warn("dialogue views: player {}'s view could not be written", talker);
		return;
	}
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::view), payload, net::to_all, talker);
}

void DialogueViews::apply(net::PlayerId talker, DialogueView view)
{
	Other& stored = m_others[talker];
	const DialogueView& before = stored.view;
	if (live(view) && (!live(before) || before.number != view.number))
	{
		core::log::info("dialogue views: player {}'s {} {} begins", talker, to_string(view.kind), view.number);
	}
	else if (!live(view) && live(before))
	{
		core::log::info("dialogue views: player {}'s {} {} ends", talker, to_string(view.kind), view.number);
	}
	Other next;
	next.speaker
		= shown(talker, { TextAt::Part::speaker }, view.speaker, Gender::none, &before.speaker, true, stored.speaker);
	next.line = shown(talker, { TextAt::Part::line }, view.line, view.gender, &before.line,
		view.gender == before.gender, stored.line);
	for (std::size_t i = 0; i < view.choices.size(); ++i)
	{
		const bool known = i < before.choices.size() && i < stored.choices.size();
		next.choices.push_back(shown(talker, { TextAt::Part::choice, static_cast<std::uint8_t>(i) }, view.choices[i],
			Gender::none, known ? &before.choices[i] : nullptr, true, known ? stored.choices[i] : ShownText{}));
	}
	next.view = std::move(view);
	stored = std::move(next);
	++m_counts.received;
	if (m_watch && m_watch->talker == talker && (!live(stored.view) || stored.view.number != m_watch->number))
	{
		end_watch("its dialogue ended");
	}
	// At the dialogue's start, so its first line is voiced
	if (talker == m_followed)
	{
		join_followed();
	}
}

std::optional<WatchedScene> DialogueViews::watched_scene() const
{
	return m_scene;
}

SceneStateSpeaker& DialogueViews::scene_speaker(NetId id)
{
	auto& speakers = m_scene->speakers;
	const auto found = std::ranges::find(speakers, id, &SceneStateSpeaker::id);
	if (found != speakers.end())
	{
		return *found;
	}
	SceneStateSpeaker speaker;
	speaker.id = id;
	speakers.push_back(std::move(speaker));
	return speakers.back();
}

void DialogueViews::apply_scene_state(net::PlayerId talker, const SceneState& state)
{
	if (!m_watch || m_watch->talker != talker || state.watcher != m_replicator.local()
		|| state.number != m_watch->number)
	{
		return;
	}
	WatchedScene scene;
	scene.number = state.number;
	scene.shot = state.shot;
	scene.animations = state.animations;
	scene.speakers = state.speakers;
	scene.voice.line = state.voiced; // a line under way at the watch's start is not voiced
	m_scene = std::move(scene);
	m_scene_stated_here = true;
	++m_counts.scene_received;
}

void DialogueViews::apply_scene(net::PlayerId talker, const SceneEvent& event)
{
	// Only after a state for this watch: a second watcher's events wait for its own state
	if (!m_watch || m_watch->talker != talker || !m_scene_stated_here || !m_scene || event.number != m_watch->number)
	{
		return;
	}
	++m_counts.scene_received;
	switch (event.kind)
	{
		case SceneKind::shot:
			m_scene->shot = event.shot;
			break;
		case SceneKind::animation_start:
		{
			const auto found = std::ranges::find(m_scene->animations, event.animation.handle, &SceneAnimation::handle);
			if (found == m_scene->animations.end())
			{
				m_scene->animations.push_back(event.animation);
			}
			else
			{
				*found = event.animation;
			}
			break;
		}
		case SceneKind::animation_end:
			std::erase_if(m_scene->animations,
				[&](const SceneAnimation& a)
				{
					return a.handle == event.animation.handle;
				});
			break;
		case SceneKind::line_animation:
			scene_speaker(event.line.speaker).line = event.line.params;
			break;
		case SceneKind::voice:
			m_scene->voice = event.voice;
			break;
		case SceneKind::place:
		{
			SceneStateSpeaker& speaker = scene_speaker(event.place.id);
			speaker.transform = event.place.transform;
			speaker.hidden = event.place.hidden;
			speaker.visible = event.place.visible;
			break;
		}
	}
}

DialogueViews::ShownText DialogueViews::shown(net::PlayerId talker, TextAt at, const DialogueText& text, Gender gender,
	const DialogueText* before, bool same_gender, const ShownText& shown_before)
{
	if (text.source == Source::none)
	{
		return { text.text, false };
	}
	if (before != nullptr && before->same_key(text) && same_gender)
	{
		return shown_before;
	}
	if (!m_context.build)
	{
		return { text.text, false };
	}
	const auto built = m_context.build(talker, at, text, gender);
	if (!built)
	{
		++m_counts.unbuilt;
		core::log::warn("dialogue views: player {}'s {} {}:{} is not built here: {}; shown as sent", talker,
			describe(at), text.id, text.key, built.error());
		return { text.text, false };
	}
	return { dialogue_text(*built, limit_of(at)), true };
}

DialogueViews::Shown DialogueViews::shown_of(net::PlayerId talker, const Other& other)
{
	Shown shown{ .talker = talker, .view = other.view };
	shown.view.speaker.text = other.speaker.text;
	shown.view.line.text = other.line.text;
	shown.built.speaker = other.speaker.built;
	shown.built.line = other.line.built;
	shown.built.choices.resize(shown.view.choices.size());
	for (std::size_t i = 0; i < shown.view.choices.size() && i < other.choices.size(); ++i)
	{
		shown.view.choices[i].text = other.choices[i].text;
		shown.built.choices[i] = other.choices[i].built;
	}
	return shown;
}

void DialogueViews::end_view(net::PlayerId talker)
{
	const auto found = m_others.find(talker);
	if (found == m_others.end() || !live(found->second.view))
	{
		return;
	}
	const DialogueView& view = found->second.view;
	found->second = Other{ .view = bare(view.number, view.kind, Step::ended, view.npc) };
	end_watch("its dialogue ended", talker);
	emit(talker, found->second.view);
}

void DialogueViews::begin_watch(net::PlayerId talker, const DialogueView& view, bool followed)
{
	m_watch = Watch{ talker, view.number, followed };
	m_scene.reset();
	m_scene_stated_here = false;
	++m_counts.watches;
	core::log::info("dialogue views: this machine watches player {}'s dialogue {} with {}{}", talker, view.number,
		to_string(view.npc), followed ? ", the player it follows" : "");
}

void DialogueViews::join_followed()
{
	const auto found = m_followed ? m_others.find(*m_followed) : m_others.end();
	// A view not known here (after a start over) may still be the one left
	if (found == m_others.end())
	{
		return;
	}
	if (!live(found->second.view))
	{
		m_declined.reset();
		return;
	}
	const DialogueView& view = found->second.view;
	// A question has no NPC, and an NPC not loaded here is a scene this machine cannot show
	if (m_watch || talking(m_replicator.local()) || view.kind != DialogueView::Kind::dialogue
		|| view.npc.kind == Kind::none || m_declined == view.number || !m_context.loaded || !m_context.loaded(view.npc))
	{
		return;
	}
	begin_watch(found->first, view, true);
}

void DialogueViews::end_watch(std::string_view why, std::optional<net::PlayerId> talker)
{
	if (!m_watch || (talker && m_watch->talker != *talker))
	{
		return;
	}
	core::log::info("dialogue views: this machine no longer watches player {}'s dialogue: {}", m_watch->talker, why);
	m_watch.reset();
	m_scene.reset();
	m_scene_stated_here = false;
}

std::string_view to_string(DialogueView::Kind kind) noexcept
{
	switch (kind)
	{
		case DialogueView::Kind::dialogue:
			return "dialogue";
		case DialogueView::Kind::question:
			return "question";
	}
	return "unknown";
}

std::string_view to_string(DialogueView::Step step) noexcept
{
	switch (step)
	{
		case Step::ended:
			return "ended";
		case Step::line:
			return "line";
		case Step::choice:
			return "choice";
		case Step::characters:
			return "choosing characters";
		case Step::trading:
			return "trading";
		case Step::battle:
			return "battle";
	}
	return "unknown";
}

} // namespace e33::game
