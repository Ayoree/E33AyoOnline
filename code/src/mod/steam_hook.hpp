#pragma once

#include <e33/core/pe.hpp>

#include <expected>
#include <string>

namespace e33::mod
{

// Points the exe's delay-load slot of steam_api64.dll!SteamAPI_RunCallbacks at the mod, so net's Steam work runs on
// the game's own dispatch thread, just before each call, and the slot of SteamAPI_Shutdown, so the mod stops calling
// Steam before the game shuts it down. Before the game's Steam init: the slots are still unresolved then.
[[nodiscard]] std::expected<void, std::string> install_steam_hook(const core::pe::Image& exe);

} // namespace e33::mod
