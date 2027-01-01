#include "avatars.hpp"

#include <e33/core/log.hpp>
#include <e33/net/serialize.hpp>

#include <algorithm>
#include <cmath>
#include <utility>

namespace e33::game
{

RiderLook next_look(
	const RiderLook& look, std::optional<motion::RiderMode> was, motion::RiderMode mode, std::uint8_t movement_mode)
{
	// EMovementMode: MOVE_Falling, MOVE_Flying
	constexpr std::uint8_t falling = 3;
	constexpr std::uint8_t flying = 5;
	RiderLook next = look;
	if (was != mode)
	{
		next.landing = mode == motion::RiderMode::boat && was == motion::RiderMode::fly;
		if (mode != motion::RiderMode::boat)
		{
			next.wet = false;
		}
	}
	// After a flight the owner's Esquie falls until it touches the water, and splashes only then
	next.splash = mode == motion::RiderMode::boat && movement_mode != falling && movement_mode != flying;
	if (next.splash && next.landing)
	{
		next.wet = true;
		next.landing = false;
	}
	return next;
}

float name_tag_opacity(double distance_m)
{
	constexpr double full_m = 30;
	constexpr double gone_m = 60;
	return static_cast<float>(std::clamp((gone_m - distance_m) / (gone_m - full_m), 0.0, 1.0));
}

NameTagState name_tag_calls(
	const NameTagState& applied, bool body_shown, bool menu_open, double distance_m, const std::string* name)
{
	const float opacity = name_tag_opacity(distance_m);
	const bool visible = body_shown && !menu_open && name != nullptr && opacity > 0;
	NameTagState calls;
	if (visible && applied.text != *name)
	{
		calls.text = *name;
	}
	if (visible && applied.opacity != opacity)
	{
		calls.opacity = opacity;
	}
	if (applied.visible != visible)
	{
		calls.visible = visible;
	}
	return calls;
}

namespace
{

constexpr std::uint64_t return_timeout_us = 15'000'000;

bool valid_destination(const motion::MotionSample& sample)
{
	const auto& at = sample.location;
	const auto& rotation = sample.rotation;
	return std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z) && std::isfinite(rotation.pitch)
		   && std::isfinite(rotation.yaw) && std::isfinite(rotation.roll);
}

std::vector<std::byte> assignment(net::PlayerId player, const std::string& character)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	writer.u8(player);
	writer.string(character, max_character_name);
	return out;
}

void write_owned(net::Writer& writer, net::PlayerId player, std::span<const std::string> own)
{
	writer.u8(player);
	writer.u8(static_cast<std::uint8_t>(own.size()));
	for (const std::string& character : own)
	{
		writer.string(character, max_character_name);
	}
}

bool read_owned(net::Reader& reader, net::PlayerId& player, std::vector<std::string>& own)
{
	std::uint8_t count = 0;
	if (!reader.u8(player) || !reader.u8(count))
	{
		return false;
	}
	own.resize(count);
	for (std::string& character : own)
	{
		if (!reader.string(character, max_character_name))
		{
			return false;
		}
	}
	return true;
}

std::string_view to_string(motion::Presence presence) noexcept
{
	switch (presence)
	{
		case motion::Presence::absent:
			return "absent";
		case motion::Presence::walking:
			return "walking";
		case motion::Presence::riding:
			return "riding";
	}
	return "unknown";
}

std::string_view to_string(Scene scene) noexcept
{
	switch (scene)
	{
		case Scene::dialogue:
			return "dialogue";
		case Scene::cinematic:
			return "cinematic";
	}
	return "scene";
}

std::string joined(std::span<const std::string> own)
{
	std::string out;
	for (const std::string& character : own)
	{
		out += (out.empty() ? "" : ", ") + character;
	}
	return out.empty() ? "nothing" : out;
}

} // namespace

bool shot_due(std::optional<std::uint8_t>& last, std::uint8_t shots)
{
	const auto ahead = static_cast<std::uint8_t>(shots - last.value_or(shots));
	if (last && (ahead == 0 || ahead >= 0x80))
	{
		return false;
	}
	last = shots;
	return ahead != 0;
}

