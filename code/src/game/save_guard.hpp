#pragma once

#include <chrono>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

// Which save-system names are game saves, and the host's backups.
namespace e33::game::save_guard
{

inline constexpr std::size_t kept_backups = 10;

// True for a game save: every name except the settings the player changes. `name` may carry the "<SteamID>/"
// prefix the game adds, or be a file stem.
[[nodiscard]] bool is_protected(std::wstring_view name) noexcept;

// The Saved directory name and Steam ID keep backups separate across game instances.
[[nodiscard]] std::wstring backup_key(const std::filesystem::path& save_folder);
// Local time in YYYY-MM-DD_HH-MM-SS format for filenames.
[[nodiscard]] std::wstring stamp(std::chrono::system_clock::time_point now);

// Copies the game saves of `save_folder` and its Backup\ into root\<key>\<yyyy-mm-dd_HH-MM-SS>\ and removes all but
// the `keep` newest of those folders. Returns the new folder.
[[nodiscard]] std::expected<std::filesystem::path, std::string> back_up(const std::filesystem::path& save_folder,
	const std::filesystem::path& root, std::chrono::system_clock::time_point now, std::size_t keep = kept_backups);

} // namespace e33::game::save_guard
