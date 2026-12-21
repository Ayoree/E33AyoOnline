#pragma once

#include <e33/core/config.hpp>
#include <e33/ui/overlay.hpp>

#include <filesystem>
#include <string>

namespace e33::mod
{

// Player.toml beside the config: the name chosen in the "Co-op" window and the choices of its "Settings" header,
// written by the mod at each change, so the template config does not list them.
struct PlayerFile
{
	std::string name; // empty: the Steam profile name
	ui::Choices choices;
	friend bool operator==(const PlayerFile&, const PlayerFile&) = default;
};

// Reads every key, then lets the file report the ones it does not know. A missing key is its default; an invalid
// value is its default with a warning, as in the config.
[[nodiscard]] PlayerFile read_player_file(core::config::Config& file);

// Loads and reads the file, its warnings in the log. A missing file is every default.
[[nodiscard]] PlayerFile load_player_file(const std::filesystem::path& file);

// Replaces the file in one step (a temporary file, then a rename); a failure is a warning in the log.
void save_player_file(const std::filesystem::path& file, const PlayerFile& player);

} // namespace e33::mod