Avatars::Avatars(Replicator& replicator, AvatarGame& game, Callbacks callbacks)
	: m_replicator(replicator), m_game(game), m_callbacks(std::move(callbacks))
{}

bool Avatars::is_host() const noexcept
{
	return m_replicator.role() == Replicator::Role::host;
}

void Avatars::set_in_game(bool in_game)
{
	if (in_game == m_in_game)
	{
		return;
	}
	m_in_game = in_game;
	m_applied.reset();
	if (!in_game)
	{
		m_battle_entry.reset();
		// A client's load: its pawn's begin play activates the assignment through the pre hook
		end_scenes(false);
		m_game.show({});
	}
}

void Avatars::hosting()
{
	if (!is_host())
	{
		return;
	}
	m_players.insert(net::host_player);
	if (const auto character = m_game.current_character())
	{
		m_roster.set(net::host_player, *character);
		m_applied = *character;
		core::log::info("avatars: the host walks as {}", *character);
	}
	distribute();
}

std::vector<std::string> Avatars::party()
{
	const auto characters = m_game.characters();
	return characters ? characters->party : std::vector<std::string>{};
}

void Avatars::player_joined(net::PlayerId player, bool rejoined)
{
	if (!is_host() || m_players.contains(player))
	{
		return;
	}
	m_players.insert(player);
	Owned current = m_roster.owned_entries();
	if (const auto away = m_away.find(player); rejoined && away != m_away.end())
	{
		for (const std::string& character : away->second)
		{
			for (auto& [other, own] : current)
			{
				std::erase_if(own,
					[&](const std::string& name)
					{
						return same_character(name, character);
					});
			}
			current[player].push_back(character);
		}
	}
	// A new player under a kept place's old id has nothing to get back
	m_away.erase(player);
	distribute(current);
}

void Avatars::player_away(net::PlayerId player)
{
	if (is_host())
	{
		const auto own = m_roster.owned(player);
		m_away[player].assign(own.begin(), own.end());
	}
}

void Avatars::distribute()
{
	distribute(m_roster.owned_entries());
}

void Avatars::distribute(const Owned& current)
{
	if (!is_host())
	{
		return;
	}
	const auto characters = m_game.characters();
	if (!characters)
	{
		m_distribution_pending = true;
		return;
	}
	m_distribution_pending = false;
	std::erase_if(m_given,
		[&](const auto& entry)
		{
			return !m_players.contains(entry.second) || !contains_character(characters->party, entry.first);
		});
	const std::vector<net::PlayerId> players(m_players.begin(), m_players.end());
	const Owned shared = game::distribute(characters->party, players, current, m_given, m_roster.entries());
	bool changed = false;
	for (const auto& [player, own] : shared)
	{
		if (std::ranges::equal(m_roster.owned(player), own))
		{
			continue;
		}
		changed = true;
		m_roster.set_owned(player, own);
		std::vector<std::byte> payload;
		net::Writer writer(payload);
		write_owned(writer, player, own);
		m_replicator.emit(*this, static_cast<std::uint8_t>(Type::owned), payload);
		core::log::info("avatars: player {} has {}", player, joined(own));
	}
	// A choice the sharing could not keep (nobody may be left with none) no longer holds
	std::erase_if(m_given,
		[&](const auto& entry)
		{
			return m_roster.owner(entry.first) != entry.second;
		});
	for (const net::PlayerId player : players)
	{
		place(player, *characters);
	}
	// Again last: placed first, the host's game finds nothing free before another player gives up the one it walked as
	if (m_players.contains(net::host_player))
	{
		place(net::host_player, *characters);
	}
	if (changed && m_callbacks.owners_changed)
	{
		m_callbacks.owners_changed();
	}
}

