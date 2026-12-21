#include "world_state.hpp"

#include <e33/core/log.hpp>
#include <e33/net/serialize.hpp>

#include <algorithm>
#include <format>
#include <iterator>

namespace e33::game
{

namespace
{

enum class Type : std::uint8_t
{
	write = 1,
	spawn_point,
	map_section,
	rest,
	heal,
	claim,
	answer,
	release,
	zone_playing,
	zone_done,
};

// In WorldChange's order
constexpr std::array change_types{ Type::write, Type::spawn_point, Type::map_section, Type::rest, Type::heal };
static_assert(change_types.size() == std::variant_size_v<WorldChange>);

Type type_of(const WorldChange& change)
{
	return change_types[change.index()];
}

std::size_t heal_index(HealKind kind)
{
	return kind == HealKind::full ? 0 : 1;
}

// The payload of a change. Empty when a name is over the limit.
std::vector<std::byte> encode(const WorldChange& change)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	bool fits = true;
	if (const auto* write = std::get_if<EntryWrite>(&change))
	{
		writer.u8(static_cast<std::uint8_t>(write->container));
		fits = writer.string(write->key, max_world_name);
		writer.u8(write->value);
	}
	else if (const auto* spawn = std::get_if<SpawnPointAdd>(&change))
	{
		fits = writer.string(spawn->level, max_world_name);
		fits = writer.string(spawn->tag, max_world_name) && fits;
	}
	else if (const auto* section = std::get_if<MapSectionAdd>(&change))
	{
		writer.u8(section->section);
	}
	else if (const auto* heal = std::get_if<HealCall>(&change))
	{
		writer.u8(static_cast<std::uint8_t>(heal->kind));
	}
	if (!fits)
	{
		out.clear();
	}
	return out;
}

std::optional<WorldChange> decode_change(Type type, std::span<const std::byte> payload)
{
	net::Reader reader(payload);
	std::optional<WorldChange> out;
	switch (type)
	{
		case Type::write:
		{
			EntryWrite write;
			std::uint8_t container = 0;
			if (reader.u8(container) && container <= static_cast<std::uint8_t>(Container::moving_platforms)
				&& reader.string(write.key, max_world_name) && reader.u8(write.value))
			{
				write.container = static_cast<Container>(container);
				// The first three hold bools
				if (write.container == Container::moving_platforms || write.value <= 1)
				{
					out = std::move(write);
				}
			}
			break;
		}
		case Type::spawn_point:
		{
			SpawnPointAdd spawn;
			if (reader.string(spawn.level, max_world_name) && reader.string(spawn.tag, max_world_name))
			{
				out = std::move(spawn);
			}
			break;
		}
		case Type::map_section:
		{
			MapSectionAdd section;
			if (reader.u8(section.section))
			{
				out = section;
			}
			break;
		}
		case Type::rest:
			out = RestCall{};
			break;
		case Type::heal:
		{
			std::uint8_t kind = 0;
			if (reader.u8(kind)
				&& (kind == static_cast<std::uint8_t>(HealKind::full)
					|| kind == static_cast<std::uint8_t>(HealKind::party)))
			{
				out = HealCall{ static_cast<HealKind>(kind) };
			}
			break;
		}
		default:
			break;
	}
	if (!out || !reader.at_end())
	{
		return std::nullopt;
	}
	return out;
}

// A chest's or a zone's key, and an answer's verdict
std::vector<std::byte> encode_key(const std::string& key, std::optional<bool> granted = std::nullopt)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	if (!writer.string(key, max_world_name))
	{
		return {};
	}
	if (granted)
	{
		writer.u8(*granted ? 1 : 0);
	}
	return out;
}

std::optional<std::string> decode_key(std::span<const std::byte> payload)
{
	net::Reader reader(payload);
	std::string key;
	if (!reader.string(key, max_world_name) || !reader.at_end())
	{
		return std::nullopt;
	}
	return key;
}

