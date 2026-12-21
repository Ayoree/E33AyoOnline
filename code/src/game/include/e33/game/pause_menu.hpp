#pragma once

#include <functional>
#include <string>

// "Open online lobby" in the game's pause menu: an entry made of the game's own widgets, whose state and press the
// caller gives, so the game layer touches no session here.
namespace e33::game::pause_menu
{

struct Entry
{
	bool shown = false;
	bool enabled = false;
	std::string text;
	friend bool operator==(const Entry&, const Entry&) = default;
};

struct Options
{
	std::function<Entry()> entry; // judged at each game tick while a pause menu shows
	std::function<void()> pressed;
};

// Builds the entry into every pause menu the game makes from the next game tick on; both callbacks run on the game
// thread. Any thread, once.
void install(Options options);

} // namespace e33::game::pause_menu