void Avatars::place(net::PlayerId player, const Characters& characters)
{
	const auto own = m_roster.owned(player);
	const auto walks = m_roster.of(player);
	// The host's own game may have it walk as one outside the party
	if (player == net::host_player && walks && !contains_character(characters.party, *walks))
	{
		return;
	}
	if (!own.empty())
	{
		if (!walks || !contains_character(own, *walks))
		{
			assign(player, own.front());
		}
		return;
	}
	if (walks && contains_character(characters.collection, *walks) && !m_roster.owner(*walks))
	{
		return;
	}
	m_roster.set(player, {});
	if (const auto free = m_roster.first_free(characters))
	{
		assign(player, *free);
		return;
	}
	// The host's own game always walks as someone (host_activated): it never watches
	if (player == net::host_player)
	{
		m_roster.set(player, walks.value_or(std::string()));
		return;
	}
	if (walks)
	{
		assign(player, {});
		unfollow(player);
	}
	if (!m_watching.contains(player))
	{
		core::log::info("avatars: no free character for player {}: it watches", player);
		watch(player, net::host_player);
	}
}

void Avatars::assign(net::PlayerId player, const std::string& character)
{
	m_roster.set(player, character);
	m_watching.erase(player);
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::assign), assignment(player, character));
	core::log::info("avatars: player {} walks as {}", player, character.empty() ? "nobody" : character);
	// A stand-in stays: the scene's or the camp's end walks as this one
	if (player == net::host_player && !character.empty() && !stand_in())
	{
		m_applied = character;
		m_game.walk_as(character);
	}
}

void Avatars::watch(net::PlayerId player, net::PlayerId followed)
{
	m_watching[player] = followed;
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u8(player);
	writer.u8(followed);
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::watch), payload);
	core::log::info("avatars: player {} watches player {}", player, followed);
}

void Avatars::unfollow(net::PlayerId player)
{
	for (const auto& [watcher, followed] : m_watching)
	{
		if (followed == player && watcher != player)
		{
			watch(watcher, net::host_player);
		}
	}
}

std::optional<std::uint64_t> Avatars::map_of(net::PlayerId player) const
{
	if (player == m_replicator.local())
	{
		return m_presence.state != motion::Presence::absent ? std::optional(m_presence.map) : std::nullopt;
	}
	const auto remote = m_remotes.find(player);
	if (remote == m_remotes.end() || !remote->second.has_presence
		|| remote->second.presence.state == motion::Presence::absent)
	{
		return std::nullopt;
	}
	return remote->second.presence.map;
}

std::optional<net::PlayerId> Avatars::next_followed(net::PlayerId watcher, net::PlayerId current) const
{
	const auto here = map_of(watcher);
	const std::vector<net::PlayerId> order(m_players.begin(), m_players.end());
	if (!here || order.empty())
	{
		return std::nullopt;
	}
	const auto at = std::ranges::find(order, current);
	const std::size_t start = at == order.end() ? order.size() - 1 : static_cast<std::size_t>(at - order.begin());
	for (std::size_t step = 1; step <= order.size(); ++step)
	{
		const net::PlayerId player = order[(start + step) % order.size()];
		if (player != watcher && m_roster.of(player) && map_of(player) == here)
		{
			return player;
		}
	}
	return std::nullopt;
}

void Avatars::reassign(net::PlayerId player, const std::string& character)
{
	const auto characters = m_game.characters();
	if (!is_host() || !characters || !m_players.contains(player))
	{
		return;
	}
	const auto member = std::ranges::find_if(characters->party,
		[&](const std::string& name)
		{
			return same_character(name, character);
		});
	if (member != characters->party.end())
	{
		std::erase_if(m_given,
			[&](const auto& entry)
			{
				return same_character(entry.first, *member);
			});
		m_given.emplace_back(*member, player);
		core::log::info("avatars: the host gives {} to player {}", *member, player);
		distribute();
		return;
	}
	const auto free = std::ranges::find_if(characters->collection,
		[&](const std::string& name)
		{
			return same_character(name, character);
		});
	if (m_roster.owned(player).empty() && free != characters->collection.end() && !m_roster.holder(*free)
		&& !m_roster.owner(*free))
	{
		assign(player, *free);
	}
}