bool is_zone(Type type)
{
	return type == Type::zone_playing || type == Type::zone_done;
}

std::optional<std::pair<std::string, bool>> decode_answer(std::span<const std::byte> payload)
{
	net::Reader reader(payload);
	std::string chest;
	std::uint8_t granted = 0;
	if (!reader.string(chest, max_world_name) || !reader.u8(granted) || granted > 1 || !reader.at_end())
	{
		return std::nullopt;
	}
	return std::pair{ std::move(chest), granted == 1 };
}

WorldChange change_of(WorldCall call)
{
	switch (call)
	{
		case WorldCall::rest:
			return RestCall{};
		case WorldCall::heal_full:
			return HealCall{ HealKind::full };
		case WorldCall::heal_party:
			return HealCall{ HealKind::party };
	}
	return RestCall{};
}

WorldState::State state_of(WorldGame::Written written)
{
	switch (written)
	{
		case WorldGame::Written::shown:
			return WorldState::State::applied;
		case WorldGame::Written::stored:
			return WorldState::State::stored;
		case WorldGame::Written::failed:
			break;
	}
	return WorldState::State::failed;
}

WorldState::State state_of(WorldGame::Added added)
{
	switch (added)
	{
		case WorldGame::Added::added:
			return WorldState::State::applied;
		case WorldGame::Added::present:
			return WorldState::State::equal;
		case WorldGame::Added::failed:
			break;
	}
	return WorldState::State::failed;
}

} // namespace

WorldState::WorldState(Replicator& replicator, WorldGame& game, std::function<bool()> in_copy)
	: m_replicator(replicator), m_game(game), m_in_copy(std::move(in_copy))
{}

bool WorldState::writer_started(std::optional<std::pair<Container, std::string>> entry)
{
	const bool unload = m_unloads != 0 && m_replicator.role() != Replicator::Role::none;
	Writer writer{ std::move(entry), std::nullopt, unload || m_applying_state || m_in_copy() };
	if (writer.entry && !writer.own)
	{
		writer.before = m_game.entry(writer.entry->first, writer.entry->second);
	}
	if (unload)
	{
		++m_counts.unloads;
		if (writer.entry)
		{
			core::log::trace(
				"world: {} {}'s unload here: not written", to_string(writer.entry->first), writer.entry->second);
		}
	}
	m_writers.push_back(std::move(writer));
	return !unload;
}

void WorldState::writer_ended()
{
	if (m_writers.empty())
	{
		return;
	}
	Writer writer = std::move(m_writers.back());
	m_writers.pop_back();
	if (!writer.entry || writer.own)
	{
		return;
	}
	auto& [container, key] = *writer.entry;
	const std::optional<std::uint8_t> after = m_game.entry(container, key);
	// A writer never removes an entry; an entry added with its default value is a change
	if (!after || after == writer.before)
	{
		return;
	}
	send(EntryWrite{ container, std::move(key), *after });
}

void WorldState::unload_started()
{
	++m_unloads;
}

void WorldState::unload_ended()
{
	if (m_unloads != 0)
	{
		--m_unloads;
	}
}

void WorldState::move_started(std::string key, std::uint8_t destination, bool instant)
{
	if (instant || m_applying_state || m_in_copy())
	{
		return;
	}
	const auto same = std::ranges::find(m_moves, key, &std::pair<std::string, std::uint8_t>::first);
	if (same != m_moves.end())
	{
		same->second = destination;
		return;
	}
	m_moves.emplace_back(std::move(key), destination);
}

void WorldState::spawn_point_added(std::string level, std::string tag)
{
	if (!m_applying_state && !m_in_copy())
	{
		send(SpawnPointAdd{ std::move(level), std::move(tag) });
	}
}

void WorldState::map_section_added(std::uint8_t section)
{
	if (!m_applying_state && !m_in_copy())
	{
		send(MapSectionAdd{ section });
	}
}

