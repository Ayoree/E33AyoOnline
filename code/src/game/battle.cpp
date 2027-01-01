#include "battle.hpp"

#include <e33/net/hash.hpp>
#include <e33/net/serialize.hpp>

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <limits>
#include <random>
#include <utility>

namespace e33::game
{

namespace
{

constexpr std::size_t max_battle_state_bytes = 1024 * 1024;
constexpr std::size_t max_buff_path = 1024;
constexpr std::size_t state_part_bytes = wire::max_payload - 4 * sizeof(std::uint32_t);

template<typename Stream> bool serialize(Stream& s, WorldEnemy& enemy)
{
	return serialize(s, enemy.placed) && s.string(enemy.global_id, max_battle_name);
}

template<typename Stream> bool serialize_ids(Stream& s, std::vector<NetId>& ids)
{
	auto count = static_cast<std::uint8_t>(ids.size());
	if (!s.u8(count) || count > max_battle_list)
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		ids.resize(count);
	}
	for (NetId& id : ids)
	{
		if (!serialize(s, id))
		{
			return false;
		}
	}
	return true;
}

template<typename Stream> bool serialize(Stream& s, BattleParams& params)
{
	auto layers = static_cast<std::uint8_t>(params.data_layers.size());
	std::int64_t offset = params.level_offset;
	if (!s.string(params.encounter_table, max_battle_name) || !s.string(params.encounter_row, max_battle_name)
		|| !serialize(s, params.enemy) || !s.u8(params.engagement) || !s.string(params.battle_map, max_battle_name)
		|| !s.u8(layers) || layers > max_battle_list)
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		params.data_layers.resize(layers);
	}
	for (std::string& layer : params.data_layers)
	{
		if (!s.string(layer, max_battle_name))
		{
			return false;
		}
	}
	auto slots = static_cast<std::uint8_t>(params.party.size());
	if (!s.u8(params.flags) || !s.svarint(offset) || !s.u8(slots) || slots > max_battle_list)
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		params.level_offset = static_cast<std::int32_t>(offset);
		params.party.resize(slots);
	}
	for (PartySlot& slot : params.party)
	{
		if (!s.string(slot.character, max_battle_name) || !s.u8(slot.formation))
		{
			return false;
		}
	}
	BattleRewards& rewards = params.rewards;
	std::uint8_t reward_flags = (rewards.progress_luminas ? 1 : 0) | (rewards.override_loot ? 2 : 0);
	auto loot = static_cast<std::uint8_t>(rewards.loot.size());
	if (!s.string(params.music, max_battle_name) || !s.string(params.ambience_start, max_battle_name)
		|| !s.string(params.ambience_end, max_battle_name) || !s.string(params.post_battle, max_battle_name)
		|| !s.u8(params.transition) || !s.u8(params.exit_transition) || !s.f64(params.exit_fade_in)
		|| !s.f64(rewards.experience) || !s.f64(rewards.gold) || !s.u8(reward_flags) || !s.u8(loot)
		|| loot > max_battle_list)
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		rewards.progress_luminas = (reward_flags & 1) != 0;
		rewards.override_loot = (reward_flags & 2) != 0;
		rewards.loot.resize(loot);
	}
	for (auto& [item, count] : rewards.loot)
	{
		std::int64_t amount = count;
		if (!s.string(item, max_battle_name) || !s.svarint(amount))
		{
			return false;
		}
		if constexpr (Stream::reading)
		{
			count = static_cast<std::int32_t>(amount);
		}
	}
	return true;
}

template<typename Stream> bool serialize(Stream& s, Action& action)
{
	std::uint8_t overcharged = action.overcharged ? 1 : 0;
	if (!serialize(s, action.hero) || !s.u8(action.type) || !s.string(action.secondary, max_battle_name)
		|| !serialize_ids(s, action.targets) || !s.u8(overcharged) || overcharged > 1)
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		action.overcharged = overcharged != 0;
	}
	return true;
}

template<typename Stream> bool serialize(Stream& s, Guard& guard)
{
	return serialize(s, guard.hero) && s.u8(guard.flags) && s.f32(guard.window_start_s) && s.f32(guard.window_end_s);
}

template<typename Stream> bool serialize(Stream& s, Combo& combo)
{
	return serialize(s, combo.hero) && s.u8(combo.track) && s.u16(combo.window) && s.u8(combo.flags)
		   && s.f32(combo.offset_s);
}

template<typename Stream> bool serialize_flags(Stream& s, std::vector<bool>& flags)
{
	auto count = static_cast<std::uint8_t>(flags.size());
	if (!s.u8(count) || count > max_battle_list)
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		flags.resize(count);
	}
	for (std::size_t i = 0; i < count; ++i)
	{
		std::uint8_t flag = flags[i] ? 1 : 0;
		if (!s.u8(flag) || flag > 1)
		{
			return false;
		}
		if constexpr (Stream::reading)
		{
			flags[i] = flag != 0;
		}
	}
	return true;
}

template<typename Stream> bool serialize(Stream& s, ComboHistory& history)
{
	return serialize_flags(s, history.successes) && serialize_flags(s, history.perfects);
}

template<typename Stream> bool serialize(Stream& s, CharacterState::Buff& buff)
{
	std::int64_t turns = buff.turns;
	std::int64_t stacks = buff.stacks;
	if (!s.string(buff.name, max_buff_path) || !serialize(s, buff.source) || !s.svarint(turns) || !s.svarint(stacks))
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		if (!std::in_range<std::int32_t>(turns) || !std::in_range<std::int32_t>(stacks))
		{
			return false;
		}
		buff.turns = static_cast<std::int32_t>(turns);
		buff.stacks = static_cast<std::int32_t>(stacks);
	}
	return true;
}

template<typename Stream> bool serialize(Stream& s, CharacterState& state)
{
	std::int64_t shields = state.shields;
	std::int64_t break_bar = state.break_bar;
	auto dead = static_cast<std::uint8_t>(state.dead ? 1 : 0);
	std::uint64_t count = state.buffs.size();
	if (!serialize(s, state.id) || !s.f64(state.hp) || !s.f64(state.ap) || !s.svarint(shields) || !s.svarint(break_bar)
		|| !s.u8(dead) || !s.varint(count))
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		// Each buff needs a name length, a source and two signed counts at minimum.
		if (count > s.remaining() / (net_id_size + 3))
		{
			return false;
		}
		state.shields = static_cast<std::int32_t>(shields);
		state.break_bar = break_bar;
		state.dead = dead != 0;
		state.buffs.resize(count);
	}
	for (CharacterState::Buff& buff : state.buffs)
	{
		if (!serialize(s, buff))
		{
			return false;
		}
		if constexpr (!Stream::reading)
		{
			if (s.size() > max_battle_state_bytes)
			{
				return false;
			}
		}
	}
	auto values = static_cast<std::uint8_t>(state.mechanic.size());
	if (!s.u8(values) || values > max_battle_list)
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		state.mechanic.resize(values);
	}
	for (CharacterState::Value& value : state.mechanic)
	{
		if (!s.string(value.name, max_battle_name) || !s.svarint(value.value))
		{
			return false;
		}
	}
	return true;
}

template<typename Stream> bool serialize(Stream& s, BattleState& state)
{
	auto count = static_cast<std::uint8_t>(state.characters.size());
	if (!s.u8(count) || count > max_battle_list)
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		state.characters.resize(count);
	}
	for (CharacterState& character : state.characters)
	{
		if (!serialize(s, character))
		{
			return false;
		}
	}
	return s.svarint(state.gradient_charges) && s.f64(state.gradient_progress);
}

template<typename Stream> bool serialize(Stream& s, std::array<double, 3>& vector)
{
	return s.f64(vector[0]) && s.f64(vector[1]) && s.f64(vector[2]);
}

template<typename Stream> bool serialize(Stream& s, Shot& shot)
{
	auto hit = static_cast<std::uint8_t>(shot.hit);
	if (!serialize(s, shot.hero) || !s.u16(shot.ordinal) || !s.f32(shot.gap_s) || !s.u8(hit)
		|| hit >= static_cast<std::uint8_t>(Shot::Hit::count) || !serialize(s, shot.target) || !s.u8(shot.external)
		|| !s.string(shot.component, max_battle_name) || !serialize(s, shot.location)
		|| !serialize(s, shot.impact_point) || !serialize(s, shot.normal) || !serialize(s, shot.impact_normal)
		|| !s.string(shot.bone, max_battle_name))
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		shot.hit = static_cast<Shot::Hit>(hit);
	}
	return true;
}

template<typename Stream> bool serialize(Stream& s, LookSample& sample)
{
	return s.u32(sample.battle) && s.u32(sample.turn) && s.u8(sample.aim) && s.f32(sample.clock_s)
		   && s.f32(sample.look.x) && s.f32(sample.look.y);
}

std::string buffs_text(const std::vector<CharacterState::Buff>& buffs)
{
	std::string text;
	for (const CharacterState::Buff& buff : buffs)
	{
		// The class's name is enough to read: "/Game/.../BP_BattleBuff_Burn.BP_BattleBuff_Burn_C"
		const std::string_view path = buff.name;
		const std::string_view name = path.substr(path.find_last_of('.') + 1);
		text += std::format("{}{} {}x{}", text.empty() ? "" : " ", name, buff.turns, buff.stacks);
	}
	return text.empty() ? "none" : text;
}

std::string joined(const std::vector<std::string>& parts)
{
	std::string text;
	for (const std::string& part : parts)
	{
		text += (text.empty() ? "" : "; ") + part;
	}
	return text;
}

std::string hold_name(HoldPoint point)
{
	switch (point)
	{
		case HoldPoint::keyframe:
			return "";
		case HoldPoint::director:
			return " (director)";
		case HoldPoint::projectile:
			return " (projectile)";
		case HoldPoint::flow:
			return " (flow)";
	}
	return "";
}

// The game itself, a map, an area or a save loading: CanStartBattle does not say so
bool loading(Busy busy)
{
	return busy == Busy::no_game || busy == Busy::map_change || busy == Busy::area_change || busy == Busy::save_or_load;
}

std::uint64_t new_seed()
{
	std::random_device device;
	return (static_cast<std::uint64_t>(device()) << 32) ^ device();
}

// A frame's length as `started` carries it
std::uint32_t frame_field(std::uint64_t frame_us)
{
	return static_cast<std::uint32_t>(std::min<std::uint64_t>(frame_us, std::numeric_limits<std::uint32_t>::max()));
}

std::string players_text(const std::set<net::PlayerId>& players)
{
	std::string text;
	for (const net::PlayerId player : players)
	{
		text += std::format("{}{}", text.empty() ? "" : ", ", player);
	}
	return text.empty() ? "none" : text;
}

} // namespace

std::string_view to_string(Move move) noexcept
{
	switch (move)
	{
		case Move::parry:
			return "parry";
		case Move::dodge:
			return "dodge";
		case Move::jump:
			return "jump";
		case Move::gradient_parry:
			return "gradient parry";
		case Move::count:
			break;
	}
	return "?";
}

std::string_view to_string(Stance stance) noexcept
{
	switch (stance)
	{
		case Stance::choose_skill:
			return "choose skill";
		case Stance::choose_item:
			return "choose item";
		case Stance::choose_ultimate:
			return "choose ultimate";
		case Stance::stop_skill:
			return "stop choosing a skill";
		case Stance::stop_item:
			return "stop choosing an item";
		case Stance::stop_ultimate:
			return "stop choosing an ultimate";
		case Stance::start_targeting:
			return "start targeting";
		case Stance::stop_targeting:
			return "stop targeting";
		case Stance::count:
			break;
	}
	return "?";
}

std::string_view Battle::type_name(Type type) noexcept
{
	switch (type)
	{
		case Type::start:
			return "start";
		case Type::engage:
			return "engage";
		case Type::ready:
			return "ready";
		case Type::turn:
			return "turn";
		case Type::action:
			return "action";
		case Type::enemy_action:
			return "enemy action";
		case Type::defense:
			return "defense";
		case Type::guard:
			return "guard";
		case Type::combo:
			return "combo";
		case Type::stance:
			return "stance";
		case Type::end:
			return "end";
		case Type::jump:
			return "jump";
		case Type::free_aim:
			return "free aim";
		case Type::shot:
			return "shot";
		case Type::repair:
			return "repair";
		case Type::retry:
			return "retry";
		case Type::reserve:
			return "reserve";
		case Type::abandon:
			return "abandon";
		case Type::decline:
			return "decline";
		case Type::duel:
			return "duel";
		case Type::retried:
			return "retried";
		case Type::story_battle:
			return "story battle";
		case Type::combo_history:
			return "combo history";
		case Type::combo_exit:
			return "combo exit";
		case Type::story_over:
			return "story over";
		case Type::enemy_picked:
			return "enemy picked";
		case Type::started:
			return "started";
	}
	return "?";
}

std::string Battle::names_of(std::span<const NetId> ids) const
{
	std::string text;
	for (const NetId id : ids)
	{
		text += (text.empty() ? "" : ", ") + name_of(id);
	}
	return text.empty() ? "nobody" : text;
}

std::string Battle::action_text(const Action& action) const
{
	if (action.type == action_free_aim)
	{
		return "free aim";
	}
	std::string text = std::format("action {}", action.type);
	if (!action.secondary.empty())
	{
		text += " " + action.secondary;
	}
	if (!action.targets.empty())
	{
		text += " on " + names_of(action.targets);
	}
	if (action.overcharged)
	{
		text += ", overcharged";
	}
	return text;
}

std::string Battle::guards_text(std::span<const Guard> guards) const
{
	std::string text;
	for (const Guard& guard : guards)
	{
		std::string state;
		const auto flag = [&](std::uint8_t bit, std::string_view name)
		{
			if ((guard.flags & bit) != 0)
			{
				state += (state.empty() ? "" : "+") + std::string(name);
			}
		};
		flag(Guard::parrying, "parrying");
		flag(Guard::dodging, "dodging");
		flag(Guard::jumping, "jumping");
		flag(Guard::gradient_parrying, "gradient parrying");
		text += std::format("{}{} {} ({:.3f} to {:.3f} s)", text.empty() ? "" : ", ", name_of(guard.hero),
			state.empty() ? "open" : state, guard.window_start_s, guard.window_end_s);
	}
	return text.empty() ? "none" : text;
}

std::string Battle::shot_text(const Shot& shot) const
{
	constexpr std::array<std::string_view, 4> hits{ "nothing", "a character", "an external target", "the scenery" };
	std::string text = std::format("{}'s shot {} after {:.3f} s hits {}", name_of(shot.hero), shot.ordinal, shot.gap_s,
		hits[static_cast<std::size_t>(shot.hit)]);
	if (shot.hit == Shot::Hit::character || shot.hit == Shot::Hit::external)
	{
		text += std::format(" {} {}{}", name_of(shot.target),
			shot.hit == Shot::Hit::external ? std::format("target {} ", shot.external) : std::string(), shot.component);
	}
	return text;
}

Battle::Battle(Replicator& replicator, BattleGame& game, Callbacks callbacks)
	: m_replicator(replicator), m_game(game), m_callbacks(std::move(callbacks))
{}

bool Battle::is_host() const noexcept
{
	return m_replicator.role() == Replicator::Role::host;
}

net::PlayerId Battle::local() const noexcept
{
	return m_replicator.local();
}

bool Battle::controls(NetId hero) const
{
	return m_replicator.authority().owns(local(), hero);
}

bool Battle::has_hero(net::PlayerId player) const
{
	return std::ranges::any_of(m_heroes,
		[&](const Hero& hero)
		{
			return m_replicator.authority().owns(player, hero.id);
		});
}

std::vector<net::PlayerId> Battle::players() const
{
	std::vector<net::PlayerId> out{ net::host_player };
	out.insert(out.end(), m_members.begin(), m_members.end());
	return out;
}

std::string Battle::name_of(NetId id) const
{
	const auto hero = std::ranges::find(m_heroes, id, &Hero::id);
	return hero != m_heroes.end() ? hero->name : to_string(id);
}