void Avatars::switch_player(net::PlayerId player)
{
	if (const auto watching = m_watching.find(player); watching != m_watching.end())
	{
		if (const auto next = next_followed(player, watching->second); next && *next != watching->second)
		{
			++m_switches;
			watch(player, *next);
		}
		return;
	}
	const auto characters = m_game.characters();
	const auto current = m_roster.of(player);
	if (!characters || !current)
	{
		return;
	}
	const auto own = m_roster.owned(player);
	const auto next = own.empty() ? m_roster.next_free(*characters, *current) : next_own(own, *current);
	if (next && !same_character(*next, *current))
	{
		++m_switches;
		assign(player, *next);
	}
}

void Avatars::switch_pressed()
{
	if (is_host())
	{
		switch_player(net::host_player);
	}
	else if (m_replicator.can_request())
	{
		m_replicator.request(*this, static_cast<std::uint8_t>(Type::switch_next), {});
	}
}

void Avatars::host_activated(const std::string& character)
{
	// A scene's swap, the camp's pick and what the game activates while either stands belong to the stand-in
	if (!is_host() || stand_in() || same_character(m_roster.of(net::host_player).value_or(std::string()), character))
	{
		return;
	}
	// The host's own game chose: a party member another player has comes to the host
	Owned current = m_roster.owned_entries();
	if (const auto holder = m_roster.owner(character); holder && *holder != net::host_player)
	{
		std::erase_if(current[*holder],
			[&](const std::string& name)
			{
				return same_character(name, character);
			});
		current[net::host_player].push_back(character);
		std::erase_if(m_given,
			[&](const auto& entry)
			{
				return same_character(entry.first, character);
			});
	}
	if (const auto walker = m_roster.holder(character); walker && *walker != net::host_player)
	{
		m_roster.set(*walker, {});
	}
	assign(net::host_player, character);
	distribute(current);
}

void Avatars::characters_changed()
{
	distribute();
}

void Avatars::map_changed()
{
	if (is_host())
	{
		m_replicator.emit(*this, static_cast<std::uint8_t>(Type::follow), {});
	}
}

void Avatars::remember_battle_entry(bool retried)
{
	if (retried && m_battle_entry && m_battle_entry->return_until_us == 0)
	{
		return;
	}
	m_battle_entry.reset();
	if (!m_in_game || is_host() || m_out_of_play || watches(m_replicator.local()))
	{
		return;
	}
	const auto presence = m_game.presence();
	if (presence.state != motion::Presence::absent && presence.map != 0)
	{
		if (const auto at = m_game.motion(); at && valid_destination(*at))
		{
			m_battle_entry = BattleEntry{ presence.map, *at };
		}
	}
}

void Avatars::abandoned()
{
	if (m_battle_entry)
	{
		m_battle_entry->return_until_us = m_callbacks.host_time_us() + return_timeout_us;
	}
}

void Avatars::restore_after_abandon()
{
	if (!m_battle_entry || m_battle_entry->return_until_us == 0)
	{
		return;
	}
	const auto here = m_game.presence();
	if (m_callbacks.host_time_us() >= m_battle_entry->return_until_us || !m_in_game || m_out_of_play
		|| watches(m_replicator.local()) || (here.state != motion::Presence::absent && here.map != m_battle_entry->map))
	{
		m_battle_entry.reset();
		return;
	}
	// Cleanup can precede possession of the exploration pawn.
	if (here.state != motion::Presence::absent && m_game.teleport(m_battle_entry->at))
	{
		core::log::info("avatars: restored the guest's position after abandoning the battle");
		m_battle_entry.reset();
	}
}