void WorldState::call_started(WorldCall call)
{
	if (m_calls++ != 0)
	{
		return;
	}
	m_outermost_call.reset();
	if (!m_applying_state && !m_applying_call && !m_in_copy())
	{
		m_outermost_call = call;
	}
}

void WorldState::call_ended()
{
	if (m_calls == 0 || --m_calls != 0)
	{
		return;
	}
	if (const std::optional<WorldCall> call = std::exchange(m_outermost_call, std::nullopt))
	{
		const WorldChange change = change_of(*call);
		if (!send(change))
		{
			return;
		}
		if (const HealShow show = show_of(change, m_replicator.local()); show != HealShow::none)
		{
			m_game.healed_here(show);
		}
	}
}

WorldState::Press WorldState::pressed(const std::string& chest)
{
	if (m_opening == chest)
	{
		return Press::go;
	}
	if (m_replicator.role() == Replicator::Role::host)
	{
		return m_claims.contains(chest) ? Press::held : Press::go;
	}
	if (!m_replicator.can_request())
	{
		return Press::go;
	}
	if (m_pending.contains(chest))
	{
		return Press::claimed;
	}
	const std::vector<std::byte> payload = encode_key(chest);
	if (payload.empty() || !m_replicator.request(*this, static_cast<std::uint8_t>(Type::claim), payload))
	{
		return Press::go;
	}
	core::log::trace("world: claimed the chest '{}'", chest);
	m_pending.insert(chest);
	return Press::claimed;
}

void WorldState::zone_started(const std::string& zone)
{
	if (!m_own_zones.contains(zone) && send_zone(static_cast<std::uint8_t>(Type::zone_playing), zone))
	{
		m_own_zones.insert(zone);
	}
}

void WorldState::zone_ended(const std::string& zone)
{
	if (!m_own_zones.contains(zone))
	{
		return;
	}
	// Out of a session no one holds it
	if (send_zone(static_cast<std::uint8_t>(Type::zone_done), zone) || m_replicator.role() == Replicator::Role::none)
	{
		m_own_zones.erase(zone);
	}
}

bool WorldState::zone_held(const std::string& zone)
{
	// The host's own run at its arrival is the one: the host's start of it may still wait among the held events
	if (m_replicator.holding())
	{
		++m_counts.zones_held;
		core::log::info("world: the zone '{}' is the host's while this game loads the host's: this run is held", zone);
		return true;
	}
	const auto found = m_zones.lower_bound({ zone, net::PlayerId{} });
	if (found == m_zones.end() || found->first != zone)
	{
		return false;
	}
	++m_counts.zones_held;
	core::log::trace("world: the zone '{}' plays for player {}: this machine's run is held", zone, found->second);
	return true;
}

void WorldState::reading_started(std::string key)
{
	m_reading = Reading{ std::move(key) };
}

bool WorldState::read_elsewhere() const noexcept
{
	return m_reading && m_reading->elsewhere;
}

void WorldState::reading_ended()
{
	m_reading.reset();
}

bool WorldState::send_zone(std::uint8_t type, const std::string& zone)
{
	const std::vector<std::byte> payload = encode_key(zone);
	if (payload.empty())
	{
		core::log::warn("world: the zone '{}', a name over {} bytes, was not sent", zone, max_world_name);
		return false;
	}
	if (m_replicator.role() == Replicator::Role::host)
	{
		m_replicator.emit(*this, type, payload);
		return true;
	}
	return m_replicator.request(*this, type, payload);
}

void WorldState::zone_message(std::uint8_t type, const std::string& zone, net::PlayerId origin)
{
	const bool playing = type == static_cast<std::uint8_t>(Type::zone_playing);
	if (playing)
	{
		m_zones.emplace(zone, origin);
	}
	else
	{
		m_zones.erase({ zone, origin });
	}
	core::log::trace("world: the zone '{}' {} for player {}", zone, playing ? "plays" : "ended", origin);
}