void Battle::begin(std::uint32_t battle, std::uint64_t seed, const BattleParams& params)
{
	finish();
	m_active = true;
	m_battle = battle;
	m_seed = seed;
	// The story event's battle step ends with whichever battle comes next
	if (std::exchange(m_story_battle_asked, false))
	{
		m_story_battle = battle;
		m_story_battle_ended = false;
	}
	if (params.party.empty())
	{
		m_heroes = m_game.heroes();
	}
	else
	{
		// The game's battle party is the start's (LoadParty)
		m_heroes.clear();
		for (const PartySlot& slot : params.party)
		{
			m_heroes.push_back({ character_id(core::text::to_wide(slot.character)), slot.character });
		}
	}
	std::vector<NetId> ids;
	for (const Hero& hero : m_heroes)
	{
		ids.push_back(hero.id);
	}
	core::log::trace("battle: battle {} begins here, seed {:016x}, heroes {}", battle, seed, names_of(ids));
}

void Battle::finish()
{
	m_active = false;
	m_asked_by.reset();
	m_heroes.clear();
	m_enemy.clear();
	m_pending_start.reset();
	m_turn = 0;
	m_turn_character = {};
	m_ready = false;
	m_ready_for.clear();
	m_own_state.reset();
	m_early_states.clear();
	m_partial_states.clear();
	m_next.clear();
	m_choice_ready = false;
	m_choice_reached = false;
	m_ai_acting.clear();
	m_actions.clear();
	m_stances.clear();
	m_enemy_choices.clear();
	m_local_choices.clear();
	m_enemy_picks.clear();
	m_enemy_calls.clear();
	m_hit_ordinals.clear();
	m_guards.clear();
	m_held_hits.clear();
	m_windows.clear();
	m_combos.clear();
	m_hero_hits.clear();
	m_histories.clear();
	m_exit_points.clear();
	m_verdicts.clear();
	m_stopped.clear();
	m_held_hero_hits.clear();
	m_deferred.clear();
	m_deferred_entries.clear();
	m_slowed.clear();
	m_draw_counts.clear();
	m_jump_windows.clear();
	m_early_jumps.clear();
	m_jump_replays.clear();
	m_shots_fired.clear();
	m_aim_steps.clear();
	m_aiming = {};
	m_actions_came.clear();
	m_actions_run = 0;
	m_aims_replayed = 0;
	m_aim_replaying = false;
	m_aim_clock_s = 0;
	m_looks.clear();
	m_own_aim = {};
	m_own_aims = 0;
	m_sequences = 0;
	m_role = Role::none;
	m_trail.reset();
	m_started.clear();
}

void Battle::host_starting(const BattleParams& params)
{
	if (!is_host() || m_active)
	{
		return;
	}
	if (m_callbacks.starting)
	{
		m_callbacks.starting();
	}
	const auto clients = m_callbacks.clients_in_game();
	if (clients.empty())
	{
		return;
	}
	begin(m_battle + 1, new_seed(), params);
	m_members = { clients.begin(), clients.end() };
	m_asked_by = m_starting_for;
	if (m_asked_by)
	{
		m_asked_battles[*m_asked_by] = m_battle;
	}
	for (const net::PlayerId member : m_members)
	{
		if (member != m_asked_by && m_story_battles.erase(member) != 0)
		{
			core::log::info("battle: player {}'s story battle is dropped: battle {} has it, and its story event takes "
							"that battle's end",
				member, m_battle);
		}
	}
	assign_owners(true);

	std::vector<std::byte> payload;
	net::Writer writer(payload);
	BattleParams copy = params;
	writer.u32(m_battle);
	writer.u64(m_seed);
	serialize(writer, copy);
	writer.u8(static_cast<std::uint8_t>(m_members.size()));
	for (const net::PlayerId member : m_members)
	{
		writer.u8(member);
	}
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::start), payload);
	core::log::info("battle: battle {} with {} player(s): {} {}{}", m_battle, m_members.size() + 1,
		params.encounter_row, params.enemy.global_id,
		m_asked_by ? std::format(", asked for by player {}'s story event", *m_asked_by) : std::string{});
}

void Battle::assign_owners(bool starting)
{
	m_owners_changed = false;
	const auto everyone = players();
	std::map<NetId, net::PlayerId> owners;
	std::map<net::PlayerId, std::size_t> counts;
	for (const net::PlayerId player : everyone)
	{
		counts[player];
	}
	for (const Hero& hero : m_heroes)
	{
		if (const auto owner = m_callbacks.owner_of(hero.name); owner && counts.contains(*owner))
		{
			owners[hero.id] = *owner;
			++counts[*owner];
		}
	}
	for (const Hero& hero : m_heroes)
	{
		if (!owners.contains(hero.id))
		{
			const net::PlayerId fewest = *std::ranges::min_element(everyone,
				[&](net::PlayerId a, net::PlayerId b)
				{
					return counts[a] < counts[b];
				});
			owners[hero.id] = fewest;
			++counts[fewest];
		}
	}
	for (const Hero& hero : m_heroes)
	{
		const net::PlayerId owner = owners[hero.id];
		if (!starting && m_replicator.authority().owner(hero.id) == owner)
		{
			continue;
		}
		m_replicator.grant(hero.id, owner);
		core::log::info("battle: {} belongs to player {}", hero.name, owner);
	}
}

void Battle::owners_changed()
{
	if (is_host() && m_active)
	{
		m_owners_changed = true;
	}
}

void Battle::engage_requested(const BattleParams& params)
{
	if (m_replicator.role() != Replicator::Role::client || !m_replicator.can_request())
	{
		return;
	}
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	BattleParams copy = params;
	serialize(writer, copy);
	m_replicator.request(*this, static_cast<std::uint8_t>(Type::engage), payload);
	core::log::info("battle: engaged {}; the host starts the battle", params.enemy.global_id);
}

void Battle::duel_requested(const BattleParams& params)
{
	if (m_replicator.role() != Replicator::Role::client || !m_replicator.can_request())
	{
		return;
	}
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	BattleParams copy = params;
	serialize(writer, copy);
	m_replicator.request(*this, static_cast<std::uint8_t>(Type::duel), payload);
	core::log::info("battle: a merchant's duel {} with {}; the host starts it", params.encounter_row,
		params.party.empty() ? std::string("no one") : params.party.front().character);
}

void Battle::story_battle_requested(const BattleParams& params)
{
	if (m_replicator.role() != Replicator::Role::client || !m_replicator.can_request())
	{
		return;
	}
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	BattleParams copy = params;
	serialize(writer, copy);
	if (m_replicator.request(*this, static_cast<std::uint8_t>(Type::story_battle), payload))
	{
		m_story_battle_asked = true;
		core::log::info("battle: a story event's battle {}; the host starts it once it can", params.encounter_row);
	}
}

bool Battle::duel_choice(std::string_view character) const
{
	const bool session = m_replicator.role() == Replicator::Role::client
						 || (m_replicator.role() == Replicator::Role::host && !m_callbacks.clients_in_game().empty());
	return !session || m_callbacks.owner_of(character) == local();
}

void Battle::ended()
{
	m_local_battle = 0;
	m_end_flow = 0;
	m_host_ended_us.reset();
	m_declining = false;
	// A start the host sent waits for this game's previous battle to end
	if (!m_active || m_pending_start)
	{
		return;
	}
	core::log::info("battle: battle {} ended here after {} turn(s)", m_battle, m_turn);
	if (is_host())
	{
		for (const Hero& hero : m_heroes)
		{
			m_replicator.grant(hero.id, net::host_player);
		}
		// A client given up at the start played none of it: the check finds it too
		const bool shared = !m_callbacks.clients_in_game().empty();
		const std::optional<net::PlayerId> asked_by = m_asked_by;
		m_members.clear();
		finish();
		std::vector<std::byte> payload;
		net::Writer writer(payload);
		writer.u32(m_battle);
		m_replicator.emit(*this, static_cast<std::uint8_t>(Type::end), payload);
		if (shared && m_callbacks.ended)
		{
			m_callbacks.ended(asked_by);
		}
		return;
	}
	if (m_story_battle == m_battle)
	{
		m_story_battle_ended = true;
	}
	finish();
}

void Battle::ending(std::uint8_t result)
{
	m_end_flow = result;
	core::log::trace("battle: this game's end flow for battle {}: result {}", m_battle, result);
}

void Battle::world_changed()
{
	ended();
	finish();
	m_out_of_step = false;
	m_retrying = false;
	m_reloading = false;
	m_ran_battle = 0;
	m_restart.reset();
	// The story event went with this game's world; the host's check no longer waits for a client out of its game
	m_story_battle_asked = false;
	m_story_battle.reset();
	m_story_battle_ended = false;
}

void Battle::heroes_changed(const std::vector<Hero>& heroes)
{
	if (!m_active)
	{
		return;
	}
	for (const Hero& hero : heroes)
	{
		if (!std::ranges::contains(m_heroes, hero.id, &Hero::id))
		{
			m_heroes.push_back(hero);
			core::log::info("battle: {} joined the battle", hero.name);
		}
	}
	if (is_host())
	{
		assign_owners(false);
	}
}

void Battle::host_ended(std::uint32_t battle)
{
	if (m_local_battle == battle)
	{
		m_host_ended_us = m_callbacks.now_us();
		return;
	}
	if (m_active && m_battle == battle)
	{
		core::log::info("battle: battle {} ended on the host before it started here", battle);
		finish();
	}
}

void Battle::go_out_of_step(std::string_view why, bool ask)
{
	core::log::warn("battle: this game cannot follow the host's battle: {}; the host's game comes again", why);
	m_host_ended_us.reset();
	m_out_of_step = true;
	finish();
	if (const auto& callback = ask ? m_callbacks.out_of_step : m_callbacks.game_coming; callback)
	{
		callback();
	}
}

std::vector<std::string> Battle::differences(const BattleState& here_state, const BattleState& there_state) const
{
	const auto find = [](const BattleState& state, NetId id)
	{
		const auto found = std::ranges::find(state.characters, id, &CharacterState::id);
		return found != state.characters.end() ? &*found : nullptr;
	};
	std::vector<std::string> out;
	for (const CharacterState& here : here_state.characters)
	{
		const CharacterState* there = find(there_state, here.id);
		if (there == nullptr)
		{
			out.push_back(std::format("{} not in the battle there", name_of(here.id)));
			continue;
		}
		if (*there == here)
		{
			continue;
		}
		std::vector<std::string> fields;
		const auto field = [&](std::string_view name, const auto& a, const auto& b)
		{
			if (a != b)
			{
				fields.push_back(std::format("{} {} here, {} there", name, a, b));
			}
		};
		field("HP", here.hp, there->hp);
		field("AP", here.ap, there->ap);
		field("shields", here.shields, there->shields);
		field("break bar", here.break_bar, there->break_bar);
		field("dead", here.dead, there->dead);
		if (here.buffs != there->buffs)
		{
			fields.push_back(std::format("buffs {} here, {} there", buffs_text(here.buffs), buffs_text(there->buffs)));
		}
		const auto value_of = [](const CharacterState& state, const std::string& name)
		{
			const auto found = std::ranges::find(state.mechanic, name, &CharacterState::Value::name);
			return found != state.mechanic.end() ? std::format("{}", found->value) : std::string("none");
		};
		std::set<std::string> names;
		for (const CharacterState* state : { &here, there })
		{
			for (const CharacterState::Value& value : state->mechanic)
			{
				names.insert(value.name);
			}
		}
		for (const std::string& name : names)
		{
			field(name, value_of(here, name), value_of(*there, name));
		}
		std::string text = name_of(here.id);
		for (std::size_t i = 0; i < fields.size(); ++i)
		{
			text += (i == 0 ? " " : ", ") + fields[i];
		}
		out.push_back(std::move(text));
	}
	for (const CharacterState& there : there_state.characters)
	{
		if (find(here_state, there.id) == nullptr)
		{
			out.push_back(std::format("{} not in the battle here", name_of(there.id)));
		}
	}
	if (here_state.gradient_charges != there_state.gradient_charges
		|| here_state.gradient_progress != there_state.gradient_progress)
	{
		out.push_back(
			std::format("the gradient gauge {} charges {} here, {} charges {} there", here_state.gradient_charges,
				here_state.gradient_progress, there_state.gradient_charges, there_state.gradient_progress));
	}
	return out;
}

BattleState Battle::own_state()
{
	BattleState state = m_game.state();
	for (CharacterState& character : state.characters)
	{
		std::ranges::sort(character.buffs);
	}
	return state;
}

bool Battle::send_turn_state(net::PlayerId player, std::uint32_t turn, BattleState& state)
{
	std::vector<std::byte> bytes;
	net::Writer writer(bytes);
	if (!serialize(writer, state) || bytes.size() > max_battle_state_bytes)
	{
		return false;
	}
	std::vector<std::byte> payload;
	for (std::size_t offset = 0; offset < bytes.size(); offset += state_part_bytes)
	{
		payload.clear();
		net::Writer part(payload);
		part.u32(m_battle);
		part.u32(turn);
		part.u32(static_cast<std::uint32_t>(bytes.size()));
		part.u32(static_cast<std::uint32_t>(offset));
		part.raw(std::span(bytes).subspan(offset, std::min(state_part_bytes, bytes.size() - offset)));
		if (is_host())
		{
			m_replicator.emit(*this, static_cast<std::uint8_t>(Type::repair), payload, player);
		}
		else if (!m_replicator.request(*this, static_cast<std::uint8_t>(Type::ready), payload))
		{
			return false;
		}
	}
	return true;
}

bool Battle::receive_turn_state(net::PlayerId player, net::Reader& reader)
{
	std::uint32_t battle = 0;
	std::uint32_t turn = 0;
	std::uint32_t size = 0;
	std::uint32_t offset = 0;
	if (!reader.u32(battle) || !reader.u32(turn) || !reader.u32(size) || !reader.u32(offset)
		|| size > max_battle_state_bytes)
	{
		return false;
	}
	if (!m_active || battle != m_battle || turn <= m_turn || (is_host() && !m_members.contains(player)))
	{
		return true;
	}
	if (!is_host() && (!m_ready || turn != m_turn + 1))
	{
		return true;
	}
	if (!is_host() && size == 0 && offset == 0 && reader.at_end())
	{
		go_out_of_step("the host could not encode the battle repair");
		return true;
	}
	if (offset >= size || reader.remaining() != std::min<std::size_t>(state_part_bytes, size - offset))
	{
		return false;
	}
	auto bytes = reader.rest();
	if (size > state_part_bytes)
	{
		if (offset == 0)
		{
			m_partial_states[player] = { turn, size, {} };
		}
		const auto pending = m_partial_states.find(player);
		if (pending == m_partial_states.end())
		{
			return false;
		}
		PartialState& partial = pending->second;
		if (partial.turn != turn || partial.size != size || partial.bytes.size() != offset)
		{
			return false;
		}
		partial.bytes.insert(partial.bytes.end(), bytes.begin(), bytes.end());
		if (partial.bytes.size() < size)
		{
			return true;
		}
		bytes = partial.bytes;
	}
	net::Reader input(bytes);
	BattleState state;
	const bool complete = serialize(input, state) && input.at_end();
	m_partial_states.erase(player);
	if (!complete)
	{
		return false;
	}
	if (!is_host())
	{
		apply_repair(turn, state);
		return true;
	}
	m_ready_for[player] = std::max(m_ready_for[player], turn);
	core::log::trace("battle: player {} is ready for turn {}", player, turn);
	if (m_own_state && m_own_state->first == turn)
	{
		compare_state(player, turn, state);
	}
	else
	{
		m_early_states[player] = std::make_pair(turn, std::move(state));
	}
	return true;
}

void Battle::compare_state(net::PlayerId player, std::uint32_t turn, const BattleState& theirs)
{
	BattleState& ours = m_own_state->second;
	const std::vector<std::string> found = differences(ours, theirs);
	if (found.empty())
	{
		core::log::trace("battle: player {}'s battle state for turn {} matches the host's", player, turn);
		return;
	}
	++m_counts.state_differences;
	m_state_difference = std::format("player {} at turn {}: {}", player, turn, joined(found));
	core::log::warn("battle: the battle state differs for {}", m_state_difference);

	// Before the turn starts there: the repair comes first
	if (!send_turn_state(player, turn, ours))
	{
		// A zero-length repair tells the guest to request a resync before the turn starts.
		std::vector<std::byte> payload;
		net::Writer writer(payload);
		writer.u32(m_battle);
		writer.u32(turn);
		writer.u32(0);
		writer.u32(0);
		m_replicator.emit(*this, static_cast<std::uint8_t>(Type::repair), payload, player);
		give_up(player, "the battle repair could not be encoded");
		return;
	}
	m_repair = std::format("sent to player {} for turn {}", player, turn);
	core::log::info("battle: player {} gets the host's battle state for turn {}", player, turn);
}