const motion::MotionSample* Avatars::destination(net::PlayerId player) const
{
	if (!m_in_game || !m_replicator.live() || m_out_of_play || m_stand_in || watches(m_replicator.local())
		|| (m_battle_entry && m_battle_entry->return_until_us != 0) || m_presence.state == motion::Presence::absent
		|| m_presence.map == 0 || player == m_replicator.local() || !m_roster.entries().contains(player)
		|| watches(player))
	{
		return nullptr;
	}
	const auto remote = m_remotes.find(player);
	if (remote == m_remotes.end() || !remote->second.has_presence
		|| remote->second.presence.state == motion::Presence::absent || remote->second.presence.map != m_presence.map)
	{
		return nullptr;
	}
	// A stationary player sends no new samples. Use the last real position, without extrapolation.
	const auto* at = remote->second.buffer.newest();
	if (at == nullptr || !valid_destination(*at) || !motion::on_ground(at->movement_mode))
	{
		return nullptr;
	}
	return at;
}

std::vector<net::PlayerId> Avatars::teleport_targets() const
{
	std::vector<net::PlayerId> targets;
	for (const auto& [player, remote] : m_remotes)
	{
		if (destination(player))
		{
			targets.push_back(player);
		}
	}
	return targets;
}

bool Avatars::teleport_to(net::PlayerId player)
{
	const auto* at = destination(player);
	if (at == nullptr || m_game.presence() != m_presence || !m_game.teleport(*at))
	{
		return false;
	}
	core::log::info("avatars: teleported to player {}", player);
	return true;
}

void Avatars::scene_swapped(Scene scene, const std::string& character)
{
	if (!m_in_game || character.empty())
	{
		return;
	}
	m_scenes.insert(scene);
	m_stand_in = character;
	core::log::info("avatars: this player stands in as {} for a {}", character, to_string(scene));
}

void Avatars::scene_ended(Scene scene)
{
	if (m_scenes.erase(scene) != 0 && m_scenes.empty())
	{
		end_scenes(true);
	}
}

void Avatars::camp(const std::string& character)
{
	if (character.empty() || (m_camp && same_character(*m_camp, character)))
	{
		return;
	}
	m_camp = character;
	// The game activates its pick right after it
	m_applied = character;
	core::log::info("avatars: this player stands in as {} in the camp", character);
}

std::optional<std::string> Avatars::camp_left()
{
	if (!m_camp)
	{
		return std::nullopt;
	}
	core::log::info("avatars: this player no longer stands in as {}: out of the camp", *m_camp);
	m_camp.reset();
	// A scene's stand-in ends at the arrival, which walks back then
	const auto character = own();
	if (m_stand_in || !character)
	{
		return std::nullopt;
	}
	m_applied = *character;
	return character;
}

void Avatars::arrived(std::optional<std::string> camp_character)
{
	m_battle_entry.reset();
	const auto stood_in = stand_in();
	end_scenes(false);
	if (camp_character && !camp_character->empty() && !(m_camp && same_character(*m_camp, *camp_character)))
	{
		m_camp = std::move(camp_character);
		core::log::info("avatars: this player stands in as {} in the camp", *m_camp);
	}
	else if (!camp_character && m_camp)
	{
		core::log::info("avatars: this player no longer stands in as {}: out of the camp", *m_camp);
		m_camp.reset();
	}
	if (stood_in)
	{
		walk_back(*stood_in);
	}
}

void Avatars::end_scenes(bool walk)
{
	m_scenes.clear();
	const auto stood_in = std::exchange(m_stand_in, std::nullopt);
	if (!stood_in)
	{
		return;
	}
	core::log::info("avatars: this player no longer stands in as {}", *stood_in);
	if (walk)
	{
		walk_back(*stood_in);
	}
}

void Avatars::walk_back(const std::string& stood_in)
{
	const auto character = base();
	if (!m_in_game || !character)
	{
		return;
	}
	m_applied = *character;
	if (!same_character(stood_in, *character))
	{
		m_game.walk_as(*character);
	}
}

std::optional<std::string> Avatars::base() const
{
	const auto character = own();
	return character && m_camp ? m_camp : character;
}

std::optional<std::string> Avatars::stand_in() const
{
	return m_stand_in ? m_stand_in : (own() ? m_camp : std::nullopt);
}