bool WorldState::send(const WorldChange& change)
{
	const std::vector<std::byte> payload = encode(change);
	if (payload.empty() && !std::holds_alternative<RestCall>(change))
	{
		core::log::warn("world: {} with a name over {} bytes was not sent", describe(change), max_world_name);
		return false;
	}
	const auto type = static_cast<std::uint8_t>(type_of(change));
	if (m_replicator.role() == Replicator::Role::host)
	{
		m_replicator.emit(*this, type, payload);
	}
	else if (!m_replicator.request(*this, type, payload))
	{
		return false;
	}
	core::log::trace("world: sent {}", describe(change));
	record(m_replicator.local(), change, State::sent);
	++m_counts.sent;
	return true;
}

HealShow WorldState::show_of(const WorldChange& change, net::PlayerId origin)
{
	if (std::holds_alternative<RestCall>(change))
	{
		if (!std::ranges::contains(m_resting, origin))
		{
			m_resting.push_back(origin);
		}
		return HealShow::none;
	}
	const auto* heal = std::get_if<HealCall>(&change);
	if (heal == nullptr)
	{
		return HealShow::none;
	}
	if (heal->kind == HealKind::party)
	{
		return HealShow::heal;
	}
	// A rest's menu runs its full heal after its rest, from the same machine
	return std::erase(m_resting, origin) != 0 ? HealShow::rest : HealShow::none;
}

WorldState::State WorldState::apply(const WorldChange& change, net::PlayerId origin)
{
	if (const auto* write = std::get_if<EntryWrite>(&change))
	{
		if (m_game.entry(write->container, write->key) == write->value)
		{
			return State::equal;
		}
		const bool read_here = m_reading && write->container == Container::interacted && write->key == m_reading->key;
		if (read_here && write->value != 0)
		{
			m_reading->elsewhere = true;
			core::log::trace("world: '{}' is read here: player {}'s entry is stored, its document left to this reading",
				write->key, origin);
		}
		m_applying_state = true;
		const WorldGame::Written written = m_game.write(write->container, write->key, write->value, !read_here);
		m_applying_state = false;
		return state_of(written);
	}
	if (const auto* spawn = std::get_if<SpawnPointAdd>(&change))
	{
		m_applying_state = true;
		const WorldGame::Added added = m_game.add_spawn_point(spawn->level, spawn->tag);
		m_applying_state = false;
		return state_of(added);
	}
	if (const auto* section = std::get_if<MapSectionAdd>(&change))
	{
		m_applying_state = true;
		const WorldGame::Added added = m_game.add_map_section(section->section);
		m_applying_state = false;
		return state_of(added);
	}
	if (std::holds_alternative<RestCall>(change))
	{
		// The writes its resets make are sent: another machine may not have those objects loaded
		m_applying_call = true;
		const bool rested = m_game.rest();
		m_applying_call = false;
		(void)show_of(change, origin);
		if (rested)
		{
			m_notices.push_back({ Notice::Kind::rest, origin });
		}
		return rested ? State::applied : State::failed;
	}
	const HealKind kind = std::get<HealCall>(change).kind;
	std::optional<net::PlayerId>& waiting = m_heals[heal_index(kind)];
	if (waiting || !m_game.controller())
	{
		// The same heal twice heals once
		if (!waiting)
		{
			waiting = origin;
		}
		else
		{
			(void)show_of(change, origin);
		}
		return State::waiting;
	}
	const HealShow show = show_of(change, origin);
	m_applying_call = true;
	const bool healed = m_game.heal(kind, show);
	m_applying_call = false;
	if (healed && kind == HealKind::party)
	{
		m_notices.push_back({ Notice::Kind::heal, origin });
	}
	return healed ? State::applied : State::failed;
}

void WorldState::count(State state)
{
	switch (state)
	{
		case State::applied:
			++m_counts.applied;
			break;
		case State::stored:
			++m_counts.stored;
			break;
		case State::equal:
			++m_counts.equal;
			break;
		case State::failed:
			++m_counts.failed;
			break;
		case State::echo:
			++m_counts.echoes;
			break;
		case State::sent:
		case State::waiting:
		case State::dropped:
			break;
	}
}

