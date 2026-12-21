#pragma once

#include <e33/net/hash.hpp>
#include <e33/net/session.hpp>

#include <compare>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// Network IDs: one game thing, the same ID on every machine.
namespace e33::game
{

enum class Kind : std::uint8_t
{
	none, // no context: a session-wide point or stream
	placed, // an actor loaded from a level package, by the hash of its path
	character, // a party character, by the hash of its CharactersCollection key
	player, // a session player, by its PlayerId
	named, // a session-wide thing with no game object, by the hash of a name a subsystem declares
	dynamic, // an object made at run time, numbered by the host
	enemy, // a battle's enemy, by its BattleSpotIndex; valid within the current battle
	count,
};

struct NetId
{
	Kind kind = Kind::none;
	std::uint64_t value = 0;

	friend auto operator<=>(const NetId&, const NetId&) = default;
};

// The XXH64 of an engine name or path folded to lower case: names compare without case, and each process spells a
// name as it first met it. What two machines compare is hashed this way.
[[nodiscard]] std::uint64_t name_hash(std::wstring_view text) noexcept;

[[nodiscard]] NetId placed_id(std::wstring_view path) noexcept;
[[nodiscard]] NetId character_id(std::wstring_view key) noexcept;
[[nodiscard]] NetId player_id(net::PlayerId player) noexcept;
[[nodiscard]] NetId named_id(std::string_view name) noexcept;
[[nodiscard]] NetId enemy_id(std::int32_t spot) noexcept;

// The placed IDs of one outer's objects, a level's actors: the outer's path is hashed once. Each is placed_id() of
// "<outer path>.<name>", the path ue::objects::path_of gives the object.
class PlacedIds
{
public:
	explicit PlacedIds(std::wstring_view outer_path) noexcept;
	[[nodiscard]] NetId child(std::wstring_view name) const noexcept;

private:
	net::Hasher m_prefix;
};

[[nodiscard]] std::string_view to_string(Kind kind) noexcept;
// "placed 0123456789abcdef", "player 1", "none"
[[nodiscard]] std::string to_string(NetId id);

struct NetIdHash
{
	[[nodiscard]] std::size_t operator()(const NetId& id) const noexcept
	{
		return static_cast<std::size_t>(id.value * 0x9E3779B97F4A7C15ull) ^ static_cast<std::size_t>(id.kind);
	}
};

// On the wire: the kind (u8), then the value (u64).
template<typename Stream> bool serialize(Stream& s, NetId& id)
{
	return s.enumeration(id.kind) && static_cast<std::uint8_t>(id.kind) < static_cast<std::uint8_t>(Kind::count)
		   && s.u64(id.value);
}
inline constexpr std::size_t net_id_size = 9;

} // namespace e33::game
