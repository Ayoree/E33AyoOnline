#pragma once

#include "settings.hpp"

#include <e33/core/pe.hpp>

#include <string>

namespace e33::net
{
class Session;
} // namespace e33::net

namespace e33::mod
{

// Creates the co-op session (its network thread sleeps until the player hosts or joins) and links it to the game's
// Steam through the exe's import of SteamAPI_RunCallbacks. Null if it cannot start; the reason is in the log. The
// session lives until the process exits. A `+connect_lobby <id>` on the command line joins that lobby once Steam is
// ready.
[[nodiscard]] net::Session* install_network(
	const Settings& settings, std::string game_build, const core::pe::Image& exe);

} // namespace e33::mod