void WorldState::on_event(const wire::Event& event)
{
	const auto type = static_cast<Type>(event.type);
	if (type == Type::answer)
	{
		if (const auto answer = decode_answer(event.payload))
		{
			answered(answer->first, answer->second);
			return;
		}
	}
	else if (is_zone(type))
	{
		if (const auto zone = decode_key(event.payload))
		{
			// This machine's own comes back: it plays here
			if (event.origin != m_replicator.local())
			{
				zone_message(event.type, *zone, event.origin);
			}
			return;
		}
	}
	else if (const auto change = decode_change(type, event.payload))
	{
		// Its origin ran a rest or a heal before sending it. An entry or a set is applied when it differs, echoes
		// included, so that the host's order wins
		const bool call = std::holds_alternative<RestCall>(*change) || std::holds_alternative<HealCall>(*change);
		const State state = call && event.origin == m_replicator.local() ? State::echo : apply(*change, event.origin);
		if (state == State::failed)
		{
			core::log::warn("world: {} from player {} failed here", describe(*change), event.origin);
		}
		else
		{
			core::log::trace("world: {} from player {}: {}", describe(*change), event.origin, to_string(state));
		}
		count(state);
		record(event.origin, *change, state);
		return;
	}
	++m_counts.malformed;
	core::log::warn("world: a malformed event of type {} from the host was dropped", event.type);
}

void WorldState::on_request(net::PlayerId from, const wire::Request& request)
{
	const auto type = static_cast<Type>(request.type);
	if (type == Type::claim || type == Type::release)
	{
		if (const auto chest = decode_key(request.payload))
		{
			if (type == Type::claim)
			{
				claim(from, *chest);
			}
			else if (const auto held = m_claims.find(*chest); held != m_claims.end() && held->second == from)
			{
				m_claims.erase(held);
			}
			return;
		}
	}
	else if (is_zone(type))
	{
		if (const auto zone = decode_key(request.payload))
		{
			zone_message(request.type, *zone, from);
			m_replicator.emit(*this, request.type, request.payload, net::to_all, from);
			return;
		}
	}
	else if (const auto change = decode_change(type, request.payload))
	{
		const State state = apply(*change, from);
		if (state == State::failed)
		{
			core::log::warn("world: {} from player {} failed here", describe(*change), from);
		}
		else
		{
			core::log::trace("world: {} from player {}: {}", describe(*change), from, to_string(state));
		}
		count(state);
		record(from, *change, state);
		// What changed here goes on, and an entry equal here too: a chain this machine's load step ran (a lever's
		// doors) did not run on a machine without the object loaded. A waiting heal goes when it runs
		if (state == State::applied || state == State::stored
			|| (state == State::equal && std::holds_alternative<EntryWrite>(*change)))
		{
			m_replicator.emit(*this, request.type, request.payload, net::to_all, from);
		}
		return;
	}
	++m_counts.malformed;
	core::log::warn("world: a malformed request of type {} from player {} was dropped", request.type, from);
}

void WorldState::claim(net::PlayerId from, const std::string& chest)
{
	const auto held = m_claims.find(chest);
	const bool opened = m_game.entry(Container::interacted, chest) == 1;
	const bool granted = !opened && (held == m_claims.end() || held->second == from);
	if (granted)
	{
		m_claims[chest] = from;
		++m_counts.granted;
	}
	else
	{
		++m_counts.refused;
	}
	core::log::trace("world: the chest '{}' {} to player {}", chest, granted ? "granted" : "refused", from);
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::answer), encode_key(chest, granted), from);
}

void WorldState::answered(const std::string& chest, bool granted)
{
	m_pending.erase(chest);
	if (!granted)
	{
		core::log::trace("world: the chest '{}' was refused", chest);
		return;
	}
	m_opening = chest;
	const bool opened = m_game.open(chest);
	m_opening.reset();
	core::log::trace("world: the chest '{}' granted, {}", chest, opened ? "opened" : "no longer at hand");
	request_release(chest);
}

