#pragma once

#include "player_file.hpp"
#include "settings.hpp"

#include <filesystem>

namespace e33::net
{
class Session;
} // namespace e33::net

namespace e33::game
{
class Coop;
} // namespace e33::game

namespace e33::mod
{

// Installs the ImGui overlay, wiring it to the UE layer through the ui provider interfaces. Called from E33Init
// after the UE layer is installed, before the game's entry point. Never fatal: a failure only means no overlay.
// `session` and `coop` (may be null) feed the session window; `player` is Player.toml as loaded, which the overlay
// writes back at each change of the name or the choices. `known_build` is false when the game's build is not one the
// mod knows.
void install_overlay(const Settings& settings, const PlayerFile& player, const std::filesystem::path& directory,
	net::Session* session, game::Coop* coop, bool known_build);

} // namespace e33::mod