void Battle::apply_repair(std::uint32_t turn, const BattleState& host)
{
	if (!m_ready || turn != m_turn + 1)
	{
		core::log::warn("battle: a repair for turn {} came at turn {}; dropped", turn, m_turn);
		return;
	}
	const BattleState mine = own_state();
	const std::vector<std::string> before = differences(mine, host);
	if (before.empty())
	{
		core::log::trace("battle: the host's battle state for turn {} is this game's already", turn);
		return;
	}
	const auto ids = [](const BattleState& state)
	{
		std::set<NetId> out;
		for (const CharacterState& character : state.characters)
		{
			out.insert(character.id);
		}
		return out;
	};
	if (ids(mine) != ids(host))
	{
		go_out_of_step(
			std::format("its battle has other characters than the host's at turn {}: {}", turn, joined(before)));
		return;
	}
	// The game brings no enemy back into the battle
	for (const CharacterState& here : mine.characters)
	{
		if (here.id.kind == Kind::enemy && here.dead
			&& !std::ranges::find(host.characters, here.id, &CharacterState::id)->dead)
		{
			go_out_of_step(std::format("{} is dead here and alive on the host at turn {}", name_of(here.id), turn));
			return;
		}
	}
	m_game.repair(host);
	const std::vector<std::string> after = differences(own_state(), host);
	if (!after.empty())
	{
		go_out_of_step(std::format("the battle state differs after a repair at turn {}: {}", turn, joined(after)));
		return;
	}
	++m_counts.repairs;
	m_repair = std::format("turn {}: {}", turn, joined(before));
	core::log::info("battle: the battle state was repaired at turn {}: {}", turn, joined(before));
}

void Battle::update_host_end()
{
	// A victory here ends at its player's pace; the check after the battle follows it; a retry here follows the host's,
	// and so does a way back to exploration after a defeat or the host's reload of the battle's save
	if (!m_host_ended_us || m_out_of_step || m_end_flow == battle_victory || m_retrying || m_declining || m_reloading)
	{
		return;
	}
	// A defeat here waits for the host's choice, which went the host's own way
	if (m_end_flow != battle_defeat && m_callbacks.now_us() - *m_host_ended_us < end_grace_us)
	{
		return;
	}
	go_out_of_step(std::format("battle {} is over on the host, not here", m_local_battle));
}

bool Battle::restart_waits(const Restart& restart, net::PlayerId client) const
{
	return restart.owners.contains(client)
		   || std::ranges::any_of(restart.heroes,
			   [&](const std::string& hero)
			   {
				   return m_callbacks.owner_of(hero) == client;
			   });
}

void Battle::update_restart()
{
	if (!m_restart)
	{
		return;
	}
	const std::vector<net::PlayerId> in_game = m_callbacks.clients_in_game();
	const auto playing = [&](net::PlayerId client)
	{
		return std::ranges::contains(in_game, client);
	};
	// One getting the host's game (asked, or after a check) answers nothing: the snapshot's cut has the retry
	std::erase_if(m_restart->unanswered, std::not_fn(playing));
	// A game action or a dialogue that started the battle waits for it, and the host's snapshot for them: a client
	// getting the host's game has it after the retried battle. Nor is a watcher's load waited for.
	const Busy busy = m_game.busy();
	const bool snapshot_comes = busy != Busy::game_action && busy != Busy::dialogue;
	const bool all_playing = std::ranges::all_of(m_restart->clients, playing);
	const bool players_playing = std::ranges::all_of(m_restart->clients,
		[&](net::PlayerId client)
		{
			return playing(client) || !restart_waits(*m_restart, client);
		});
	if (!m_restart->unanswered.empty() || (snapshot_comes && !players_playing))
	{
		return;
	}
	const Restart restart = *std::exchange(m_restart, std::nullopt);
	if (!restart.held)
	{
		return;
	}
	core::log::info("battle: the retried battle {} starts: {}", restart.battle,
		all_playing ? "every player is ready" : "the players getting the host's game have it after the battle");
	if (!m_game.restart())
	{
		core::log::warn("battle: the retried battle {} cannot start here", restart.battle);
	}
}

std::string Battle::kept_text(const KeptStart& kept)
{
	return kept.type == Type::engage ? std::format("engage of {}", kept.params.enemy.global_id)
									 : std::format("duel {}", kept.params.encounter_row);
}

void Battle::keep_start(KeptStart kept)
{
	if (m_kept_start)
	{
		core::log::info("battle: player {}'s {} is dropped: player {}'s {} waits already", kept.from, kept_text(kept),
			m_kept_start->from, kept_text(*m_kept_start));
		return;
	}
	m_kept_start = std::move(kept);
}

void Battle::update_kept_start()
{
	if (!m_kept_start)
	{
		return;
	}
	const auto drop = [&](std::string_view why)
	{
		core::log::info("battle: player {}'s {} is dropped: {}", m_kept_start->from, kept_text(*m_kept_start), why);
		m_kept_start.reset();
	};
	const Busy busy = m_game.busy();
	if (m_active && m_end_flow == battle_victory)
	{
		// This game's previous battle shows its results: the menus' first step closes them, and its cleanup follows
		(void)m_game.close_menus();
	}
	else if (m_active)
	{
		drop("a battle runs here");
	}
	else if (busy == Busy::save_or_load)
	{
		// The game menu's close saves: the engager's transition waits for the start
		return;
	}
	else if (loading(busy))
	{
		drop("this game loads");
	}
	else if (!std::ranges::contains(m_callbacks.clients_in_game(), m_kept_start->from))
	{
		drop("it is not in this game");
	}
	else if (m_game.close_menus())
	{
		start_for(*std::exchange(m_kept_start, std::nullopt));
	}
}

void Battle::start_for(const KeptStart& kept)
{
	if (kept.type == Type::duel)
	{
		if (!m_game.duel(kept.params))
		{
			core::log::info("battle: player {} asked for the duel {}, which cannot start here", kept.from,
				kept.params.encounter_row);
		}
		return;
	}
	const std::string& enemy = kept.params.enemy.global_id;
	switch (m_game.engage(kept.params.enemy, kept.params.engagement))
	{
		case BattleGame::Engaged::started:
			return;
		case BattleGame::Engaged::no_enemy:
			// Its start reaches host_starting within it through the game's start hook
			if (m_game.duel(kept.params))
			{
				++m_counts.hostless_engages;
				core::log::info("battle: player {} engaged {}, which this game has not loaded; started from its "
								"enemy's parameters",
					kept.from, enemy);
				return;
			}
			break;
		case BattleGame::Engaged::cannot_start:
			break;
	}
	core::log::info("battle: player {} engaged {}, which cannot start a battle here", kept.from, enemy);
}

void Battle::update_story_battles()
{
	if (m_story_battles.empty())
	{
		return;
	}
	const std::vector<net::PlayerId> in_game = m_callbacks.clients_in_game();
	std::erase_if(m_story_battles,
		[&](const auto& entry)
		{
			if (std::ranges::contains(in_game, entry.first))
			{
				return false;
			}
			core::log::info(
				"battle: player {}'s story battle is dropped: its story event went with its game", entry.first);
			return true;
		});
	// Behind a kept engage or duel, whose wait takes this tick's menu step
	if (m_kept_start || m_story_battles.empty())
	{
		return;
	}
	if (m_active)
	{
		if (m_end_flow == battle_victory)
		{
			(void)m_game.close_menus();
		}
		return;
	}
	if (loading(m_game.busy()) || !m_game.close_menus())
	{
		return;
	}
	// The duel's start, which reaches host_starting within it through the game's start hook
	const auto [requester, params] = *m_story_battles.begin();
	m_starting_for = requester;
	const bool started = m_game.duel(params);
	m_starting_for.reset();
	if (started)
	{
		m_story_battles.erase(requester);
		core::log::info("battle: player {}'s story battle {} started", requester, params.encounter_row);
	}
}

void Battle::update_story_over()
{
	// The safe moment of the check after a battle: the story event's writes after it went out before this
	if (!m_story_battle || !m_story_battle_ended || m_active || m_game.busy() != Busy::none
		|| !m_replicator.can_request())
	{
		return;
	}
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u32(*m_story_battle);
	if (m_replicator.request(*this, static_cast<std::uint8_t>(Type::story_over), payload))
	{
		core::log::info("battle: the story event after battle {} is over here", *m_story_battle);
		m_story_battle.reset();
		m_story_battle_ended = false;
	}
}

void Battle::drop_members()
{
	if (m_members.empty())
	{
		return;
	}
	const std::vector<net::PlayerId> in_game = m_callbacks.clients_in_game();
	std::vector<net::PlayerId> gone;
	std::ranges::copy_if(m_members, std::back_inserter(gone),
		[&](net::PlayerId member)
		{
			return std::ranges::find(in_game, member) == in_game.end();
		});
	// The host's own map change (a defeat's load of its last save, a reloading retry) ends the battle anyway
	const bool along = m_callbacks.traveling();
	for (const net::PlayerId member : gone)
	{
		if (along)
		{
			give_up(member, "it loads the host's map change with it", core::log::Level::info);
		}
		else
		{
			give_up(member, "it waits for the host's game");
		}
	}
}

void Battle::turn_requested()
{
	if (!m_active || m_ready)
	{
		return;
	}
	m_ready = true;
	m_ready_since_us = m_callbacks.now_us();
	core::log::trace("battle: this game asks for turn {}", m_turn + 1);
	BattleState state = own_state();
	if (!is_host())
	{
		if (!send_turn_state(net::host_player, m_turn + 1, state))
		{
			go_out_of_step("the battle state could not be sent");
		}
		return;
	}
	const std::uint32_t turn = m_turn + 1;
	m_own_state = std::make_pair(turn, std::move(state));
	for (auto it = m_early_states.begin(); it != m_early_states.end();)
	{
		if (it->second.first == turn)
		{
			compare_state(it->first, turn, it->second.second);
		}
		it = it->second.first <= turn ? m_early_states.erase(it) : std::next(it);
	}
}

NetId Battle::turn_starting(NetId character)
{
	if (!m_active)
	{
		return character;
	}
	if (is_host())
	{
		new_turn(m_turn + 1, character);
		core::log::trace("battle: turn {} is {}", m_turn, name_of(character));
		std::vector<std::byte> payload;
		net::Writer writer(payload);
		writer.u32(m_battle);
		writer.u32(m_turn);
		serialize(writer, character);
		m_replicator.emit(*this, static_cast<std::uint8_t>(Type::turn), payload);
		return character;
	}
	forget_started_turns();
	if (m_next.empty())
	{
		core::log::warn("battle: a turn of {} started here without the host's", name_of(character));
		new_turn(m_turn + 1, character);
		return character;
	}
	const auto [turn, hosts] = m_next.front();
	m_next.pop_front();
	if (hosts != character)
	{
		++m_counts.turn_differences;
		core::log::warn("battle: the turn order differs: turn {} is {} here, {} on the host", turn, name_of(character),
			name_of(hosts));
	}
	new_turn(turn, hosts);
	core::log::trace("battle: turn {} is {} (this game's own next was {})", turn, name_of(hosts), name_of(character));
	return hosts;
}

// A client: the host's turns this machine has already started without them
void Battle::forget_started_turns()
{
	std::erase_if(m_next,
		[&](const std::pair<std::uint32_t, NetId>& next)
		{
			return next.first <= m_turn;
		});
}

void Battle::new_turn(std::uint32_t turn, NetId character)
{
	if (m_trail)
	{
		end_trail("its turn ended");
	}
	m_sequences = 0;
	m_role = Role::none;
	std::erase_if(m_started,
		[&](const auto& entry)
		{
			return std::get<0>(entry.first) < turn;
		});
	m_turn = turn;
	std::erase_if(m_partial_states,
		[turn](const auto& entry)
		{
			return entry.second.turn <= turn;
		});
	m_turn_character = character;
	m_choice_ready = false;
	m_choice_reached = false;
	m_ai_acting.clear();
	m_enemy_calls.clear();
	m_hit_ordinals.clear();
	m_windows.clear();
	m_hero_hits.clear();
	m_exit_points.clear();
	m_stopped.clear();
	m_draw_counts.clear();
	m_jump_windows.clear();
	m_early_jumps.clear();
	m_jump_replays.clear();
	m_shots_fired.clear();
	m_aiming = {};
	m_actions_run = 0;
	m_aims_replayed = 0;
	m_aim_replaying = false;
	m_aim_clock_s = 0;
	m_own_aim = {};
	m_own_aims = 0;
	std::erase_if(m_aim_steps,
		[&](const AimStep& step)
		{
			return step.turn < turn;
		});
	std::erase_if(m_looks,
		[&](const LookSample& sample)
		{
			return sample.turn < turn;
		});
	std::erase_if(m_actions_came,
		[&](const auto& entry)
		{
			return entry.first.first < turn;
		});
	std::erase_if(m_actions,
		[&](const auto& entry)
		{
			return entry.first < turn;
		});
	std::erase_if(m_stances,
		[&](const auto& entry)
		{
			return std::get<0>(entry) < turn;
		});
	std::erase_if(m_enemy_choices,
		[&](const EnemyChoice& choice)
		{
			return choice.turn < turn;
		});
	std::erase_if(m_local_choices,
		[&](const auto& entry)
		{
			return std::get<0>(entry.first) < turn;
		});
	std::erase_if(m_enemy_picks,
		[&](const auto& entry)
		{
			return std::get<0>(entry.first) < turn;
		});
	std::erase_if(m_guards,
		[&](const auto& entry)
		{
			return std::get<0>(entry.first) < turn;
		});
	std::erase_if(m_combos,
		[&](const auto& entry)
		{
			return std::get<0>(entry.first) < turn;
		});
	std::erase_if(m_histories,
		[&](const auto& entry)
		{
			return std::get<0>(entry.first) < turn;
		});
	std::erase_if(m_verdicts,
		[&](const auto& entry)
		{
			return std::get<0>(entry.first) < turn;
		});
}

bool Battle::player_choice(NetId hero)
{
	if (!m_active)
	{
		return true;
	}
	if (controls(hero))
	{
		core::log::trace("battle: {}'s choice is this player's", name_of(hero));
		return true;
	}
	m_choice_ready = true;
	m_choice_reached = true;
	core::log::trace("battle: {}'s choice is its owner's; its action comes from there", name_of(hero));
	return false;
}

void Battle::chose(const Action& action)
{
	if (!m_active || !controls(action.hero))
	{
		return;
	}
	++m_counts.actions;
	core::log::trace("battle: {} chose {}", name_of(action.hero), action_text(action));
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	Action copy = action;
	writer.u32(m_battle);
	writer.u32(m_turn);
	serialize(writer, copy);
	send(Type::action, payload);
}

void Battle::stance(NetId hero, Stance stance)
{
	if (!m_active || !controls(hero))
	{
		return;
	}
	core::log::trace("battle: {} takes the stance {}", name_of(hero), to_string(stance));
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u32(m_battle);
	writer.u32(m_turn);
	serialize(writer, hero);
	writer.u8(static_cast<std::uint8_t>(stance));
	send(Type::stance, payload);
}

void Battle::ai_acting(NetId character)
{
	if (m_active)
	{
		m_ai_acting.insert(character);
		core::log::trace("battle: {} acts on its own (AI)", name_of(character));
	}
}

