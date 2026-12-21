#pragma once

namespace e33::net
{
class Session;
} // namespace e33::net

namespace e33::mod
{

// Puts "Open online lobby" into the game's pause menu: the game layer builds the entry, the overlay's logic says what
// it shows and does for the session's state. The session lives as long as the process.
void install_pause_menu(net::Session& session);

} // namespace e33::mod