void WorldState::request_release(const std::string& chest)
{
	m_replicator.request(*this, static_cast<std::uint8_t>(Type::release), encode_key(chest));
}

void WorldState::apply_heal(HealKind kind)
{
	const net::PlayerId origin = *std::exchange(m_heals[heal_index(kind)], std::nullopt);
	const HealShow show = show_of(HealCall{ kind }, origin);
	m_applying_call = true;
	const bool healed = m_game.heal(kind, show);
	m_applying_call = false;
	const State state = healed ? State::applied : State::failed;
	count(state);
	const HealCall change{ kind };
	for (Record& line : m_records)
	{
		if (line.state == State::waiting && line.change == WorldChange(change))
		{
			line.state = state;
		}
	}
	if (!healed)
	{
		core::log::warn("world: {} from player {} failed here", describe(change), origin);
		return;
	}
	if (kind == HealKind::party)
	{
		m_notices.push_back({ Notice::Kind::heal, origin });
	}
	if (m_replicator.role() == Replicator::Role::host)
	{
		m_replicator.emit(*this, static_cast<std::uint8_t>(Type::heal), encode(change), net::to_all, origin);
	}
}

void WorldState::tick()
{
	for (auto& [key, destination] : std::exchange(m_moves, {}))
	{
		if (m_game.entry(Container::moving_platforms, key) != destination)
		{
			send(EntryWrite{ Container::moving_platforms, std::move(key), destination });
		}
	}
	if ((m_heals[0] || m_heals[1]) && m_game.controller())
	{
		for (const HealKind kind : { HealKind::full, HealKind::party })
		{
			if (m_heals[heal_index(kind)])
			{
				apply_heal(kind);
			}
		}
	}
}

std::vector<WorldState::Notice> WorldState::take_notices()
{
	return std::exchange(m_notices, {});
}

void WorldState::reset()
{
	// The snapshot this machine starts over from holds the waiting heals, which the host ran before sending it, and
	// replaces the world its unsent platform starts moved in. The writers' and the calls' depths count calls the game
	// still has in progress
	for (Record& line : m_records)
	{
		if (line.state == State::waiting)
		{
			line.state = State::dropped;
		}
	}
	m_heals = {};
	m_resting.clear();
	m_moves.clear();
	m_reading.reset();
	m_claims.clear();
	m_pending.clear();
	m_zones.clear();
	// A client starts over from a snapshot once its cut is known, so it can say that its own zones' game actions
	// ended with the game it had; one that cannot keeps them for the next
	for (auto zone = m_own_zones.begin(); zone != m_own_zones.end();)
	{
		const bool ended = m_replicator.role() != Replicator::Role::client
						   || send_zone(static_cast<std::uint8_t>(Type::zone_done), *zone);
		zone = ended ? m_own_zones.erase(zone) : std::next(zone);
	}
}

void WorldState::player_left(net::PlayerId player)
{
	std::erase(m_resting, player);
	std::erase_if(m_claims,
		[&](const auto& claim)
		{
			return claim.second == player;
		});
	for (auto zone = m_zones.begin(); zone != m_zones.end();)
	{
		if (zone->second != player)
		{
			++zone;
			continue;
		}
		m_replicator.emit(
			*this, static_cast<std::uint8_t>(Type::zone_done), encode_key(zone->first), net::to_all, player);
		zone = m_zones.erase(zone);
	}
}

