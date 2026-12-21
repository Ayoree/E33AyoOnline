#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>

// The process's link to the game's Steam.

namespace e33::net::steam
{

// The local Steam profile name; empty before Steam is ready or without it (the session shows "Unnamed").
[[nodiscard]] std::string persona_name();

// The lobby of a "+connect_lobby <id>" in `text` (a command line, a rich presence connect string): nullopt without
// the flag, 0 when what follows it is no lobby id.
[[nodiscard]] std::optional<std::uint64_t> connect_lobby(std::string_view text);

// This player's rich presence on Steam.
struct RichPresence
{
	std::string status; // shown in the friends list's "View game info"
	std::string group; // the party's id, the same on every machine of the session; empty for none
	std::size_t group_size = 0;
	std::uint64_t lobby = 0; // a Steam lobby this machine hosts, for friends' "Join Game"; 0 for none
};
using RichPresenceKeys = std::map<std::string, std::string, std::less<>>;
[[nodiscard]] RichPresenceKeys rich_presence_keys(const RichPresence& presence);
// Any thread. Steam gets these keys at its next dispatch while it is available, every other key the mod set emptied;
// an empty set takes back all the mod's keys. Keys the game sets itself are left alone.
void set_rich_presence(RichPresenceKeys keys);
// Any thread, right after the game has written its own rich presence, which clears every key and writes back stale
// copies of others: at the next dispatch the mod sets all its wanted keys again and empties every other key it has ever
// set. Never throws.
void rich_presence_overwritten() noexcept;

// Called by the mod on the thread that runs SteamAPI_RunCallbacks, just before each call. Never throws.
void on_dispatch() noexcept;

// Steam stays unavailable, for this reason: the mod could not reach SteamAPI_RunCallbacks.
void disable(std::string reason);

// Called by the mod at the engine's first tick: the game starts Steam, if at all, while the engine starts, so Steam is
// unavailable if the game has not called SteamAPI_RunCallbacks by then, until it does, and from then on while Steam is
// not logged on.
void engine_started();

// Called by the mod on the thread that calls SteamAPI_Shutdown, just before it: the mod's rich presence keys are
// emptied, and no thread of the mod calls Steam after this returns. Never throws.
void shut_down() noexcept;

struct DispatchStats
{
	std::uint64_t calls = 0;
	std::uint64_t average_interval_us = 0;
	std::uint64_t longest_interval_us = 0;
};
[[nodiscard]] DispatchStats dispatch_stats() noexcept;

} // namespace e33::net::steam
