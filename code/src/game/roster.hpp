#pragma once

#include <e33/net/session.hpp>

#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Who walks as whom and which party members each player has. A character is named as the game names it (the FName text
// of a CharactersCollection key); names compare without case, as FNames do.
namespace e33::game
{

inline constexpr std::size_t max_character_name = 64;

// Each player's party members, in party order.
using Owned = std::map<net::PlayerId, std::vector<std::string>>;

// The characters a player may walk as in the host's game: walkable ones only, each list in the game's order.
struct Characters
{
	std::vector<std::string> party; // GI.CurrentParty
	std::vector<std::string> collection; // GI.GetCharacterNameCollection(false)
	friend bool operator==(const Characters&, const Characters&) = default;
};

[[nodiscard]] bool same_character(std::string_view a, std::string_view b) noexcept;
[[nodiscard]] bool contains_character(std::span<const std::string> list, std::string_view character) noexcept;

// Whether a player may change a character in the menus: every player, the host too, only a party member the
// distribution gives it; the host also a character no player has. `owner` is the character's (Roster::owner), nullopt
// when no player has it.
[[nodiscard]] constexpr bool may_change(net::PlayerId player, std::optional<net::PlayerId> owner) noexcept
{
	return owner ? *owner == player : player == net::host_player;
}

// The host's sharing of the party among `players` (the host first, then by id): each keeps its own, the host's
// choices (`given`) hold, the rest go to the fewest, and nobody has none while another has two or more.
[[nodiscard]] Owned distribute(std::span<const std::string> party, std::span<const net::PlayerId> players,
	const Owned& current, std::span<const std::pair<std::string, net::PlayerId>> given,
	const std::map<net::PlayerId, std::string>& walking);
// The character after `current` in `own`, around the end; nullopt when there is no other.
[[nodiscard]] std::optional<std::string> next_own(std::span<const std::string> own, std::string_view current);

class Roster
{
public:
	[[nodiscard]] std::optional<std::string> of(net::PlayerId player) const;
	[[nodiscard]] std::optional<net::PlayerId> holder(std::string_view character) const;
	// An empty name removes the player.
	void set(net::PlayerId player, std::string character);
	void clear() noexcept;
	[[nodiscard]] const std::map<net::PlayerId, std::string>& entries() const noexcept
	{
		return m_entries;
	}

	// The party members a player has; an empty list removes the player.
	[[nodiscard]] std::span<const std::string> owned(net::PlayerId player) const;
	void set_owned(net::PlayerId player, std::vector<std::string> characters);
	[[nodiscard]] std::optional<net::PlayerId> owner(std::string_view character) const;
	[[nodiscard]] const Owned& owned_entries() const noexcept
	{
		return m_owned;
	}

	// The first free character, walked and owned by nobody: the party's members first, then the rest of the
	// collection.
	[[nodiscard]] std::optional<std::string> first_free(const Characters& characters) const;
	// The free character after `current` in collection order, around the end; nullopt when none is free.
	[[nodiscard]] std::optional<std::string> next_free(const Characters& characters, std::string_view current) const;
	// The players whose character is no longer walkable.
	[[nodiscard]] std::vector<net::PlayerId> stale(const Characters& characters) const;

private:
	[[nodiscard]] bool taken(std::string_view character) const;

	std::map<net::PlayerId, std::string> m_entries;
	Owned m_owned;
};

} // namespace e33::game