void Battle::enemy_skill(NetId character, const std::string& skill)
{
	if (!m_active)
	{
		return;
	}
	const std::uint32_t ordinal = ++m_enemy_calls[character];
	if (is_host())
	{
		m_enemy_choices.push_back({ m_turn, character, ordinal, skill, 0, false, false, m_callbacks.now_us() });
		core::log::trace("battle: {} picked {} (call {})", name_of(character), skill, ordinal);
		send_enemy_choices();
		if (!m_enemy_choices.back().sent)
		{
			++m_counts.enemy_waits;
			core::log::trace("battle: {}'s {} (call {}) waits for the clients' own AI to pick it", name_of(character),
				skill, ordinal);
		}
		return;
	}
	const auto key = std::make_tuple(m_turn, character, ordinal);
	m_local_choices[key] = skill;
	core::log::trace(
		"battle: {}'s own AI picked {} (call {}); the host's choice runs instead", name_of(character), skill, ordinal);
	{
		std::vector<std::byte> payload;
		net::Writer writer(payload);
		NetId id = character;
		writer.u32(m_battle);
		writer.u32(m_turn);
		serialize(writer, id);
		writer.u32(ordinal);
		m_replicator.request(*this, static_cast<std::uint8_t>(Type::enemy_picked), payload);
	}
	const auto hosts = std::ranges::find_if(m_enemy_choices,
		[&](const EnemyChoice& choice)
		{
			return std::make_tuple(choice.turn, choice.character, choice.ordinal) == key;
		});
	if (hosts != m_enemy_choices.end() && hosts->skill != skill)
	{
		++m_counts.enemy_differences;
		core::log::warn("battle: an enemy's action differs: {} picked {} here, {} on the host", name_of(character),
			skill, hosts->skill);
	}
}

void Battle::defended(NetId hero, Move move)
{
	if (!m_active || !controls(hero))
	{
		return;
	}
	core::log::trace("battle: {} defended: {}", name_of(hero), to_string(move));
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u32(m_battle);
	writer.u32(m_turn);
	serialize(writer, hero);
	writer.u8(static_cast<std::uint8_t>(move));
	send(Type::defense, payload);
}

void Battle::sequence_started(NetId character, std::span<const NetId> touched)
{
	if (!m_active || character != m_turn_character)
	{
		return;
	}
	const std::uint16_t sequence = ++m_sequences;
	if (m_trail)
	{
		// The rate reaches the character's current sequence, now this one
		end_trail("its character started another", false);
	}
	const auto everyone = players();
	std::set<net::PlayerId> deciders;
	const auto decide = [&](NetId hero)
	{
		const net::PlayerId owner = m_replicator.authority().owner(hero);
		if (std::ranges::contains(m_heroes, hero, &Hero::id) && std::ranges::contains(everyone, owner))
		{
			deciders.insert(owner);
		}
	};
	if (std::ranges::contains(m_heroes, character, &Hero::id))
	{
		decide(character);
	}
	else
	{
		std::ranges::for_each(touched, decide);
	}

	if (deciders.contains(local()))
	{
		m_role = Role::decider;
		core::log::trace("battle: {}'s sequence {} started; this player decides it", name_of(character), sequence);
		std::vector<std::byte> payload;
		net::Writer writer(payload);
		writer.u32(m_battle);
		writer.u32(m_turn);
		serialize(writer, character);
		writer.u16(sequence);
		writer.u32(frame_field(m_frame_us));
		send(Type::started, payload);
		return;
	}
	m_role = Role::follower;
	Trail trail{ character, sequence, std::move(deciders), m_callbacks.now_us() };
	if (trailing(trail))
	{
		core::log::trace("battle: {}'s sequence {} started behind its deciders, player(s) {}", name_of(character),
			sequence, players_text(trail.deciders));
		return;
	}
	++m_counts.trails;
	core::log::trace("battle: {}'s sequence {} trails its deciders, player(s) {}", name_of(character), sequence,
		players_text(trail.deciders));
	m_trail = std::move(trail);
	m_game.set_sequence_rate(character, trail_rate);
}

void Battle::sequence_ended(NetId character)
{
	if (m_trail && m_trail->character == character)
	{
		end_trail("its sequence ended", false);
	}
}

bool Battle::trailing(const Trail& trail) const
{
	const auto started = m_started.find({ m_turn, trail.character, trail.sequence });
	const auto lag = static_cast<std::int64_t>(
		static_cast<double>(m_callbacks.now_us() - trail.since_us) * (1.0 - static_cast<double>(trail_rate)));
	return std::ranges::all_of(trail.deciders,
		[&](net::PlayerId decider)
		{
			if (started == m_started.end())
			{
				return false;
			}
			const auto found = started->second.find(decider);
			if (found == started->second.end())
			{
				return false;
			}
			const std::int64_t arrival
				= static_cast<std::int64_t>(found->second.at_us) - static_cast<std::int64_t>(trail.since_us);
			return lag >= arrival + static_cast<std::int64_t>(found->second.frame_us + m_frame_us);
		});
}

void Battle::update_trail()
{
	if (!m_trail)
	{
		return;
	}
	// A client learns of a decider's leave or give-up from the host's grant of its heroes
	const auto everyone = players();
	std::erase_if(m_trail->deciders,
		[&](net::PlayerId decider)
		{
			return !std::ranges::contains(everyone, decider) || !has_hero(decider);
		});
	if (trailing(*m_trail))
	{
		end_trail(m_trail->deciders.empty() ? "its deciders are out of the battle" : "it trails its deciders");
	}
}

void Battle::end_trail(std::string_view why, bool restore)
{
	const Trail trail = *std::exchange(m_trail, std::nullopt);
	core::log::trace("battle: the trail of {}'s sequence {} ends: {}", name_of(trail.character), trail.sequence, why);
	if (restore)
	{
		m_game.set_sequence_rate(trail.character, 1.0f);
	}
}

void Battle::count_hold(NetId character)
{
	++m_counts.holds;
	if (character != m_turn_character)
	{
		return;
	}
	if (m_role == Role::follower)
	{
		++m_counts.follower_holds;
	}
	else if (m_role == Role::decider)
	{
		++m_counts.decider_holds;
	}
	if (m_trail && m_trail->character == character)
	{
		end_trail("a hold of it here");
	}
}

std::optional<Battle::HitRelease> Battle::hit(
	NetId attacker, std::span<const NetId> touched, std::vector<Guard> own, HoldPoint point)
{
	if (!m_active)
	{
		return HitRelease{};
	}
	const std::uint16_t ordinal = ++m_hit_ordinals[attacker];
	const HitKey key{ m_turn, attacker, ordinal };
	if (attacker == m_turn_character && m_role == Role::follower
		&& std::ranges::any_of(touched,
			[&](NetId hero)
			{
				return controls(hero);
			}))
	{
		m_role = Role::decider;
		if (m_trail)
		{
			end_trail("it targets this player's hero now");
		}
	}
	// Sent with no hero alive too: an attacker's acquired targets keep a hero an earlier hit killed, and the others
	// wait for its owner
	if (std::ranges::any_of(m_heroes,
			[&](const Hero& hero)
			{
				return controls(hero.id);
			}))
	{
		++m_counts.guards;
		std::vector<std::byte> payload;
		net::Writer writer(payload);
		writer.u32(m_battle);
		writer.u32(m_turn);
		serialize(writer, attacker);
		writer.u16(ordinal);
		writer.u8(static_cast<std::uint8_t>(own.size()));
		for (Guard& guard : own)
		{
			serialize(writer, guard);
		}
		send(Type::guard, payload);
		core::log::trace(
			"battle: this player's guards at {}'s hit {}: {}", name_of(attacker), ordinal, guards_text(own));
		m_guards[key][local()] = std::move(own);
	}

	HeldHit held{ attacker, ordinal, {}, { touched.begin(), touched.end() }, m_callbacks.now_us(), point };
	const auto everyone = players();
	for (const NetId hero : touched)
	{
		const net::PlayerId owner = m_replicator.authority().owner(hero);
		if (owner != local() && std::ranges::contains(everyone, owner))
		{
			held.needed.insert(owner);
		}
	}
	if (hit_complete(held))
	{
		HitRelease release;
		for (const NetId hero : held.touched)
		{
			const net::PlayerId owner = m_replicator.authority().owner(hero);
			const Guard* guard = owner != local() ? find_guard(key, owner, hero) : nullptr;
			if (guard != nullptr)
			{
				release.guards.push_back(*guard);
			}
		}
		core::log::trace("battle: {}'s hit {}{} touching {} goes on at once, others' guards {}", name_of(attacker),
			ordinal, hold_name(point), names_of(held.touched), guards_text(release.guards));
		return release;
	}
	count_hold(attacker);
	const std::vector<NetId> jumps = pending_jumps(attacker);
	core::log::trace("battle: {}'s hit {}{} touching {} waits for the guards of player(s) {}{}", name_of(attacker),
		ordinal, hold_name(point), names_of(held.touched), players_text(held.needed),
		jumps.empty() ? std::string() : " and the jump verdicts of " + names_of(jumps));
	if (point == HoldPoint::projectile)
	{
		++m_counts.projectile_holds;
	}
	if (point == HoldPoint::flow)
	{
		++m_counts.flow_holds;
	}
	m_held_hits.push_back(std::move(held));
	return std::nullopt;
}

bool Battle::defer_entry(NetId attacker, std::wstring function, std::int32_t entry)
{
	if (!m_active || !attacker_held(attacker))
	{
		return false;
	}
	++m_counts.entries_deferred;
	core::log::trace("battle: {}'s code resumed at {} waits behind its held hit", name_of(attacker), entry);
	m_deferred_entries[attacker].push_back({ std::move(function), entry, std::nullopt });
	return true;
}

bool Battle::defer_call(NetId character, std::uint32_t call)
{
	if (!m_active || !holding(character))
	{
		return false;
	}
	++m_counts.calls_deferred;
	core::log::trace("battle: {}'s call {} waits behind its hold; its sequence stands still", name_of(character), call);
	m_deferred_entries[character].push_back({ {}, 0, call });
	return true;
}

bool Battle::attacker_held(NetId attacker) const
{
	return std::ranges::contains(m_held_hits, attacker, &HeldHit::attacker);
}

bool Battle::holding(NetId character) const
{
	return attacker_held(character) || std::ranges::contains(m_held_hero_hits, character, &HeldHeroHit::hero)
		   || std::ranges::any_of(m_windows,
			   [&](const auto& entry)
			   {
				   return entry.first.first == character && entry.second.held;
			   });
}

void Battle::replay_entries(NetId character)
{
	// Each one through its hook as the game makes it, where a hit not ready holds the character again; looked up anew
	// after each, as the game's call may end the battle
	for (auto found = m_deferred_entries.find(character); found != m_deferred_entries.end() && !holding(character);
		found = m_deferred_entries.find(character))
	{
		const DeferredEntry deferred = std::move(found->second.front());
		found->second.pop_front();
		if (found->second.empty())
		{
			m_deferred_entries.erase(found);
		}
		if (deferred.call)
		{
			core::log::trace("battle: {}'s call {} is made after its hold", name_of(character), *deferred.call);
			m_game.replay_call(character, *deferred.call);
			continue;
		}
		core::log::trace("battle: {}'s code resumes at {} after its hold", name_of(character), deferred.entry);
		m_game.replay_entry(character, deferred.function, deferred.entry);
	}
}

float Battle::slow_factor(std::uint64_t held_us) noexcept
{
	return slow_rate * static_cast<float>(std::exp(-static_cast<double>(held_us) / static_cast<double>(slow_decay_us)));
}

void Battle::update_slow()
{
	const std::uint64_t now = m_callbacks.now_us();
	// Each held character's oldest hold: the rate it had before it is the one every later hold keeps
	std::map<NetId, std::uint64_t> since;
	const auto add = [&](NetId character, std::uint64_t at)
	{
		const auto [found, added] = since.try_emplace(character, at);
		found->second = std::min(found->second, at);
	};
	for (const HeldHit& held : m_held_hits)
	{
		add(held.attacker, held.since_us);
	}
	for (const HeldHeroHit& held : m_held_hero_hits)
	{
		add(held.hero, held.since_us);
	}
	for (const auto& [key, window] : m_windows)
	{
		if (window.held)
		{
			add(key.first, window.held_since_us);
		}
	}
	m_slowed.clear();
	for (const auto& [character, at] : since)
	{
		// Its time reached a call that waits behind the hold: the next hit, or its end
		const auto deferred = m_deferred_entries.find(character);
		const bool reached = (deferred != m_deferred_entries.end()
								 && std::ranges::any_of(deferred->second,
									 [](const DeferredEntry& entry)
									 {
										 return entry.call.has_value();
									 }))
							 || std::ranges::any_of(m_deferred,
								 [&](const auto& entry)
								 {
									 return entry.first.first == character && !entry.second.empty();
								 });
		const float factor = reached ? 0.0f : slow_factor(now - at);
		m_slowed.emplace(character, factor);
		m_game.slow_hold(character, factor);
	}
}

bool Battle::hit_complete(const HeldHit& held) const
{
	const HitKey key{ m_turn, held.attacker, held.ordinal };
	return std::ranges::all_of(held.needed,
			   [&](net::PlayerId owner)
			   {
				   return has_guards(owner, key);
			   })
		   && pending_jumps(held.attacker).empty();
}

std::vector<NetId> Battle::pending_jumps(NetId attacker) const
{
	std::vector<NetId> out;
	const auto everyone = players();
	for (const auto& [hero, window] : m_jump_windows)
	{
		const net::PlayerId owner = m_replicator.authority().owner(hero);
		if (window.attacker == attacker && !window.verdict && owner != local()
			&& std::ranges::contains(everyone, owner))
		{
			out.push_back(hero);
		}
	}
	return out;
}

void Battle::jump_window(NetId hero, NetId attacker)
{
	if (!m_active)
	{
		return;
	}
	JumpWindow window{ attacker };
	const auto early = std::ranges::find(m_early_jumps, hero, &EarlyJump::hero);
	if (early != m_early_jumps.end() && early->attacker == attacker)
	{
		window.verdict = true;
		// The hit it answers has just gone on here; its counter runs at the next tick, outside the game's call of it
		if (early->result == Jump::pressed)
		{
			m_jump_replays.emplace_back(hero, attacker);
		}
		m_early_jumps.erase(early);
	}
	m_jump_windows[hero] = window;
	core::log::trace("battle: {}'s jump counter window opened against {} at its hit {}{}", name_of(hero),
		name_of(attacker), m_hit_ordinals[attacker], window.verdict ? "; its owner's verdict came first" : "");
}

void Battle::jump_countered(NetId hero, NetId attacker)
{
	if (!m_active || !controls(hero))
	{
		return;
	}
	if (const auto window = m_jump_windows.find(hero); window != m_jump_windows.end())
	{
		window->second.verdict = true;
	}
	++m_counts.jumps;
	core::log::trace("battle: {} counters its jump on {}", name_of(hero), name_of(attacker));
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u32(m_battle);
	writer.u32(m_turn);
	serialize(writer, hero);
	serialize(writer, attacker);
	writer.u8(static_cast<std::uint8_t>(Jump::pressed));
	send(Type::jump, payload);
}

void Battle::jump_missed(NetId hero, NetId attacker)
{
	if (!m_active || !controls(hero))
	{
		return;
	}
	if (const auto window = m_jump_windows.find(hero); window != m_jump_windows.end())
	{
		window->second.verdict = true;
	}
	core::log::trace(
		"battle: {}'s jump counter window against {} closed with no counter", name_of(hero), name_of(attacker));
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u32(m_battle);
	writer.u32(m_turn);
	serialize(writer, hero);
	serialize(writer, attacker);
	writer.u8(static_cast<std::uint8_t>(Jump::missed));
	send(Type::jump, payload);
}

void Battle::free_aim_started(NetId hero)
{
	if (!m_active || !controls(hero))
	{
		return;
	}
	m_last_shot_us = m_callbacks.now_us();
	m_own_aim = hero;
	++m_own_aims;
	m_own_aim_us = m_last_shot_us;
	core::log::trace("battle: {} starts free aim {} of turn {}", name_of(hero), m_own_aims, m_turn);
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u32(m_battle);
	writer.u32(m_turn);
	serialize(writer, hero);
	writer.u8(static_cast<std::uint8_t>(FreeAim::start));
	writer.f32(0.0f);
	send(Type::free_aim, payload);
}

void Battle::shot_fired(Shot shot)
{
	if (!m_active || !controls(shot.hero))
	{
		return;
	}
	const std::uint64_t now = m_callbacks.now_us();
	shot.ordinal = ++m_shots_fired[shot.hero];
	shot.gap_s = static_cast<float>(now - m_last_shot_us) / 1'000'000.0f;
	m_last_shot_us = now;
	++m_counts.shots;
	core::log::trace("battle: {}", shot_text(shot));
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u32(m_battle);
	writer.u32(m_turn);
	serialize(writer, shot);
	send(Type::shot, payload);
}

