#include "story_state.hpp"

#include <e33/core/log.hpp>
#include <e33/net/serialize.hpp>

#include <array>
#include <cstring>
#include <format>
#include <limits>
#include <span>

namespace e33::game
{

namespace
{

enum class Type : std::uint8_t
{
	write = 1,
};

constexpr std::uint8_t last_status = 5; // E_QuestStatus: 0 Invalid to 5 Failed

constexpr std::array<std::string_view, 6> status_names{ "Invalid", "NotStarted", "Started", "Completed", "Canceled",
	"Failed" };
// The enumerators' display names; their names run in another order
constexpr std::array<std::string_view, 7> exploration_capacities{ "AttackInWorld", "FreeAim", "FreeAimTeleport",
	"Overlay", "GameMenu", "FastTravel", "Camp" };
constexpr std::array<std::string_view, 6> world_map_capacities{ "Invalid", "Base", "HardenLands", "Swim", "SwimBoost",
	"Fly" };

template<std::size_t N> std::string named(const std::array<std::string_view, N>& names, std::int64_t value)
{
	if (value >= 0 && static_cast<std::uint64_t>(value) < N)
	{
		return std::string(names[static_cast<std::size_t>(value)]);
	}
	return std::to_string(value);
}

bool put_name(net::Writer& writer, const std::string& name)
{
	return !name.empty() && writer.string(name, max_story_name);
}

bool get_name(net::Reader& reader, std::string& name)
{
	return reader.string(name, max_story_name) && !name.empty();
}

bool get_byte(net::Reader& reader, std::int32_t& value, std::uint8_t last)
{
	std::uint8_t byte = 0;
	if (!reader.u8(byte) || byte > last)
	{
		return false;
	}
	value = byte;
	return true;
}

bool get_number(net::Reader& reader, std::int32_t& value)
{
	std::int64_t number = 0;
	if (!reader.svarint(number) || number < std::numeric_limits<std::int32_t>::min()
		|| number > std::numeric_limits<std::int32_t>::max())
	{
		return false;
	}
	value = static_cast<std::int32_t>(number);
	return true;
}

// The payload of a write. Empty when a name is empty or over the limit.
std::vector<std::byte> encode_write(const StoryWrite& write)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	const StoryKey& key = write.key;
	writer.u8(static_cast<std::uint8_t>(key.kind));
	const auto byte = static_cast<std::uint8_t>(write.value);
	bool fits = true;
	switch (key.kind)
	{
		case StoryKind::quest:
			fits = put_name(writer, key.name);
			writer.u8(byte);
			break;
		case StoryKind::objective:
			fits = put_name(writer, key.name) && put_name(writer, key.objective);
			writer.u8(byte);
			break;
		case StoryKind::dialogue:
			writer.raw(key.dialogue);
			writer.svarint(write.value);
			break;
		case StoryKind::cinematic:
			fits = put_name(writer, key.name);
			break;
		case StoryKind::tutorial:
			fits = put_name(writer, key.name);
			writer.u8(byte);
			break;
		case StoryKind::relationship:
			writer.u8(key.number);
			writer.svarint(write.value);
			break;
		case StoryKind::exploration_capacity:
			writer.u8(key.number);
			writer.u8(byte);
			break;
		case StoryKind::world_map_capacity:
			writer.u8(key.number);
			break;
		case StoryKind::free_aim_damage:
			writer.svarint(write.value);
			break;
	}
	if (!fits)
	{
		out.clear();
	}
	return out;
}

std::optional<StoryWrite> decode_write(std::span<const std::byte> payload)
{
	net::Reader reader(payload);
	std::uint8_t kind = 0;
	if (!reader.u8(kind) || kind < static_cast<std::uint8_t>(StoryKind::quest)
		|| kind > static_cast<std::uint8_t>(StoryKind::free_aim_damage))
	{
		return std::nullopt;
	}
	StoryWrite write;
	StoryKey& key = write.key;
	key.kind = static_cast<StoryKind>(kind);
	bool read = false;
	switch (key.kind)
	{
		case StoryKind::quest:
			read = get_name(reader, key.name) && get_byte(reader, write.value, last_status);
			break;
		case StoryKind::objective:
			read = get_name(reader, key.name) && get_name(reader, key.objective)
				   && get_byte(reader, write.value, last_status);
			break;
		case StoryKind::dialogue:
		{
			std::span<const std::byte> guid;
			read = reader.raw(guid, key.dialogue.size()) && get_number(reader, write.value);
			if (read)
			{
				std::memcpy(key.dialogue.data(), guid.data(), key.dialogue.size());
			}
			break;
		}
		case StoryKind::cinematic:
			read = get_name(reader, key.name);
			write.value = 1;
			break;
		case StoryKind::tutorial:
			read = get_name(reader, key.name) && get_byte(reader, write.value, 1);
			break;
		case StoryKind::relationship:
			read = reader.u8(key.number) && get_number(reader, write.value);
			break;
		case StoryKind::exploration_capacity:
			read = reader.u8(key.number) && get_byte(reader, write.value, 1);
			break;
		case StoryKind::world_map_capacity:
			read = reader.u8(key.number);
			write.value = 1;
			break;
		case StoryKind::free_aim_damage:
			read = get_number(reader, write.value);
			break;
	}
	if (!read || !reader.at_end())
	{
		return std::nullopt;
	}
	return write;
}

// The entry holds the write: free aim's damage level only rises, so a lower one changes nothing.
bool holds(const StoryWrite& write, std::optional<std::int32_t> current)
{
	if (!current)
	{
		return false;
	}
	return write.key.kind == StoryKind::free_aim_damage ? *current >= write.value : *current == write.value;
}

} // namespace