std::optional<std::string> Avatars::walker() const
{
	return m_stand_in ? m_stand_in : base();
}

bool Avatars::standing_in() const noexcept
{
	return m_stand_in.has_value();
}

std::optional<std::string> Avatars::own() const
{
	return m_roster.of(m_replicator.local());
}

std::optional<net::PlayerId> Avatars::owner_of(std::string_view character) const
{
	return m_roster.owner(character);
}

bool Avatars::watches(net::PlayerId player) const
{
	return m_watching.contains(player);
}

std::optional<net::PlayerId> Avatars::followed(net::PlayerId watcher) const
{
	const auto found = m_watching.find(watcher);
	if (found == m_watching.end())
	{
		return std::nullopt;
	}
	return found->second;
}

void Avatars::sync_watching()
{
	const bool watching = m_in_game && m_watching.contains(m_replicator.local());
	if (watching != m_out_of_play)
	{
		m_out_of_play = watching;
		m_game.set_watching(watching);
	}
}

void Avatars::apply_own()
{
	sync_watching();
	const auto character = base();
	if (!m_in_game || m_stand_in || !character || (m_applied && same_character(*m_applied, *character)))
	{
		return;
	}
	m_applied = *character;
	m_game.walk_as(*character);
}

void Avatars::update()
{
	if (m_replicator.role() == Replicator::Role::none)
	{
		sync_watching();
		if (m_in_game)
		{
			m_game.show({});
		}
		return;
	}
	if (is_host() && m_distribution_pending)
	{
		distribute();
	}
	m_presence = m_game.presence();
	if (!is_host())
	{
		apply_own();
	}
	std::vector<ShownPlayer> shown;
	const bool showing = m_in_game && m_presence.state != motion::Presence::absent;
	const std::uint64_t now = showing ? m_callbacks.host_time_us() : 0;
	for (auto& [player, remote] : m_remotes)
	{
		const auto character = m_roster.of(player);
		const bool here = showing && character && remote.has_presence && remote.presence.map == m_presence.map
						  && remote.presence.state != motion::Presence::absent;
		const auto at = here ? remote.buffer.at(now) : std::nullopt;
		if (!at)
		{
			remote.shots.reset();
			continue;
		}
		remote.extrapolating = at->extrapolating;
		const bool walking = remote.presence.state == motion::Presence::walking;
		const bool shoot = at->aim && shot_due(remote.shots, at->aim->shots);
		shown.push_back({ player, remote.stand_in.empty() ? *character : remote.stand_in, walking, at->motion, at->pose,
			at->extrapolating, remote.buffer.delay_us(), walking ? at->aim : std::nullopt, walking && shoot });
	}
	if (m_out_of_play)
	{
		// The followed player's avatar, else the first shown here in player order, the host's first: the followed one
		// is not on this map or not in play there
		auto followed = std::ranges::find(shown, m_watching.at(m_replicator.local()), &ShownPlayer::player);
		if (followed == shown.end())
		{
			followed = shown.begin();
		}
		if (followed != shown.end())
		{
			m_game.watch_at(followed->motion);
		}
	}
	m_game.show(shown);
}

void Avatars::on_event(const wire::Event& event)
{
	net::Reader reader(event.payload);
	switch (static_cast<Type>(event.type))
	{
		case Type::assign:
		{
			std::uint8_t player = 0;
			std::string character;
			if (reader.u8(player) && reader.string(character, max_character_name) && reader.at_end())
			{
				m_roster.set(player, character);
				m_watching.erase(player);
				if (player == m_replicator.local())
				{
					apply_own();
				}
				return;
			}
			break;
		}
		case Type::owned:
		{
			net::PlayerId player = 0;
			std::vector<std::string> own;
			if (read_owned(reader, player, own) && reader.at_end())
			{
				m_roster.set_owned(player, std::move(own));
				return;
			}
			break;
		}
		case Type::follow:
			if (event.payload.empty())
			{
				core::log::info("avatars: the host changed map; following");
				if (m_callbacks.follow)
				{
					m_callbacks.follow();
				}
				return;
			}
			break;
		case Type::watch:
		{
			net::PlayerId player = 0;
			net::PlayerId followed = 0;
			if (reader.u8(player) && reader.u8(followed) && reader.at_end())
			{
				m_watching[player] = followed;
				if (player == m_replicator.local())
				{
					core::log::info("avatars: no character is free here: watching player {}", followed);
					apply_own();
				}
				return;
			}
			break;
		}
		case Type::switch_next:
			break;
	}
	core::log::warn("avatars: a malformed event of type {} was dropped", event.type);
}