void Battle::free_aim_cancelled(NetId hero)
{
	if (!m_active || !controls(hero))
	{
		return;
	}
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u32(m_battle);
	writer.u32(m_turn);
	serialize(writer, hero);
	writer.u8(static_cast<std::uint8_t>(FreeAim::cancel));
	writer.f32(static_cast<float>(m_callbacks.now_us() - m_last_shot_us) / 1'000'000.0f);
	core::log::trace("battle: {} cancels its free aim", name_of(hero));
	send(Type::free_aim, payload);
}

void Battle::free_aim_ended(NetId hero)
{
	if (!m_active || !m_aim_replaying || hero != m_aiming)
	{
		return;
	}
	// The owner chooses again: its next action runs here when it comes
	m_aim_replaying = false;
	m_choice_ready = true;
	core::log::trace("battle: {}'s replayed free aim ended; its choice is reached again", name_of(hero));
}

bool Battle::has_guards(net::PlayerId owner, const HitKey& key) const
{
	const auto found = m_guards.find(key);
	return found != m_guards.end() && found->second.contains(owner);
}

const Guard* Battle::find_guard(const HitKey& key, net::PlayerId owner, NetId hero) const
{
	const auto found = m_guards.find(key);
	if (found == m_guards.end())
	{
		return nullptr;
	}
	const auto from = found->second.find(owner);
	if (from == found->second.end())
	{
		return nullptr;
	}
	const auto guard = std::ranges::find(from->second, hero, &Guard::hero);
	return guard != from->second.end() ? &*guard : nullptr;
}

void Battle::release(const HeldHit& held)
{
	const HitKey key{ m_turn, held.attacker, held.ordinal };
	std::vector<Guard> guards;
	std::vector<NetId> cleared;
	for (const NetId hero : held.touched)
	{
		const net::PlayerId owner = m_replicator.authority().owner(hero);
		// This machine's own heroes too: the held hit lands after its keyframe here, and the guard taken there decides,
		// as on the machines it went on at once
		if (const Guard* guard = find_guard(key, owner, hero))
		{
			guards.push_back(*guard);
		}
		else if (owner != local())
		{
			cleared.push_back(hero);
		}
	}
	core::log::trace("battle: {}'s hit {} goes on here: guards {}, cleared {}", name_of(held.attacker), held.ordinal,
		guards_text(guards), names_of(cleared));
	m_game.release_hit(held.attacker, guards, cleared);
}

void Battle::combo_window_pre(NetId hero, std::uint8_t track, bool interrupted)
{
	if (!m_active)
	{
		return;
	}
	Window& window = m_windows[{ hero, track }];
	window = Window{ static_cast<std::uint16_t>(window.ordinal + 1) };
	const bool ours = controls(hero);
	if (!interrupted && !ours)
	{
		// The owner's combo failed before this window: this game's fails now, before its pre keyframe reads the
		// timeline
		const auto result = m_combos.find({ m_turn, hero, track, window.ordinal });
		if (result != m_combos.end() && (result->second.flags & Combo::unopened) != 0)
		{
			replay_combo(hero, track, window, result->second, "before it");
			interrupted = true;
		}
	}
	if (interrupted)
	{
		core::log::trace("battle: {}'s combo window {} of track {} does not open: the skill's combo failed before it",
			name_of(hero), window.ordinal, track);
		if (ours)
		{
			send_combo(Combo{ hero, track, window.ordinal, Combo::unopened, 0 });
		}
		return;
	}
	window.input = true;
}

void Battle::combo_window_start(NetId hero, std::uint8_t track)
{
	if (!m_active)
	{
		return;
	}
	Window& window = m_windows[{ hero, track }];
	window.open = true;
	window.started_us = m_callbacks.now_us();
	core::log::trace("battle: {}'s combo window {} of track {} opens", name_of(hero), window.ordinal, track);
}

bool Battle::combo_window_end(NetId hero, std::uint8_t track)
{
	if (!m_active)
	{
		return true;
	}
	Window& window = m_windows[{ hero, track }];
	if (controls(hero))
	{
		if (window.input && !window.pressed)
		{
			core::log::trace("battle: {} missed its combo window {} of track {}", name_of(hero), window.ordinal, track);
			send_combo(Combo{ hero, track, window.ordinal, 0, 0 });
		}
		window.input = false;
		window.open = false;
		return true;
	}
	const auto result = m_combos.find({ m_turn, hero, track, window.ordinal });
	if (result != m_combos.end())
	{
		if (!window.replayed)
		{
			replay_combo(hero, track, window, result->second, "at its end");
		}
		window.input = false;
		window.open = false;
		return true;
	}
	if (owner_stopped(hero))
	{
		core::log::trace("battle: {}'s combo window {} of track {} ends without its owner's result: its skill stopped",
			name_of(hero), window.ordinal, track);
		window.input = false;
		window.open = false;
		return true;
	}
	count_hold(hero);
	core::log::trace("battle: {}'s combo window {} of track {} ends, held for its owner's result", name_of(hero),
		window.ordinal, track);
	window.held = true;
	window.held_since_us = m_callbacks.now_us();
	return false;
}

void Battle::combo_pressed(NetId hero, std::uint8_t track, bool success, bool perfect)
{
	if (!m_active || !controls(hero))
	{
		return;
	}
	Window& window = m_windows[{ hero, track }];
	// A press before the window opens fails, and the skill's combo with it: the windows after it do not open
	if (!window.input || window.pressed)
	{
		return;
	}
	window.pressed = true;
	const float offset
		= window.open ? static_cast<float>(m_callbacks.now_us() - window.started_us) / 1'000'000.0f : 0.0f;
	core::log::trace("battle: {} pressed in combo window {} of track {} {}: {}{}", name_of(hero), window.ordinal, track,
		window.open ? std::format("after {:.3f} s", offset) : std::string{ "before it opened" },
		success ? "success" : "failure", perfect ? ", perfect" : "");
	const std::uint8_t flags = Combo::pressed | (success ? Combo::success : std::uint8_t{ 0 })
							   | (perfect ? Combo::perfect : std::uint8_t{ 0 });
	send_combo(Combo{ hero, track, window.ordinal, flags, offset });
}

void Battle::replay_combo(NetId hero, std::uint8_t track, Window& window, const Combo& combo, std::string_view when)
{
	window.replayed = true;
	if ((combo.flags & Combo::pressed) != 0)
	{
		core::log::trace("battle: {}'s combo press in window {} of track {} replayed {}", name_of(hero), window.ordinal,
			track, when);
		m_game.press_combo(combo);
	}
	else if ((combo.flags & Combo::unopened) != 0)
	{
		core::log::trace("battle: {}'s combo window {} of track {} never opened on its owner's machine: the skill's "
						 "combo fails here {}",
			name_of(hero), window.ordinal, track, when);
		m_game.interrupt_combos(hero);
	}
}

void Battle::send_combo(Combo combo)
{
	++m_counts.combos;
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u32(m_battle);
	writer.u32(m_turn);
	serialize(writer, combo);
	send(Type::combo, payload);
}

bool Battle::hero_hit(NetId hero, std::uint8_t track)
{
	if (!m_active)
	{
		return true;
	}
	const std::uint16_t ordinal = ++m_hero_hits[{ hero, track }];
	if (hero_hit_ready(hero, track, ordinal))
	{
		before_hero_hit(hero, track, ordinal);
		return true;
	}
	count_hold(hero);
	core::log::trace(
		"battle: {}'s hit {} on track {} held for its owner's combo history", name_of(hero), ordinal, track);
	m_held_hero_hits.push_back({ hero, track, ordinal, m_callbacks.now_us() });
	return false;
}

bool Battle::hero_hit_ready(NetId hero, std::uint8_t track, std::uint16_t ordinal) const
{
	if (controls(hero))
	{
		return true;
	}
	if (!m_histories.contains({ m_turn, hero, track, ordinal }))
	{
		return false;
	}
	const auto window = m_windows.find({ hero, track });
	return window == m_windows.end() || !window->second.input || window->second.replayed
		   || m_combos.contains({ m_turn, hero, track, window->second.ordinal });
}

bool Battle::defer_keyframe(NetId hero, std::uint8_t track, std::uint8_t type)
{
	if (!m_active || !track_held(hero, track))
	{
		return false;
	}
	++m_counts.keyframes_deferred;
	core::log::trace("battle: {}'s keyframe {} on track {} waits behind the track's hold", name_of(hero), type, track);
	m_deferred[{ hero, track }].push_back(type);
	return true;
}

bool Battle::owner_stopped(NetId hero) const
{
	return m_stopped.contains(hero)
		   || std::ranges::any_of(m_verdicts,
			   [&](const auto& entry)
			   {
				   return std::get<0>(entry.first) == m_turn && std::get<1>(entry.first) == hero && !entry.second;
			   });
}

bool Battle::track_held(NetId hero, std::uint8_t track) const
{
	const auto window = m_windows.find({ hero, track });
	return (window != m_windows.end() && window->second.held)
		   || std::ranges::any_of(m_held_hero_hits,
			   [&](const HeldHeroHit& held)
			   {
				   return held.hero == hero && held.track == track;
			   });
}

void Battle::replay_deferred(NetId hero, std::uint8_t track)
{
	// Each one through the keyframe hook as the timeline fires it, where a hit not ready holds the track again; looked
	// up anew after each, as the game's call may end the battle
	for (auto found = m_deferred.find({ hero, track }); found != m_deferred.end() && !track_held(hero, track);
		found = m_deferred.find({ hero, track }))
	{
		const std::uint8_t type = found->second.front();
		found->second.pop_front();
		if (found->second.empty())
		{
			m_deferred.erase(found);
		}
		core::log::trace(
			"battle: {}'s keyframe {} on track {} fires after the track's hold", name_of(hero), type, track);
		m_game.replay_keyframe(hero, track, type);
	}
}

bool Battle::hero_exit_point(NetId hero, std::uint8_t track)
{
	if (!m_active)
	{
		return true;
	}
	const std::uint16_t ordinal = ++m_exit_points[{ hero, track }];
	if (exit_point_ready(hero, track, ordinal))
	{
		at_exit_point(hero, track, ordinal);
		return true;
	}
	count_hold(hero);
	core::log::trace(
		"battle: {}'s exit point {} on track {} held for its owner's verdict", name_of(hero), ordinal, track);
	m_held_hero_hits.push_back({ hero, track, ordinal, m_callbacks.now_us(), true });
	return false;
}

bool Battle::exit_point_ready(NetId hero, std::uint8_t track, std::uint16_t ordinal) const
{
	return controls(hero) || m_verdicts.contains({ m_turn, hero, track, ordinal });
}

void Battle::at_exit_point(NetId hero, std::uint8_t track, std::uint16_t ordinal)
{
	bool went_on = false;
	if (controls(hero))
	{
		went_on = m_game.combo_successful(hero, track);
		++m_counts.exit_points;
		core::log::trace("battle: {}'s verdict at its exit point {} on track {} sent: {}", name_of(hero), ordinal,
			track, went_on ? "goes on" : "stops");
		std::vector<std::byte> payload;
		net::Writer writer(payload);
		writer.u32(m_battle);
		writer.u32(m_turn);
		serialize(writer, hero);
		writer.u8(track);
		writer.u16(ordinal);
		writer.u8(went_on ? 1 : 0);
		send(Type::combo_exit, payload);
	}
	else
	{
		went_on = m_verdicts.at({ m_turn, hero, track, ordinal });
		core::log::trace("battle: the owner's verdict at {}'s exit point {} on track {} written here", name_of(hero),
			ordinal, track);
		m_game.write_combo_successful(hero, track, went_on);
	}
	if (!went_on)
	{
		core::log::trace("battle: {}'s skill stops at its exit point {} on track {}: its later keyframes in this turn "
						 "are skipped",
			name_of(hero), ordinal, track);
		m_stopped.insert(hero);
	}
}

bool Battle::stopped_keyframe(NetId hero, std::uint8_t track)
{
	if (!m_active || !m_stopped.contains(hero))
	{
		return false;
	}
	++m_counts.keyframes_after_stop;
	core::log::trace("battle: {}'s keyframe on track {} skipped after its skill stopped", name_of(hero), track);
	return true;
}

void Battle::before_hero_hit(NetId hero, std::uint8_t track, std::uint16_t ordinal)
{
	const bool ours = controls(hero);
	// A window still open at its own track's hit: the game would leave it open for good, its end never run
	if (const auto found = m_windows.find({ hero, track }); found != m_windows.end() && found->second.input)
	{
		Window& window = found->second;
		if (ours && !window.pressed)
		{
			core::log::trace("battle: {} missed its combo window {} of track {}", name_of(hero), window.ordinal, track);
			send_combo(Combo{ hero, track, window.ordinal, 0, 0 });
		}
		else if (const auto result = m_combos.find({ m_turn, hero, track, window.ordinal });
			!ours && !window.replayed && result != m_combos.end())
		{
			replay_combo(hero, track, window, result->second, "at its track's hit");
		}
		window.input = false;
		window.open = false;
		++m_counts.windows_ended_at_hit;
		core::log::trace("battle: {}'s combo window {} of track {} ends before the track's hit {}", name_of(hero),
			window.ordinal, track, ordinal);
		m_game.end_combo_window(hero, track);
	}
	if (ours)
	{
		ComboHistory history = m_game.combo_history(hero);
		++m_counts.combo_histories;
		core::log::trace(
			"battle: {}'s combo history at its hit {} on track {} sent: {} windows, {} successes, {} perfect",
			name_of(hero), ordinal, track, history.successes.size(), std::ranges::count(history.successes, true),
			std::ranges::count(history.perfects, true));
		std::vector<std::byte> payload;
		net::Writer writer(payload);
		writer.u32(m_battle);
		writer.u32(m_turn);
		serialize(writer, hero);
		writer.u8(track);
		writer.u16(ordinal);
		serialize(writer, history);
		send(Type::combo_history, payload);
		return;
	}
	const auto history = m_histories.find({ m_turn, hero, track, ordinal });
	if (history != m_histories.end())
	{
		core::log::trace(
			"battle: the owner's combo history at {}'s hit {} on track {} written here", name_of(hero), ordinal, track);
		m_game.write_combo_history(hero, history->second);
	}
}

std::optional<std::uint32_t> Battle::draw(std::uint64_t site, NetId context, NetId source)
{
	if (!m_active)
	{
		return std::nullopt;
	}
	std::uint32_t& count = m_draw_counts[DrawKey{ .site = site, .context = context, .source = source }];
	net::Hasher hasher(m_seed);
	hasher.value(m_turn);
	hasher.value(site);
	hasher.value(context.kind);
	hasher.value(context.value);
	hasher.value(source.kind);
	hasher.value(source.value);
	hasher.value(count);
	const auto seed = static_cast<std::uint32_t>(hasher.digest());
	// Every random call of the battle: the names are built only for the trace
	if (core::log::enabled(core::log::Level::trace))
	{
		core::log::trace("battle: draw {} at site {:016x} for {}{} in turn {}: seed {:08x}", count, site,
			name_of(context), source == NetId{} ? std::string() : ", in a hit of " + name_of(source), m_turn, seed);
	}
	++count;
	++m_counts.draws;
	return seed;
}

void Battle::outside_hold_point(NetId hero)
{
	if (!m_active)
	{
		return;
	}
	++m_counts.outside_hold_point;
	core::log::warn("battle: a hit on {} came outside a hold point; its local outcome stands", name_of(hero));
}

void Battle::retry_chosen(bool reload)
{
	// A client out of the battle still runs its own copy of it, or has it over: it needs the host's game too
	const auto clients = m_callbacks.clients_in_game();
	// One already on its way into the host's game (it asked during the battle, or joins) answers nothing
	const auto coming = m_callbacks.clients_coming();
	if (!is_host() || !m_active || (clients.empty() && coming.empty()))
	{
		return;
	}
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u32(m_battle);
	writer.u8(reload ? 1 : 0);
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::retry), payload);
	// Started in the tick between the cleanup and the game's own restart, one would take the retry's place; the retried
	// battle has every client in this game in it, and a reload takes their games
	for (const auto& [player, params] : m_story_battles)
	{
		core::log::info("battle: player {}'s story battle is dropped: the retried battle {} has it", player, m_battle);
	}
	m_story_battles.clear();
	if (reload)
	{
		core::log::info("battle: the host retries battle {} by loading the save its trigger zone made", m_battle);
		return;
	}
	std::set<net::PlayerId> everyone(clients.begin(), clients.end());
	everyone.insert(coming.begin(), coming.end());
	m_restart = Restart{ m_battle, std::move(everyone), { clients.begin(), clients.end() }, false, {}, {} };
	for (const Hero& hero : m_heroes)
	{
		m_restart->heroes.push_back(hero.name);
	}
	std::ranges::copy_if(m_restart->clients, std::inserter(m_restart->owners, m_restart->owners.end()),
		[&](net::PlayerId client)
		{
			return has_hero(client);
		});
	core::log::info(
		"battle: the host retries battle {}; its restart waits for {} player(s)", m_battle, m_restart->clients.size());
}