void WorldState::write_cut(std::vector<std::byte>& out) const
{
	if (m_claims.empty() && m_zones.empty() && m_own_zones.empty())
	{
		return;
	}
	net::Writer writer(out);
	writer.varint(m_claims.size());
	for (const auto& [chest, player] : m_claims)
	{
		writer.string(chest, max_world_name);
		writer.u8(player);
	}
	writer.varint(m_zones.size() + m_own_zones.size());
	for (const auto& [zone, player] : m_zones)
	{
		writer.string(zone, max_world_name);
		writer.u8(player);
	}
	for (const std::string& zone : m_own_zones)
	{
		writer.string(zone, max_world_name);
		writer.u8(net::host_player);
	}
}

void WorldState::read_cut(std::span<const std::byte> bytes)
{
	net::Reader reader(bytes);
	std::uint64_t count = 0;
	if (!reader.varint(count))
	{
		core::log::warn("world: the snapshot's claims are malformed");
		return;
	}
	for (std::uint64_t i = 0; i < count; ++i)
	{
		std::string chest;
		std::uint8_t player = 0;
		if (!reader.string(chest, max_world_name) || !reader.u8(player))
		{
			core::log::warn("world: the snapshot's claims are malformed");
			return;
		}
		// Its grant came before the cut, so this machine never ran it
		if (player == m_replicator.local())
		{
			request_release(chest);
		}
	}
	if (!reader.varint(count))
	{
		core::log::warn("world: the snapshot's zones are malformed");
		return;
	}
	for (std::uint64_t i = 0; i < count; ++i)
	{
		std::string zone;
		std::uint8_t player = 0;
		if (!reader.string(zone, max_world_name) || !reader.u8(player))
		{
			core::log::warn("world: the snapshot's zones are malformed");
			return;
		}
		// This machine's own ended with the game it had
		if (player != m_replicator.local())
		{
			m_zones.emplace(std::move(zone), player);
		}
	}
}

void WorldState::record(net::PlayerId origin, const WorldChange& change, State state)
{
	m_records.push_front({ origin, change, state });
	if (m_records.size() > world_changes_kept)
	{
		m_records.pop_back();
	}
}

WorldState::View WorldState::view() const
{
	View view = m_counts;
	view.changes.assign(m_records.begin(), m_records.end());
	for (const auto& [chest, player] : m_claims)
	{
		view.claims.push_back({ chest, player });
	}
	for (const auto& [zone, player] : m_zones)
	{
		view.zones.push_back({ zone, player });
	}
	view.waiting = static_cast<std::size_t>(m_heals[0].has_value()) + static_cast<std::size_t>(m_heals[1].has_value());
	return view;
}

std::string_view to_string(Container container) noexcept
{
	switch (container)
	{
		case Container::interacted:
			return "InteractedObjects";
		case Container::transient_interacted:
			return "TransientInteractedObjects";
		case Container::gpe_states:
			return "GPE_States";
		case Container::moving_platforms:
			return "MovingPlatformsStates";
	}
	return "unknown";
}

std::string_view to_string(WorldState::State state) noexcept
{
	switch (state)
	{
		case WorldState::State::sent:
			return "sent";
		case WorldState::State::applied:
			return "applied";
		case WorldState::State::stored:
			return "no object";
		case WorldState::State::equal:
			return "equal";
		case WorldState::State::failed:
			return "failed";
		case WorldState::State::waiting:
			return "waiting";
		case WorldState::State::dropped:
			return "dropped";
		case WorldState::State::echo:
			return "echo";
	}
	return "unknown";
}

std::string describe(const WorldChange& change)
{
	if (const auto* write = std::get_if<EntryWrite>(&change))
	{
		return std::format("{} {} = {}", to_string(write->container), write->key, write->value);
	}
	if (const auto* spawn = std::get_if<SpawnPointAdd>(&change))
	{
		return std::format("spawn point {} in {}", spawn->tag, spawn->level);
	}
	if (const auto* section = std::get_if<MapSectionAdd>(&change))
	{
		return std::format("map section {}", section->section);
	}
	if (std::holds_alternative<RestCall>(change))
	{
		return "rest";
	}
	return std::get<HealCall>(change).kind == HealKind::full ? "heal full" : "heal party";
}

} // namespace e33::game