StoryState::StoryState(
	Replicator& replicator, StoryGame& game, std::function<bool()> in_battle, std::function<bool()> in_copy)
	: m_replicator(replicator), m_game(game), m_in_battle(std::move(in_battle)), m_in_copy(std::move(in_copy))
{}

void StoryState::writer_started(std::vector<StoryKey> keys, bool dispatching)
{
	Writer writer;
	// What a shared battle writes, every machine in it makes itself; its tutorials follow each machine's own game. A
	// cinematic's copy writes what its origin sends.
	writer.own = m_applying || !dispatching || m_in_copy()
				 || (!keys.empty() && keys.front().kind != StoryKind::tutorial && m_in_battle());
	if (!writer.own)
	{
		for (StoryKey& key : keys)
		{
			std::optional<std::int32_t> before = m_game.entry(key);
			writer.entries.emplace_back(std::move(key), before);
		}
	}
	m_writers.push_back(std::move(writer));
}

void StoryState::writer_ended()
{
	if (m_writers.empty())
	{
		return;
	}
	Writer writer = std::move(m_writers.back());
	m_writers.pop_back();
	if (writer.own)
	{
		return;
	}
	for (auto& [key, before] : writer.entries)
	{
		const std::optional<std::int32_t> after = m_game.entry(key);
		if (after && after != before)
		{
			send(StoryWrite{ std::move(key), *after });
		}
	}
}

void StoryState::post_battle_started()
{
	++m_post_battle;
}

void StoryState::post_battle_ended()
{
	if (m_post_battle != 0)
	{
		--m_post_battle;
	}
}

bool StoryState::skip_game_action(bool listed)
{
	if (!listed || m_post_battle == 0 || m_replicator.role() != Replicator::Role::client || !m_replicator.can_request())
	{
		return false;
	}
	++m_counts.skipped;
	core::log::info("story: the game action after a battle runs on the host, skipped here");
	return true;
}

void StoryState::send(const StoryWrite& write)
{
	const std::vector<std::byte> payload = encode_write(write);
	if (payload.empty())
	{
		core::log::warn(
			"story: {} with an empty name or one over {} bytes was not sent", describe(write), max_story_name);
		return;
	}
	const auto type = static_cast<std::uint8_t>(Type::write);
	if (m_replicator.role() == Replicator::Role::host)
	{
		m_replicator.emit(*this, type, payload);
	}
	else if (!m_replicator.request(*this, type, payload))
	{
		return;
	}
	core::log::trace("story: sent {}", describe(write));
	record(m_replicator.local(), write, State::sent);
	++m_counts.sent;
}

StoryState::State StoryState::apply(const StoryWrite& write)
{
	if (holds(write, m_game.entry(write.key)))
	{
		return State::equal;
	}
	m_applying = true;
	const bool called = m_game.write(write);
	m_applying = false;
	// A writer refuses what its tables lack: a quest or an objective of another build
	return called && holds(write, m_game.entry(write.key)) ? State::applied : State::failed;
}

void StoryState::count(State state)
{
	switch (state)
	{
		case State::applied:
			++m_counts.applied;
			break;
		case State::equal:
			++m_counts.equal;
			break;
		case State::failed:
			++m_counts.failed;
			break;
		case State::sent:
			break;
	}
}