bool Battle::hold_restart()
{
	if (!m_restart)
	{
		return false;
	}
	if (!m_restart->held)
	{
		m_restart->held = true;
		core::log::info("battle: the retried battle {} waits for every player", m_restart->battle);
	}
	return true;
}

void Battle::decline_chosen()
{
	if (!is_host() || !m_active || m_members.empty())
	{
		return;
	}
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u32(m_battle);
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::decline), payload);
	core::log::info("battle: the host does not retry battle {}", m_battle);
}

void Battle::reserve_chosen(bool send)
{
	if (!is_host() || !m_active || m_members.empty())
	{
		return;
	}
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u32(m_battle);
	writer.u8(static_cast<std::uint8_t>(send));
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::reserve), payload);
	core::log::info("battle: the host {} the reserve team", send ? "sends" : "does not send");
}

void Battle::abandon_chosen()
{
	if (!is_host() || !m_active || m_members.empty())
	{
		return;
	}
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u32(m_battle);
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::abandon), payload);
	core::log::info("battle: the host abandons battle {}", m_battle);
}

void Battle::abandon_refused()
{
	m_abandon_refused_us = m_callbacks.now_us();
	core::log::info("battle: only the host can abandon a battle");
}

void Battle::send(Type type, const std::vector<std::byte>& payload)
{
	if (is_host())
	{
		m_replicator.emit(*this, static_cast<std::uint8_t>(type), payload);
	}
	else
	{
		m_replicator.request(*this, static_cast<std::uint8_t>(type), payload);
	}
}

void Battle::on_event(const wire::Event& event)
{
	net::Reader reader(event.payload);
	const auto type = static_cast<Type>(event.type);
	if (event.origin == local())
	{
		return;
	}
	core::log::trace("battle: event {} from player {}, {} bytes", type_name(type), event.origin, event.payload.size());
	switch (type)
	{
		case Type::start:
		{
			std::uint32_t battle = 0;
			std::uint64_t seed = 0;
			BattleParams params;
			std::uint8_t count = 0;
			std::set<net::PlayerId> members;
			bool ok = reader.u32(battle) && reader.u64(seed) && serialize(reader, params) && reader.u8(count);
			for (std::uint8_t i = 0; ok && i < count; ++i)
			{
				net::PlayerId member = 0;
				ok = reader.u8(member);
				members.insert(member);
			}
			if (ok && reader.at_end())
			{
				if (m_out_of_step)
				{
					core::log::info(
						"battle: the host started battle {}; this game waits for the host's game first", battle);
					return;
				}
				begin(battle, seed, params);
				m_members = std::move(members);
				m_pending_start = std::move(params);
				m_start_since_us = m_callbacks.now_us();
				core::log::info("battle: the host started battle {}: {} {}", battle, m_pending_start->encounter_row,
					m_pending_start->enemy.global_id);
				return;
			}
			break;
		}
		case Type::end:
		{
			std::uint32_t battle = 0;
			if (reader.u32(battle) && reader.at_end())
			{
				host_ended(battle);
				return;
			}
			break;
		}
		case Type::turn:
		{
			std::uint32_t battle = 0;
			std::uint32_t turn = 0;
			NetId character;
			if (reader.u32(battle) && reader.u32(turn) && serialize(reader, character) && reader.at_end())
			{
				if (battle == m_battle && m_active)
				{
					if (const auto pending = m_partial_states.find(net::host_player);
						pending != m_partial_states.end() && pending->second.turn == turn)
					{
						go_out_of_step("the turn arrived before the host's battle repair was complete");
						return;
					}
					m_next.emplace_back(turn, character);
					core::log::trace("battle: the host's turn {} is {}", turn, name_of(character));
				}
				return;
			}
			break;
		}
		case Type::enemy_action:
		{
			std::uint32_t battle = 0;
			EnemyChoice choice;
			if (reader.u32(battle) && reader.u32(choice.turn) && serialize(reader, choice.character)
				&& reader.u32(choice.ordinal) && reader.string(choice.skill, max_battle_name)
				&& reader.u64(choice.at_us) && reader.at_end())
			{
				if (battle != m_battle || !m_active)
				{
					return;
				}
				const auto mine = m_local_choices.find({ choice.turn, choice.character, choice.ordinal });
				if (mine != m_local_choices.end() && mine->second != choice.skill)
				{
					++m_counts.enemy_differences;
					core::log::warn("battle: an enemy's action differs: {} picked {} here, {} on the host",
						name_of(choice.character), mine->second, choice.skill);
				}
				core::log::trace("battle: the host's choice for {}: {} (call {}) at host time {}",
					name_of(choice.character), choice.skill, choice.ordinal, choice.at_us);
				m_enemy_choices.push_back(std::move(choice));
				return;
			}
			break;
		}
		case Type::repair:
		{
			if (!is_host() && m_active && !receive_turn_state(net::host_player, reader))
			{
				go_out_of_step("the host's battle repair was malformed");
			}
			return;
		}
		case Type::retry:
		{
			std::uint32_t battle = 0;
			std::uint8_t reload = 0;
			if (reader.u32(battle) && reader.u8(reload) && reader.at_end())
			{
				if (is_host())
				{
					return;
				}
				if (reload != 0)
				{
					// Its own retry would load its own save: the host's comes as a travel, which ends this battle
					if (battle == m_local_battle)
					{
						m_reloading = true;
						core::log::info(
							"battle: the host retries battle {} by loading its save; this game follows its travel",
							battle);
					}
					return;
				}
				const auto answer = [&](bool needs_game)
				{
					std::vector<std::byte> body;
					net::Writer out(body);
					out.u32(battle);
					out.u8(needs_game ? 1 : 0);
					m_replicator.request(*this, static_cast<std::uint8_t>(Type::retried), body);
				};
				if (battle == m_local_battle && m_end_flow == battle_defeat)
				{
					core::log::info("battle: the host retries battle {}; this game does too", battle);
					answer(false);
					m_retrying = true;
					m_game.retry();
					return;
				}
				if (m_ran_battle != battle)
				{
					core::log::info("battle: the host retries battle {}, which this game did not run", battle);
					answer(false);
					return;
				}
				// Before the out of step, which holds this game's requests
				answer(true);
				go_out_of_step(
					std::format("the host retried battle {}, which did not end in a defeat here", battle), false);
				return;
			}
			break;
		}
		case Type::decline:
		{
			std::uint32_t battle = 0;
			if (reader.u32(battle) && reader.at_end())
			{
				// Not on a game-over screen here: the host's end decides, as for any battle
				if (battle != m_local_battle || is_host() || m_end_flow != battle_defeat)
				{
					return;
				}
				m_declining = m_game.decline();
				core::log::info("battle: the host does not retry battle {}; {}", battle,
					m_declining ? "this game goes back to exploration too" : "its load of its last save comes");
				return;
			}
			break;
		}
		case Type::reserve:
		{
			std::uint32_t battle = 0;
			std::uint8_t send = 0;
			if (reader.u32(battle) && reader.u8(send) && reader.at_end())
			{
				if (battle == m_battle && m_active && !is_host())
				{
					m_game.send_reserve(send != 0);
				}
				return;
			}
			break;
		}
		case Type::abandon:
		{
			std::uint32_t battle = 0;
			if (reader.u32(battle) && reader.at_end())
			{
				if (battle == m_battle && m_active && !is_host())
				{
					if (m_pending_start)
					{
						m_retrying = false;
						if (m_story_battle == battle)
						{
							m_story_battle_ended = true;
						}
						finish();
					}
					else if (m_local_battle == battle)
					{
						m_game.abandon();
					}
				}
				return;
			}
			break;
		}
		case Type::action:
		case Type::defense:
		case Type::guard:
		case Type::combo:
		case Type::combo_history:
		case Type::combo_exit:
		case Type::stance:
		case Type::jump:
		case Type::free_aim:
		case Type::shot:
		case Type::started:
			if (received(event.origin, type, reader))
			{
				return;
			}
			break;
		default:
			break;
	}
	core::log::warn("battle: a malformed event of type {}", event.type);
}

void Battle::on_request(net::PlayerId from, const wire::Request& request)
{
	net::Reader reader(request.payload);
	const auto type = static_cast<Type>(request.type);
	core::log::trace("battle: request {} from player {}, {} bytes", type_name(type), from, request.payload.size());
	switch (type)
	{
		case Type::engage:
		{
			BattleParams params;
			// A world enemy's start names no party
			if (serialize(reader, params) && reader.at_end() && params.party.empty())
			{
				keep_start({ from, type, std::move(params) });
				return;
			}
			break;
		}
		case Type::duel:
		{
			BattleParams params;
			if (serialize(reader, params) && reader.at_end())
			{
				const bool own = !params.party.empty()
								 && std::ranges::all_of(params.party,
									 [&](const PartySlot& slot)
									 {
										 return m_callbacks.owner_of(slot.character) == from;
									 });
				if (!own)
				{
					core::log::warn("battle: player {} asked for a duel with party members not its own; dropped", from);
				}
				else
				{
					keep_start({ from, type, std::move(params) });
				}
				return;
			}
			break;
		}
		case Type::story_battle:
		{
			BattleParams params;
			if (serialize(reader, params) && reader.at_end())
			{
				if (!std::ranges::contains(m_callbacks.clients_in_game(), from))
				{
					core::log::info("battle: player {}'s story battle is dropped: it is not in this game", from);
				}
				// In this game's victory flow the battle is over on every machine: its story event began after it
				else if (m_active && m_end_flow != battle_victory && m_members.contains(from))
				{
					core::log::info(
						"battle: player {}'s story battle is dropped: battle {} has it, and its story event "
						"takes that battle's end",
						from, m_battle);
				}
				else
				{
					core::log::info("battle: player {}'s story event asks for battle {}; it starts once this game can",
						from, params.encounter_row);
					m_story_battles[from] = std::move(params);
				}
				return;
			}
			break;
		}
		case Type::story_over:
		{
			std::uint32_t battle = 0;
			if (reader.u32(battle) && reader.at_end())
			{
				const auto asked = m_asked_battles.find(from);
				if (asked == m_asked_battles.end() || asked->second != battle)
				{
					core::log::trace(
						"battle: player {}'s story event after battle {} is over; it did not ask for it", from, battle);
					return;
				}
				m_asked_battles.erase(asked);
				if (m_active && m_battle == battle)
				{
					// Its end here sets no hold for it
					m_asked_by.reset();
					core::log::info("battle: player {}'s story event after battle {} is over before the battle is "
									"here; the check after it does not wait for it",
						from, battle);
					return;
				}
				core::log::info("battle: player {}'s story event after battle {} is over", from, battle);
				if (m_callbacks.story_over)
				{
					m_callbacks.story_over(from);
				}
				return;
			}
			break;
		}
		case Type::ready:
		{
			if (receive_turn_state(from, reader))
			{
				return;
			}
			break;
		}
		case Type::enemy_picked:
		{
			std::uint32_t battle = 0;
			std::uint32_t turn = 0;
			NetId character;
			std::uint32_t ordinal = 0;
			if (reader.u32(battle) && reader.u32(turn) && serialize(reader, character) && reader.u32(ordinal)
				&& reader.at_end())
			{
				if (m_active && battle == m_battle && turn == m_turn && m_members.contains(from))
				{
					m_enemy_picks[{ turn, character, ordinal }].insert(from);
					send_enemy_choices();
				}
				return;
			}
			break;
		}
		case Type::retried:
		{
			std::uint32_t battle = 0;
			std::uint8_t needs_game = 0;
			if (reader.u32(battle) && reader.u8(needs_game) && reader.at_end())
			{
				if (!m_restart || m_restart->battle != battle || m_restart->unanswered.erase(from) == 0)
				{
					return;
				}
				if (needs_game == 0)
				{
					core::log::trace("battle: player {} follows the retry of battle {}", from, battle);
					return;
				}
				core::log::info("battle: player {} cannot follow the retry of battle {}; it gets the host's game first",
					from, battle);
				if (m_callbacks.give_game)
				{
					m_callbacks.give_game(from);
				}
				return;
			}
			break;
		}
		case Type::action:
		case Type::defense:
		case Type::guard:
		case Type::combo:
		case Type::combo_history:
		case Type::combo_exit:
		case Type::stance:
		case Type::jump:
		case Type::free_aim:
		case Type::shot:
		case Type::started:
			if (received(from, type, reader))
			{
				return;
			}
			break;
		default:
			break;
	}
	core::log::warn("battle: a malformed request of type {} from player {}", request.type, from);
}

bool Battle::forwarded(std::uint8_t type) const noexcept
{
	switch (static_cast<Type>(type))
	{
		case Type::action:
		case Type::defense:
		case Type::guard:
		case Type::combo:
		case Type::combo_history:
		case Type::combo_exit:
		case Type::stance:
		case Type::jump:
		case Type::free_aim:
		case Type::shot:
		case Type::started:
			return true;
		default:
			return false;
	}
}

void Battle::on_forwarded(net::PlayerId origin, const wire::Request& request)
{
	net::Reader reader(request.payload);
	const auto type = static_cast<Type>(request.type);
	core::log::trace("battle: forwarded {} from player {}, {} bytes", type_name(type), origin, request.payload.size());
	if (!received(origin, type, reader))
	{
		core::log::warn("battle: a malformed forwarded request of type {} from player {}", request.type, origin);
	}
}