void Avatars::on_request(net::PlayerId from, const wire::Request& request)
{
	if (static_cast<Type>(request.type) == Type::switch_next && request.payload.empty())
	{
		switch_player(from);
		return;
	}
	core::log::warn("avatars: a malformed request of type {} from player {} was dropped", request.type, from);
}

void Avatars::on_state(NetId id, std::uint8_t stream, std::span<const std::byte> bytes, std::uint64_t host_time_us)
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
	Remote& remote = m_remotes[player];
	const std::uint64_t arrival = m_callbacks.host_time_us();
	if (stream == presence_stream)
	{
		if (const auto presence = motion::decode_presence(bytes))
		{
			if (!remote.has_presence || *presence != remote.presence)
			{
				core::log::debug("avatars: player {} is {} in map {:016x}; {} motion sample(s) kept here so far",
					player, to_string(presence->state), presence->map, remote.buffer.motion_samples());
			}
			if (presence->map != remote.presence.map || presence->state == motion::Presence::absent)
			{
				remote.buffer.clear();
			}
			remote.presence = *presence;
			remote.has_presence = true;
		}
	}
	else if (stream == motion_stream)
	{
		if (const auto sample = motion::decode_motion(bytes))
		{
			remote.buffer.add_motion(*sample, host_time_us, arrival);
		}
	}
	else if (stream == pose_stream)
	{
		if (const auto sample = motion::decode_pose(bytes))
		{
			remote.buffer.add_pose(*sample, host_time_us, arrival);
		}
	}
	else if (stream == aim_stream)
	{
		if (const auto sample = motion::decode_aim(bytes))
		{
			remote.buffer.add_aim(*sample, host_time_us);
		}
	}
	else if (stream == stand_in_stream)
	{
		net::Reader reader(bytes);
		std::string character;
		if (reader.string(character, max_character_name) && reader.at_end() && character != remote.stand_in)
		{
			core::log::debug("avatars: player {} {}", player,
				character.empty() ? "walks as its own character again" : "stands in as " + character);
			remote.stand_in = std::move(character);
		}
	}
}

void Avatars::write_state(std::vector<wire::StateEntry>& out)
{
	const NetId self = player_id(m_replicator.local());
	out.push_back({ self, presence_stream, 0, motion::encode(m_presence) });
	// Absent too: a cinematic swaps its character while its pawn is hidden
	std::vector<std::byte> stand_in;
	net::Writer(stand_in).string(this->stand_in().value_or(std::string()), max_character_name);
	out.push_back({ self, stand_in_stream, 0, std::move(stand_in) });
	if (m_presence.state == motion::Presence::absent)
	{
		m_absent = true;
		return;
	}
	// The absence cleared the others' samples, and an unchanged sample is not sent again: the return is a jump
	if (std::exchange(m_absent, false))
	{
		++m_returns;
	}
	auto sample = m_game.motion();
	if (sample)
	{
		sample->teleports = static_cast<std::uint8_t>(sample->teleports + m_returns);
		out.push_back({ self, motion_stream, 0, motion::encode(*sample) });
	}
	if (sample.has_value() == m_motion_missing)
	{
		m_motion_missing = !sample;
		core::log::debug(
			"avatars: this player's pawn {}", sample ? "gives its motion again" : "gives no motion to send");
	}
	if (const auto sample = m_game.pose())
	{
		out.push_back({ self, pose_stream, 0, motion::encode(*sample) });
	}
	if (const auto sample = m_game.aim())
	{
		out.push_back({ self, aim_stream, 0, motion::encode(*sample) });
	}
}