void StoryState::on_event(const wire::Event& event)
{
	const auto write
		= event.type == static_cast<std::uint8_t>(Type::write) ? decode_write(event.payload) : std::nullopt;
	if (!write)
	{
		++m_counts.malformed;
		core::log::warn("story: a malformed event of type {} from the host was dropped", event.type);
		return;
	}
	// Echoes included, so that the host's order wins
	const State state = apply(*write);
	if (state == State::failed)
	{
		core::log::warn("story: {} from player {} failed here", describe(*write), event.origin);
	}
	else
	{
		core::log::trace("story: {} from player {}: {}", describe(*write), event.origin, to_string(state));
	}
	count(state);
	record(event.origin, *write, state);
}

void StoryState::on_request(net::PlayerId from, const wire::Request& request)
{
	const auto write
		= request.type == static_cast<std::uint8_t>(Type::write) ? decode_write(request.payload) : std::nullopt;
	if (!write)
	{
		++m_counts.malformed;
		core::log::warn("story: a malformed request of type {} from player {} was dropped", request.type, from);
		return;
	}
	const State state = apply(*write);
	if (state == State::failed)
	{
		core::log::warn("story: {} from player {} failed here", describe(*write), from);
	}
	else
	{
		core::log::trace("story: {} from player {}: {}", describe(*write), from, to_string(state));
	}
	count(state);
	record(from, *write, state);
	// What the host holds already, it sent when it changed or its snapshot carried
	if (state == State::applied)
	{
		m_replicator.emit(*this, request.type, request.payload, net::to_all, from);
	}
}

void StoryState::record(net::PlayerId origin, const StoryWrite& write, State state)
{
	m_records.push_front({ origin, write, state });
	if (m_records.size() > story_changes_kept)
	{
		m_records.pop_back();
	}
}

StoryState::View StoryState::view() const
{
	View view = m_counts;
	view.changes.assign(m_records.begin(), m_records.end());
	return view;
}

std::string_view to_string(StoryKind kind) noexcept
{
	switch (kind)
	{
		case StoryKind::quest:
			return "quest";
		case StoryKind::objective:
			return "objective";
		case StoryKind::dialogue:
			return "dialogue";
		case StoryKind::cinematic:
			return "cinematic";
		case StoryKind::tutorial:
			return "tutorial";
		case StoryKind::relationship:
			return "relationship";
		case StoryKind::exploration_capacity:
			return "exploration capacity";
		case StoryKind::world_map_capacity:
			return "world map capacity";
		case StoryKind::free_aim_damage:
			return "free aim damage";
	}
	return "unknown";
}

std::string_view to_string(StoryState::State state) noexcept
{
	switch (state)
	{
		case StoryState::State::sent:
			return "sent";
		case StoryState::State::applied:
			return "applied";
		case StoryState::State::equal:
			return "equal";
		case StoryState::State::failed:
			return "failed";
	}
	return "unknown";
}

std::string key_text(const StoryKey& key)
{
	switch (key.kind)
	{
		case StoryKind::quest:
		case StoryKind::cinematic:
		case StoryKind::tutorial:
			return key.name;
		case StoryKind::objective:
			return std::format("{}.{}", key.name, key.objective);
		case StoryKind::dialogue:
		{
			// Preserve Unreal's four 32-bit FGuid fields when formatting the dialogue ID.
			std::array<std::uint32_t, 4> parts{};
			std::memcpy(parts.data(), key.dialogue.data(), key.dialogue.size());
			return std::format("{:08X}-{:08X}-{:08X}-{:08X}", parts[0], parts[1], parts[2], parts[3]);
		}
		case StoryKind::relationship:
			return std::to_string(key.number);
		case StoryKind::exploration_capacity:
			return named(exploration_capacities, key.number);
		case StoryKind::world_map_capacity:
			return named(world_map_capacities, key.number);
		case StoryKind::free_aim_damage:
			break;
	}
	return {};
}

std::string value_text(const StoryWrite& write)
{
	switch (write.key.kind)
	{
		case StoryKind::quest:
		case StoryKind::objective:
			return named(status_names, write.value);
		case StoryKind::cinematic:
			return "played";
		case StoryKind::tutorial:
			return write.value != 0 ? "completed" : "not completed";
		case StoryKind::exploration_capacity:
			return write.value != 0 ? "unlocked" : "locked";
		case StoryKind::world_map_capacity:
			return "unlocked";
		case StoryKind::dialogue:
		case StoryKind::relationship:
		case StoryKind::free_aim_damage:
			break;
	}
	return std::to_string(write.value);
}

std::string describe(const StoryWrite& write)
{
	const std::string key = key_text(write.key);
	if (key.empty())
	{
		return std::format("{} = {}", to_string(write.key.kind), value_text(write));
	}
	return std::format("{} {} = {}", to_string(write.key.kind), key, value_text(write));
}

} // namespace e33::game