bool Battle::received(net::PlayerId origin, Type type, net::Reader& reader)
{
	std::uint32_t battle = 0;
	std::uint32_t turn = 0;
	if (!reader.u32(battle) || !reader.u32(turn))
	{
		return false;
	}
	const bool current = m_active && battle == m_battle;
	switch (type)
	{
		case Type::action:
		{
			Action action;
			if (!serialize(reader, action) || !reader.at_end())
			{
				return false;
			}
			if (current)
			{
				accept_action(origin, turn, std::move(action));
			}
			return true;
		}
		case Type::defense:
		{
			NetId hero;
			std::uint8_t move = 0;
			if (!serialize(reader, hero) || !reader.u8(move) || !reader.at_end() || move == 0
				|| move >= static_cast<std::uint8_t>(Move::count))
			{
				return false;
			}
			if (current)
			{
				accept_defense(origin, hero, static_cast<Move>(move));
			}
			return true;
		}
		case Type::guard:
		{
			NetId attacker;
			std::uint16_t ordinal = 0;
			std::uint8_t count = 0;
			if (!serialize(reader, attacker) || !reader.u16(ordinal) || !reader.u8(count) || count > max_battle_list)
			{
				return false;
			}
			std::vector<Guard> guards(count);
			for (Guard& guard : guards)
			{
				if (!serialize(reader, guard))
				{
					return false;
				}
			}
			if (!reader.at_end())
			{
				return false;
			}
			if (current)
			{
				accept_guards(origin, turn, attacker, ordinal, std::move(guards));
			}
			return true;
		}
		case Type::combo:
		{
			Combo combo;
			if (!serialize(reader, combo) || !reader.at_end())
			{
				return false;
			}
			if (current)
			{
				accept_combo(origin, turn, combo);
			}
			return true;
		}
		case Type::combo_history:
		{
			NetId hero;
			std::uint8_t track = 0;
			std::uint16_t ordinal = 0;
			ComboHistory history;
			if (!serialize(reader, hero) || !reader.u8(track) || !reader.u16(ordinal) || !serialize(reader, history)
				|| !reader.at_end())
			{
				return false;
			}
			if (current)
			{
				accept_history(origin, turn, hero, track, ordinal, std::move(history));
			}
			return true;
		}
		case Type::combo_exit:
		{
			NetId hero;
			std::uint8_t track = 0;
			std::uint16_t ordinal = 0;
			std::uint8_t went_on = 0;
			if (!serialize(reader, hero) || !reader.u8(track) || !reader.u16(ordinal) || !reader.u8(went_on)
				|| !reader.at_end() || went_on > 1)
			{
				return false;
			}
			if (current)
			{
				accept_exit(origin, turn, hero, track, ordinal, went_on != 0);
			}
			return true;
		}
		case Type::stance:
		{
			NetId hero;
			std::uint8_t stance = 0;
			if (!serialize(reader, hero) || !reader.u8(stance) || !reader.at_end() || stance == 0
				|| stance >= static_cast<std::uint8_t>(Stance::count))
			{
				return false;
			}
			if (current)
			{
				accept_stance(origin, turn, hero, static_cast<Stance>(stance));
			}
			return true;
		}
		case Type::jump:
		{
			NetId hero;
			NetId attacker;
			std::uint8_t result = 0;
			if (!serialize(reader, hero) || !serialize(reader, attacker) || !reader.u8(result) || !reader.at_end()
				|| (result != static_cast<std::uint8_t>(Jump::pressed)
					&& result != static_cast<std::uint8_t>(Jump::missed)))
			{
				return false;
			}
			if (current)
			{
				accept_jump(origin, turn, hero, attacker, static_cast<Jump>(result));
			}
			return true;
		}
		case Type::free_aim:
		{
			NetId hero;
			std::uint8_t kind = 0;
			float gap = 0;
			if (!serialize(reader, hero) || !reader.u8(kind) || !reader.f32(gap) || !reader.at_end()
				|| (kind != static_cast<std::uint8_t>(FreeAim::start)
					&& kind != static_cast<std::uint8_t>(FreeAim::cancel)))
			{
				return false;
			}
			if (current)
			{
				accept_free_aim(origin, turn, hero, static_cast<FreeAim>(kind), gap);
			}
			return true;
		}
		case Type::shot:
		{
			Shot shot;
			if (!serialize(reader, shot) || !reader.at_end())
			{
				return false;
			}
			if (current)
			{
				accept_shot(origin, turn, std::move(shot));
			}
			return true;
		}
		case Type::started:
		{
			NetId character;
			std::uint16_t sequence = 0;
			std::uint32_t frame = 0;
			if (!serialize(reader, character) || !reader.u16(sequence) || !reader.u32(frame) || !reader.at_end())
			{
				return false;
			}
			if (current)
			{
				accept_started(origin, turn, character, sequence, frame);
			}
			return true;
		}
		default:
			return false;
	}
}

void Battle::accept_action(net::PlayerId origin, std::uint32_t turn, Action action)
{
	if (!m_replicator.authority().owns(origin, action.hero))
	{
		core::log::warn("battle: player {} sent an action for {}, which it does not own", origin, name_of(action.hero));
		return;
	}
	++m_actions_came[{ turn, action.hero }];
	core::log::trace(
		"battle: player {}'s action for {} in turn {}: {}", origin, name_of(action.hero), turn, action_text(action));
	m_actions.emplace_back(turn, std::move(action));
}

void Battle::accept_defense(net::PlayerId origin, NetId hero, Move move)
{
	if (!m_replicator.authority().owns(origin, hero))
	{
		return;
	}
	core::log::trace("battle: player {}'s {} defended: {}; replayed here", origin, name_of(hero), to_string(move));
	m_game.defend(hero, move);
}

void Battle::accept_guards(
	net::PlayerId origin, std::uint32_t turn, NetId attacker, std::uint16_t ordinal, std::vector<Guard> guards)
{
	std::erase_if(guards,
		[&](const Guard& guard)
		{
			return !m_replicator.authority().owns(origin, guard.hero);
		});
	core::log::trace("battle: player {}'s guards at {}'s hit {} of turn {}: {}", origin, name_of(attacker), ordinal,
		turn, guards_text(guards));
	m_guards[{ turn, attacker, ordinal }][origin] = std::move(guards);
}

void Battle::accept_combo(net::PlayerId origin, std::uint32_t turn, Combo combo)
{
	if (!m_replicator.authority().owns(origin, combo.hero))
	{
		return;
	}
	core::log::trace("battle: player {}'s combo result for {}, window {} of track {}: flags {} after {:.3f} s", origin,
		name_of(combo.hero), combo.window, combo.track, combo.flags, combo.offset_s);
	m_combos[{ turn, combo.hero, combo.track, combo.window }] = combo;
}

void Battle::accept_history(net::PlayerId origin, std::uint32_t turn, NetId hero, std::uint8_t track,
	std::uint16_t ordinal, ComboHistory history)
{
	if (!m_replicator.authority().owns(origin, hero))
	{
		return;
	}
	core::log::trace(
		"battle: player {}'s combo history of {}'s hit {} on track {}: {} windows, {} successes, {} perfect", origin,
		name_of(hero), ordinal, track, history.successes.size(), std::ranges::count(history.successes, true),
		std::ranges::count(history.perfects, true));
	m_histories[{ turn, hero, track, ordinal }] = std::move(history);
}

void Battle::accept_exit(
	net::PlayerId origin, std::uint32_t turn, NetId hero, std::uint8_t track, std::uint16_t ordinal, bool went_on)
{
	if (!m_replicator.authority().owns(origin, hero))
	{
		return;
	}
	core::log::trace("battle: player {}'s verdict at {}'s exit point {} on track {}: {}", origin, name_of(hero),
		ordinal, track, went_on ? "goes on" : "stops");
	m_verdicts[{ turn, hero, track, ordinal }] = went_on;
}

void Battle::accept_stance(net::PlayerId origin, std::uint32_t turn, NetId hero, Stance stance)
{
	if (!m_replicator.authority().owns(origin, hero))
	{
		return;
	}
	core::log::trace("battle: player {}'s {} takes the stance {}", origin, name_of(hero), to_string(stance));
	m_stances.emplace_back(turn, hero, stance, actions_came(turn, hero));
}

void Battle::accept_started(
	net::PlayerId origin, std::uint32_t turn, NetId character, std::uint16_t sequence, std::uint32_t frame_us)
{
	if (!std::ranges::contains(players(), origin))
	{
		return;
	}
	core::log::trace("battle: player {} started {}'s sequence {} of turn {} (its frame {} us)", origin,
		name_of(character), sequence, turn, frame_us);
	m_started[{ turn, character, sequence }][origin] = { m_callbacks.now_us(), frame_us };
}

std::uint32_t Battle::actions_came(std::uint32_t turn, NetId hero) const
{
	const auto came = m_actions_came.find({ turn, hero });
	return came != m_actions_came.end() ? came->second : 0;
}

void Battle::accept_jump(net::PlayerId origin, std::uint32_t turn, NetId hero, NetId attacker, Jump result)
{
	if (!m_replicator.authority().owns(origin, hero))
	{
		return;
	}
	if (turn != m_turn)
	{
		core::log::warn("battle: {}'s jump verdict for turn {} came at turn {}; dropped", name_of(hero), turn, m_turn);
		return;
	}
	core::log::trace("battle: player {}'s jump verdict for {} against {}: {}", origin, name_of(hero), name_of(attacker),
		result == Jump::pressed ? "countered" : "missed");
	// One verdict per window: one for a window already answered is for the next, which has not opened here yet
	const auto window = m_jump_windows.find(hero);
	if (window == m_jump_windows.end() || window->second.attacker != attacker || window->second.verdict)
	{
		m_early_jumps.push_back({ hero, attacker, result });
		return;
	}
	window->second.verdict = true;
	if (result == Jump::pressed)
	{
		++m_counts.jumps;
		core::log::trace("battle: {}'s jump counter on {} replayed here", name_of(hero), name_of(attacker));
		m_game.jump_counter(hero, attacker);
	}
}

void Battle::accept_free_aim(net::PlayerId origin, std::uint32_t turn, NetId hero, FreeAim kind, float gap_s)
{
	if (!m_replicator.authority().owns(origin, hero))
	{
		return;
	}
	core::log::trace("battle: player {}'s {} {} its free aim{}", origin, name_of(hero),
		kind == FreeAim::start ? "starts" : "cancels",
		kind == FreeAim::start ? std::string() : std::format(" {:.3f} s after its last shot", gap_s));
	if (kind == FreeAim::start)
	{
		++m_actions_came[{ turn, hero }];
		m_actions.emplace_back(turn, Action{ hero, action_free_aim, {}, {}, false });
	}
	else
	{
		AimStep cancel{ turn, actions_came(turn, hero), true, {} };
		cancel.shot.hero = hero;
		cancel.shot.gap_s = gap_s;
		m_aim_steps.push_back(std::move(cancel));
	}
}

void Battle::accept_shot(net::PlayerId origin, std::uint32_t turn, Shot shot)
{
	if (!m_replicator.authority().owns(origin, shot.hero))
	{
		return;
	}
	++m_counts.shots;
	core::log::trace("battle: player {}'s {}", origin, shot_text(shot));
	const std::uint32_t after = actions_came(turn, shot.hero);
	m_aim_steps.push_back(AimStep{ turn, after, false, std::move(shot) });
}

void Battle::give_up(net::PlayerId player, std::string_view why, core::log::Level level)
{
	if (!m_members.erase(player))
	{
		return;
	}
	m_ready_for.erase(player);
	m_partial_states.erase(player);
	for (const Hero& hero : m_heroes)
	{
		if (m_replicator.authority().owns(player, hero.id))
		{
			m_replicator.grant(hero.id, net::host_player);
		}
	}
	core::log::log(level, "battle: player {} is out of battle {}: {}", player, m_battle, why);

	// The hero whose choice this machine was waiting for is the host's now; its action had not come
	const bool action_came = std::ranges::any_of(m_actions,
		[&](const auto& entry)
		{
			return entry.first == m_turn && entry.second.hero == m_turn_character;
		});
	if (m_choice_ready && !action_came && controls(m_turn_character))
	{
		m_choice_ready = false;
		core::log::info("battle: {}'s choice is the host's now", name_of(m_turn_character));
		m_game.reopen_choice();
	}
}

void Battle::player_left(net::PlayerId player)
{
	if (m_restart)
	{
		m_restart->clients.erase(player);
		m_restart->unanswered.erase(player);
	}
	if (m_story_battles.erase(player) != 0)
	{
		core::log::info("battle: player {}'s story battle is dropped: it left", player);
	}
	m_asked_battles.erase(player);
	if (m_active)
	{
		give_up(player, "it left");
	}
}

void Battle::on_state(NetId, std::uint8_t stream, std::span<const std::byte> bytes, std::uint64_t)
{
	net::Reader reader(bytes);
	LookSample sample;
	if (stream != aim_stream || !m_active || !serialize(reader, sample) || !reader.at_end() || sample.battle != m_battle
		|| sample.turn < m_turn)
	{
		return;
	}
	if (!m_looks.empty()
		&& std::tie(sample.turn, sample.aim, sample.clock_s)
			   <= std::tie(m_looks.back().turn, m_looks.back().aim, m_looks.back().clock_s))
	{
		return;
	}
	m_looks.push_back(sample);
	if (m_looks.size() > max_looks)
	{
		m_looks.pop_front();
	}
}

void Battle::write_state(std::vector<wire::StateEntry>& out)
{
	if (!m_active || m_own_aim == NetId{} || !controls(m_own_aim))
	{
		return;
	}
	const auto look = m_game.look(m_own_aim);
	if (!look)
	{
		m_own_aim = {}; // its free aim is over
		return;
	}
	LookSample sample{ m_battle, m_turn, m_own_aims,
		static_cast<float>(m_callbacks.now_us() - m_own_aim_us) / 1'000'000.0f, *look };
	std::vector<std::byte> bytes;
	net::Writer writer(bytes);
	serialize(writer, sample);
	out.push_back({ m_own_aim, aim_stream, 0, std::move(bytes) });
}

void Battle::reset()
{
	finish();
	m_members.clear();
	m_local_battle = 0;
	m_end_flow = 0;
	m_host_ended_us.reset();
	m_out_of_step = false;
	m_retrying = false;
	m_declining = false;
	m_reloading = false;
	m_ran_battle = 0;
	m_kept_start.reset();
	m_story_battles.clear();
	m_asked_battles.clear();
	m_story_battle_asked = false;
	m_story_battle.reset();
	m_story_battle_ended = false;
	// The session ends while a retry's start is held: the game's own was skipped, so this game starts it alone
	if (const auto restart = std::exchange(m_restart, std::nullopt); restart && restart->held && !m_game.restart())
	{
		core::log::warn("battle: the retried battle {} cannot start here", restart->battle);
	}
}

void Battle::update()
{
	const std::uint64_t now = m_callbacks.now_us();
	if (m_last_update_us != 0)
	{
		m_frame_us = now - m_last_update_us;
	}
	m_last_update_us = now;
	update_host_end();
	update_restart();
	update_kept_start();
	update_story_battles();
	update_story_over();
	if (!m_active)
	{
		return;
	}
	if (is_host())
	{
		drop_members();
	}
	if (m_pending_start)
	{
		if (m_game.close_menus() && m_game.start(*m_pending_start, m_retrying))
		{
			m_pending_start.reset();
			m_local_battle = m_battle;
			m_ran_battle = m_battle;
			m_retrying = false;
		}
		else if (m_callbacks.now_us() - m_start_since_us >= start_give_up_us)
		{
			core::log::warn(
				"battle: battle {} could not start here in time; the host goes on without this player", m_battle);
			finish();
			return;
		}
		else
		{
			return;
		}
	}
	m_game.tick();
	// The enemies spawn after the battle starts
	if (m_enemy.empty())
	{
		m_enemy = m_game.enemy_name();
	}
	update_barrier();
	// The owner's turn waits while this game is paused, as its own player's would: the free aim's start does nothing
	// then
	if (!m_game.paused())
	{
		update_stances();
		update_actions();
		update_aim();
	}
	update_look();
	send_enemy_choices();
	update_enemy_choices();
	update_trail();
	update_hits();
	update_windows();
	update_hero_hits();
	update_slow();
	update_jumps();
}

std::vector<net::PlayerId> Battle::late_members(std::uint32_t turn) const
{
	// One with no hero plays each turn as it gets there, behind by its own load
	std::vector<net::PlayerId> late;
	std::ranges::copy_if(m_members, std::back_inserter(late),
		[&](net::PlayerId member)
		{
			const auto ready = m_ready_for.find(member);
			return has_hero(member) && (ready == m_ready_for.end() || ready->second < turn);
		});
	return late;
}

void Battle::update_barrier()
{
	if (!m_ready)
	{
		return;
	}
	if (!is_host())
	{
		forget_started_turns();
		if (!m_next.empty() && m_next.front().first == m_turn + 1)
		{
			m_ready = false;
			core::log::trace("battle: the host started turn {}; it starts here", m_next.front().first);
			m_game.next_turn();
		}
		return;
	}
	const std::uint32_t next = m_turn + 1;
	std::vector<net::PlayerId> late = late_members(next);
	if (!late.empty() && m_callbacks.now_us() - m_ready_since_us >= ready_give_up_us)
	{
		for (const net::PlayerId member : late)
		{
			give_up(member, "it did not finish its turn in time");
		}
		late.clear();
	}
	if (late.empty())
	{
		m_ready = false;
		if (m_owners_changed)
		{
			assign_owners(false);
		}
		core::log::trace("battle: every player is ready for turn {}; it starts", next);
		m_game.next_turn();
	}
}

void Battle::update_actions()
{
	if (!m_choice_ready)
	{
		return;
	}
	const auto found = std::ranges::find_if(m_actions,
		[&](const auto& entry)
		{
			return entry.first == m_turn && entry.second.hero == m_turn_character;
		});
	if (found == m_actions.end())
	{
		return;
	}
	const Action action = std::move(found->second);
	m_actions.erase(found);
	m_choice_ready = false;
	++m_actions_run;
	if (action.type == action_free_aim)
	{
		m_aiming = action.hero;
		m_last_replay_us = m_callbacks.now_us();
		m_aim_clock_s = 0;
		++m_aims_replayed;
		m_aim_replaying = true;
	}
	core::log::trace("battle: {}'s action from its owner runs here: {}", name_of(action.hero), action_text(action));
	m_game.run_action(action);
}