void Avatars::reset()
{
	m_battle_entry.reset();
	m_roster.clear();
	m_remotes.clear();
	m_players.clear();
	m_given.clear();
	m_away.clear();
	m_watching.clear();
	m_distribution_pending = false;
	m_applied.reset();
	m_scenes.clear();
	m_stand_in.reset();
	m_camp.reset();
}

void Avatars::player_left(net::PlayerId player)
{
	m_remotes.erase(player);
	if (m_roster.of(player) || m_watching.contains(player))
	{
		assign(player, {});
	}
	if (!is_host())
	{
		m_roster.set_owned(player, {});
		return;
	}
	unfollow(player);
	m_players.erase(player);
	if (!m_roster.owned(player).empty())
	{
		m_roster.set_owned(player, {});
		std::vector<std::byte> payload;
		net::Writer writer(payload);
		write_owned(writer, player, {});
		m_replicator.emit(*this, static_cast<std::uint8_t>(Type::owned), payload);
	}
	distribute();
}

void Avatars::write_cut(std::vector<std::byte>& out) const
{
	net::Writer writer(out);
	writer.u8(static_cast<std::uint8_t>(m_roster.entries().size()));
	for (const auto& [player, character] : m_roster.entries())
	{
		writer.u8(player);
		writer.string(character, max_character_name);
	}
	writer.u8(static_cast<std::uint8_t>(m_roster.owned_entries().size()));
	for (const auto& [player, own] : m_roster.owned_entries())
	{
		write_owned(writer, player, own);
	}
	writer.u8(static_cast<std::uint8_t>(m_watching.size()));
	for (const auto& [player, followed] : m_watching)
	{
		writer.u8(player);
		writer.u8(followed);
	}
}

void Avatars::read_cut(std::span<const std::byte> bytes)
{
	net::Reader reader(bytes);
	std::uint8_t count = 0;
	Roster roster;
	bool good = reader.u8(count);
	for (std::uint8_t i = 0; good && i < count; ++i)
	{
		std::uint8_t player = 0;
		std::string character;
		good = reader.u8(player) && reader.string(character, max_character_name);
		roster.set(player, std::move(character));
	}
	good = good && reader.u8(count);
	for (std::uint8_t i = 0; good && i < count; ++i)
	{
		net::PlayerId player = 0;
		std::vector<std::string> own;
		good = read_owned(reader, player, own);
		roster.set_owned(player, std::move(own));
	}
	std::map<net::PlayerId, net::PlayerId> watching;
	good = good && reader.u8(count);
	for (std::uint8_t i = 0; good && i < count; ++i)
	{
		net::PlayerId player = 0;
		net::PlayerId followed = 0;
		good = reader.u8(player) && reader.u8(followed);
		watching[player] = followed;
	}
	if (!good || !reader.at_end())
	{
		core::log::warn("avatars: the snapshot's roster is malformed");
		return;
	}
	m_roster = std::move(roster);
	m_watching = std::move(watching);
}

Avatars::View Avatars::view()
{
	View view;
	view.roster = m_roster.entries();
	view.owned = m_roster.owned_entries();
	view.watching = m_watching;
	view.presence = m_presence;
	view.stand_in = stand_in().value_or(std::string());
	view.switches = m_switches;
	const std::uint64_t now = m_callbacks.host_time_us ? m_callbacks.host_time_us() : 0;
	for (const auto& [player, remote] : m_remotes)
	{
		RemoteView row{ player, m_roster.of(player).value_or(std::string()), remote.presence, remote.has_presence,
			remote.buffer.motion_samples(), remote.buffer.delay_us(), std::nullopt, remote.extrapolating,
			remote.stand_in };
		if (const auto newest = remote.buffer.newest_stamp_us(); newest && now >= *newest)
		{
			row.newest_age_us = now - *newest;
		}
		view.remotes.push_back(std::move(row));
	}
	return view;
}

} // namespace e33::game
