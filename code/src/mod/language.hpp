#pragma once

// The game's own language for the menu's "Automatic": the engine's at the first tick, then each culture the game's
// options set, given to ui::set_game_language.
namespace e33::mod::language
{

// Called from E33Init after the UE layer is installed; the work starts at the first tick.
void install();

} // namespace e33::mod::language