void Battle::update_aim()
{
	if (m_aim_steps.empty())
	{
		return;
	}
	// A step waits for its own free aim to run here: one cancelled is still ending when the next one's steps come
	const AimStep& step = m_aim_steps.front();
	if (step.turn != m_turn || step.shot.hero != m_aiming || step.after != m_actions_run)
	{
		return;
	}
	const std::uint64_t now = m_callbacks.now_us();
	if (now - m_last_replay_us < static_cast<std::uint64_t>(step.shot.gap_s * 1'000'000.0f)
		|| (!step.cancel && !m_game.can_shoot(step.shot.hero)))
	{
		return;
	}
	const AimStep taken = step;
	m_aim_steps.pop_front();
	m_last_replay_us = now;
	m_aim_clock_s += taken.shot.gap_s;
	if (taken.cancel)
	{
		core::log::trace("battle: {}'s free aim cancel replayed here", name_of(taken.shot.hero));
		m_game.cancel_free_aim(taken.shot.hero);
		return;
	}
	core::log::trace("battle: replayed here: {}", shot_text(taken.shot));
	m_game.shoot(taken.shot);
}

void Battle::update_look()
{
	if (!m_aim_replaying)
	{
		return;
	}
	// The owner's clock from the last step replayed here, held at the next step's until that one is
	float clock = m_aim_clock_s + static_cast<float>(m_callbacks.now_us() - m_last_replay_us) / 1'000'000.0f;
	if (!m_aim_steps.empty() && m_aim_steps.front().turn == m_turn && m_aim_steps.front().shot.hero == m_aiming)
	{
		clock = std::min(clock, m_aim_clock_s + m_aim_steps.front().shot.gap_s);
	}
	const auto aim = std::make_pair(m_turn, m_aims_replayed);
	const auto of_aim = [&](std::size_t index)
	{
		return index < m_looks.size() && std::make_pair(m_looks[index].turn, m_looks[index].aim) == aim;
	};
	while (!m_looks.empty() && std::make_pair(m_looks.front().turn, m_looks.front().aim) < aim)
	{
		m_looks.pop_front();
	}
	if (!of_aim(0))
	{
		return;
	}
	// The last sample at or before the clock stays, to interpolate from
	while (of_aim(1) && m_looks[1].clock_s <= clock)
	{
		m_looks.pop_front();
	}
	const LookSample& from = m_looks.front();
	Look look = from.look;
	if (of_aim(1) && clock > from.clock_s)
	{
		const LookSample& to = m_looks[1];
		const float s = (clock - from.clock_s) / (to.clock_s - from.clock_s);
		look.x += (to.look.x - from.look.x) * s;
		look.y += (to.look.y - from.look.y) * s;
	}
	m_game.set_look(m_aiming, look);
}

void Battle::update_stances()
{
	if (!m_choice_reached)
	{
		return;
	}
	// The stances come before the action they led to, as the owner's wheel made them
	for (auto it = m_stances.begin(); it != m_stances.end();)
	{
		const auto& [turn, hero, stance, after] = *it;
		if (turn != m_turn || hero != m_turn_character)
		{
			++it;
			continue;
		}
		// One that came after an action waits for it here, a free aim's whole replay included
		if (after > m_actions_run || m_aim_replaying)
		{
			break;
		}
		const NetId of = hero;
		const Stance taken = stance;
		it = m_stances.erase(it);
		core::log::trace("battle: {}'s stance {} replayed here", name_of(of), to_string(taken));
		m_game.stance(of, taken);
	}
}

void Battle::send_enemy_choices()
{
	if (!is_host() || !m_active)
	{
		return;
	}
	const std::uint64_t now = m_callbacks.now_us();
	for (EnemyChoice& choice : m_enemy_choices)
	{
		if (choice.sent || choice.turn != m_turn)
		{
			continue;
		}
		const auto picks = m_enemy_picks.find({ choice.turn, choice.character, choice.ordinal });
		std::vector<net::PlayerId> missing;
		std::ranges::copy_if(m_members, std::back_inserter(missing),
			[&](net::PlayerId member)
			{
				return has_hero(member) && (picks == m_enemy_picks.end() || !picks->second.contains(member));
			});
		const std::uint64_t waited = now - choice.picked_us;
		if (!missing.empty() && waited < enemy_wait_give_up_us)
		{
			continue;
		}
		// The farthest client, already at its pick, gets the choice before this time
		choice.at_us = m_callbacks.host_time_us() + m_callbacks.largest_one_way_us() + enemy_lead_margin_us;
		choice.sent = true;
		++m_counts.enemy_actions;
		if (!missing.empty())
		{
			++m_counts.enemy_waits_given_up;
			std::string players;
			for (const net::PlayerId member : missing)
			{
				players += std::format("{}{}", players.empty() ? "" : ", ", member);
			}
			core::log::info("battle: {}'s {} (call {}) goes on without player(s) {}: their own AI had not picked it "
							"after {} ms",
				name_of(choice.character), choice.skill, choice.ordinal, players, waited / 1000);
		}
		core::log::trace("battle: {}'s {} (call {}) runs everywhere at host time {} ({} ms after its pick here)",
			name_of(choice.character), choice.skill, choice.ordinal, choice.at_us, waited / 1000);
		std::vector<std::byte> payload;
		net::Writer writer(payload);
		NetId id = choice.character;
		writer.u32(m_battle);
		writer.u32(choice.turn);
		serialize(writer, id);
		writer.u32(choice.ordinal);
		writer.string(choice.skill, max_battle_name);
		writer.u64(choice.at_us);
		m_replicator.emit(*this, static_cast<std::uint8_t>(Type::enemy_action), payload);
	}
}

void Battle::update_enemy_choices()
{
	const std::uint64_t now = m_callbacks.host_time_us();
	// By index, its arguments copied: the skill runs the game's code, which may add a choice
	for (std::size_t i = 0; i < m_enemy_choices.size(); ++i)
	{
		EnemyChoice& choice = m_enemy_choices[i];
		if (choice.ran || !choice.sent || choice.turn != m_turn || now < choice.at_us)
		{
			continue;
		}
		if (!is_host() && !m_ai_acting.contains(choice.character))
		{
			continue;
		}
		choice.ran = true;
		const NetId character = choice.character;
		const std::string skill = choice.skill;
		core::log::trace("battle: {} runs the host's {} (call {})", name_of(character), skill, choice.ordinal);
		m_game.run_enemy_skill(character, skill);
	}
}

void Battle::update_hits()
{
	const std::uint64_t now = m_callbacks.now_us();
	const auto everyone = players();
	std::vector<NetId> released;
	for (std::size_t i = 0; i < m_held_hits.size();)
	{
		HeldHit& held = m_held_hits[i];
		const HitKey key{ m_turn, held.attacker, held.ordinal };
		std::erase_if(held.needed,
			[&](net::PlayerId owner)
			{
				return !std::ranges::contains(everyone, owner);
			});
		if (hit_complete(held))
		{
			const HeldHit done = std::move(held);
			m_held_hits.erase(m_held_hits.begin() + static_cast<std::ptrdiff_t>(i));
			release(done);
			released.push_back(done.attacker);
			continue;
		}
		if (now - held.since_us >= hold_give_up_us)
		{
			std::set<net::PlayerId> silent;
			std::ranges::copy_if(held.needed, std::inserter(silent, silent.end()),
				[&](net::PlayerId owner)
				{
					return !has_guards(owner, key);
				});
			for (const NetId hero : pending_jumps(held.attacker))
			{
				silent.insert(m_replicator.authority().owner(hero));
			}
			const std::string what = std::format("{}'s hit {}", name_of(held.attacker), held.ordinal);
			if (!is_host())
			{
				go_out_of_step(std::format("it waited 20 s for the defense at {}", what));
				return;
			}
			for (const net::PlayerId owner : silent)
			{
				give_up(owner, std::format("it sent no defense for {} in 20 s", what));
			}
		}
		++i;
	}
	for (const NetId attacker : released)
	{
		replay_entries(attacker);
	}
}

void Battle::update_windows()
{
	const std::uint64_t now = m_callbacks.now_us();
	std::vector<net::PlayerId> silent;
	std::vector<WindowKey> released;
	for (auto& [key, window] : m_windows)
	{
		const auto& [hero, track] = key;
		if (!window.input && !window.held)
		{
			continue;
		}
		// The owner that left or was given up hands its hero to the host: nothing more comes for it
		const bool ours = controls(hero);
		const auto result = m_combos.find({ m_turn, hero, track, window.ordinal });
		// At once, not at the owner's offset: this machine's sequence may reach the window's hit sooner. A success
		// waits for the window to open; a failure goes in before the next window's input begins, as on its owner's
		// machine
		if (!ours && result != m_combos.end() && !window.replayed
			&& (window.open || window.held || (result->second.flags & Combo::success) == 0))
		{
			replay_combo(hero, track, window, result->second, "as its window's input has begun here");
		}
		if (!window.held)
		{
			continue;
		}
		if (ours || result != m_combos.end() || owner_stopped(hero))
		{
			window.held = false;
			window.input = false;
			window.open = false;
			core::log::trace(
				"battle: {}'s held combo window {} of track {} goes on", name_of(hero), window.ordinal, track);
			m_game.release_combo_window(hero, track);
			released.push_back(key);
		}
		else if (now - window.held_since_us >= hold_give_up_us)
		{
			if (!is_host())
			{
				go_out_of_step(std::format("it waited 20 s for {}'s combo result", name_of(hero)));
				return;
			}
			silent.push_back(m_replicator.authority().owner(hero));
		}
	}
	for (const auto& [hero, track] : released)
	{
		replay_deferred(hero, track);
		replay_entries(hero);
	}
	for (const net::PlayerId owner : silent)
	{
		give_up(owner, "it sent no combo result in 20 s");
	}
}

void Battle::update_hero_hits()
{
	const std::uint64_t now = m_callbacks.now_us();
	std::map<net::PlayerId, std::string_view> silent;
	std::vector<WindowKey> released;
	for (std::size_t i = 0; i < m_held_hero_hits.size();)
	{
		// The owner that left or was given up hands its hero to the host, which goes on as its owner
		const HeldHeroHit held = m_held_hero_hits[i];
		const std::string_view what = held.exit_point ? "exit point" : "hit";
		if (held.exit_point ? exit_point_ready(held.hero, held.track, held.ordinal)
							: hero_hit_ready(held.hero, held.track, held.ordinal))
		{
			m_held_hero_hits.erase(m_held_hero_hits.begin() + static_cast<std::ptrdiff_t>(i));
			core::log::trace(
				"battle: {}'s held {} {} on track {} goes on", name_of(held.hero), what, held.ordinal, held.track);
			if (held.exit_point)
			{
				at_exit_point(held.hero, held.track, held.ordinal);
				m_game.release_exit_point(held.hero, held.track);
			}
			else
			{
				before_hero_hit(held.hero, held.track, held.ordinal);
				m_game.release_hero_hit(held.hero, held.track);
			}
			released.emplace_back(held.hero, held.track);
			continue;
		}
		if (!m_stopped.contains(held.hero) && now - held.since_us >= hold_give_up_us)
		{
			if (!is_host())
			{
				go_out_of_step(std::format("it waited 20 s for {}'s {} at its {} {} on track {}", name_of(held.hero),
					held.exit_point ? "verdict" : "combo history", what, held.ordinal, held.track));
				return;
			}
			silent.emplace(m_replicator.authority().owner(held.hero),
				held.exit_point ? "it sent no exit point verdict in 20 s" : "it sent no combo history in 20 s");
		}
		++i;
	}
	// The owner's histories and verdicts come in its order: what a stopped hero still waits for here is a keyframe
	// another track reached while its exit point was held, which the owner's stop skipped
	std::erase_if(m_held_hero_hits,
		[&](const HeldHeroHit& held)
		{
			if (!m_stopped.contains(held.hero))
			{
				return false;
			}
			core::log::trace("battle: {}'s held {} {} on track {} dropped: its skill stopped", name_of(held.hero),
				held.exit_point ? "exit point" : "hit", held.ordinal, held.track);
			m_game.drop_held_keyframe(held.hero, held.track);
			released.emplace_back(held.hero, held.track);
			return true;
		});
	for (const auto& [hero, track] : released)
	{
		replay_deferred(hero, track);
		replay_entries(hero);
	}
	for (const auto& [owner, why] : silent)
	{
		give_up(owner, why);
	}
}

void Battle::update_jumps()
{
	for (const auto& [hero, attacker] : std::exchange(m_jump_replays, {}))
	{
		++m_counts.jumps;
		core::log::trace(
			"battle: {}'s jump counter on {}, which came first, replayed here", name_of(hero), name_of(attacker));
		m_game.jump_counter(hero, attacker);
	}
}

BattleView Battle::view() const
{
	BattleView view;
	view.active = m_active;
	view.battle = m_battle;
	view.enemy = m_enemy;
	view.seed = m_seed;
	view.turn = m_turn;
	view.character = m_turn_character.kind == Kind::none ? std::string{} : name_of(m_turn_character);
	if (std::ranges::contains(m_heroes, m_turn_character, &Hero::id))
	{
		view.owner = m_replicator.authority().owner(m_turn_character);
		view.own_turn = controls(m_turn_character);
	}
	for (const Hero& hero : m_heroes)
	{
		view.owners.push_back({ hero.name, m_replicator.authority().owner(hero.id) });
	}
	for (const auto& [player, turn] : m_ready_for)
	{
		if (turn > m_turn)
		{
			view.ready.push_back(player);
		}
	}
	view.abandon_refused_us = m_abandon_refused_us;
	view.state_difference = m_state_difference;
	view.repair = m_repair;
	if (m_kept_start)
	{
		view.kept_start = m_kept_start->from;
	}
	for (const auto& [player, params] : m_story_battles)
	{
		view.story_battles.push_back(player);
	}
	view.story_battle_asked = m_story_battle_asked;
	view.counts = m_counts;
	if (m_trail)
	{
		view.trail = std::format("{}'s sequence {}, behind player(s) {}", name_of(m_trail->character),
			m_trail->sequence, players_text(m_trail->deciders));
	}
	for (const auto& [character, factor] : m_slowed)
	{
		view.slow += std::format("{}{} {}", view.slow.empty() ? "" : ", ", name_of(character),
			factor > 0 ? std::format("at {:.0f}%", factor * 100) : std::string("standing still"));
	}

	// What this machine waits for, and for whom
	std::optional<net::PlayerId> waiting;
	std::uint64_t since = 0;
	if (!m_held_hits.empty())
	{
		const HeldHit& held = m_held_hits.front();
		const HitKey key{ m_turn, held.attacker, held.ordinal };
		view.hold = std::format("{}'s hit {}{}", name_of(held.attacker), held.ordinal, hold_name(held.point));
		for (const net::PlayerId owner : held.needed)
		{
			if (!has_guards(owner, key))
			{
				waiting = owner;
				break;
			}
		}
		if (const auto jumps = pending_jumps(held.attacker); !waiting && !jumps.empty())
		{
			waiting = m_replicator.authority().owner(jumps.front());
		}
		since = held.since_us;
	}
	else if (!m_held_hero_hits.empty())
	{
		const HeldHeroHit& held = m_held_hero_hits.front();
		view.hold = std::format("{}'s {} {} on track {}", name_of(held.hero), held.exit_point ? "exit point" : "hit",
			held.ordinal, held.track);
		waiting = m_replicator.authority().owner(held.hero);
		since = held.since_us;
	}
	else if (const auto held = std::ranges::find_if(m_windows,
				 [](const auto& entry)
				 {
					 return entry.second.held;
				 });
		held != m_windows.end())
	{
		view.hold = std::format("{}'s combo window {}", name_of(held->first.first), held->second.ordinal);
		waiting = m_replicator.authority().owner(held->first.first);
		since = held->second.held_since_us;
	}
	else if (m_ready)
	{
		view.hold = std::format("the barrier before turn {}", m_turn + 1);
		since = m_ready_since_us;
		if (!is_host())
		{
			waiting = net::host_player;
		}
		else if (const auto late = late_members(m_turn + 1); !late.empty())
		{
			waiting = late.front();
		}
	}
	if (waiting && m_callbacks.now_us() - since >= waiting_shown_us)
	{
		view.waiting_for = *waiting;
		view.waiting_since_us = since;
	}
	return view;
}

} // namespace e33::game
