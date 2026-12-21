#include "player_file.hpp"

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <windows.h>

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <string_view>

namespace e33::mod
{

namespace
{

// In ui::Language's order
constexpr std::array<std::string_view, 3> languages{ "auto", "en", "ru" };

} // namespace

PlayerFile read_player_file(core::config::Config& file)
{
	const ui::Choices defaults;
	PlayerFile player;
	player.name = file.get_string("name", "");
	player.choices.language = static_cast<ui::Language>(file.get_choice("language", languages, 0));
	if (const double size = file.get_double("size", defaults.size, ui::sizes.front(), ui::sizes.back());
		std::ranges::contains(ui::sizes, size))
	{
		player.choices.size = size;
	}
	else
	{
		file.add_warning(std::format("size: {} is not a step of 0.25; using {}", size, defaults.size));
	}
	// An earlier version kept the menu key as a virtual-key code, `hotkey`: its default, Insert, gives the new default,
	// another code the physical key the active layout gives it
	const auto old_hotkey = static_cast<int>(file.get_int("hotkey", 0, 1, 254));
	if (const auto key = static_cast<int>(file.get_int("menu_key", 0, 0x01, 0xE07F)); key != 0)
	{
		if (ui::menu_key_allowed(key))
		{
			player.choices.menu_key = key;
		}
		else
		{
			file.add_warning(std::format(
				"menu_key: 0x{:02X} is not a key the menu can use; using 0x{:02X}", key, defaults.menu_key));
		}
	}
	else if (old_hotkey != 0 && old_hotkey != VK_INSERT)
	{
		// MapVirtualKey gives the navigation keys the numpad's codes, without the extended bit
		const bool navigation = (old_hotkey >= VK_PRIOR && old_hotkey <= VK_DOWN) || old_hotkey == VK_DELETE;
		auto converted = static_cast<int>(MapVirtualKeyW(static_cast<UINT>(old_hotkey), MAPVK_VK_TO_VSC_EX));
		if (navigation && converted != 0)
		{
			converted = 0xE000 | (converted & 0xFF);
		}
		if (ui::menu_key_allowed(converted))
		{
			player.choices.menu_key = converted;
		}
		else
		{
			file.add_warning(std::format("hotkey: 0x{:02X} is not a key the menu can use; using menu_key 0x{:02X}",
				old_hotkey, defaults.menu_key));
		}
	}
	// 0 is none; the menu key's is none too, as the two must differ
	const auto accept_key = static_cast<int>(file.get_int("accept_key", defaults.accept_key, 0, 0xE07F));
	if (accept_key != 0 && !ui::menu_key_allowed(accept_key))
	{
		file.add_warning(std::format(
			"accept_key: 0x{:02X} is not a key the menu can use; using 0x{:02X}", accept_key, defaults.accept_key));
	}
	else
	{
		player.choices.accept_key = accept_key;
	}
	if (player.choices.accept_key == player.choices.menu_key)
	{
		file.add_warning(std::format("accept_key: 0x{:02X} is the menu key; no accept key", player.choices.accept_key));
		player.choices.accept_key = 0;
	}
	player.choices.rich_presence = file.get_bool("rich_presence", defaults.rich_presence);
	file.finish();
	return player;
}

PlayerFile load_player_file(const std::filesystem::path& file)
{
	core::config::Config config;
	config.load(file);
	const PlayerFile player = read_player_file(config);
	for (const std::string& warning : config.warnings())
	{
		core::log::warn("player: {}", warning);
	}
	return player;
}

void save_player_file(const std::filesystem::path& file, const PlayerFile& player)
{
	// A cleaned name has neither quotes nor backslashes; escaping them anyway keeps the file valid TOML whatever
	// comes in.
	std::string escaped;
	for (const char c : player.name)
	{
		if (c == '"' || c == '\\')
		{
			escaped.push_back('\\');
		}
		escaped.push_back(c);
	}
	const ui::Choices& choices = player.choices;
	std::filesystem::path temporary = file;
	temporary += L".tmp";
	{
		std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
		out << "# The name and the settings chosen in the Co-op window; written by the mod.\r\n"
			<< std::format("name = \"{}\"\r\n", escaped)
			<< std::format("language = \"{}\"\r\n", languages[static_cast<std::size_t>(choices.language)])
			<< std::format("size = {:.2f}\r\n", choices.size)
			<< std::format("menu_key = 0x{:02X}\r\n", choices.menu_key)
			<< std::format("accept_key = 0x{:02X}\r\n", choices.accept_key)
			<< std::format("rich_presence = {}\r\n", choices.rich_presence);
		if (!out)
		{
			core::log::warn("player: cannot write {}", core::text::to_utf8(temporary.wstring()));
			return;
		}
	}
	if (!MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
	{
		core::log::warn("player: cannot replace {} (error {})", core::text::to_utf8(file.wstring()), GetLastError());
		return;
	}
	core::log::info("player: saved: name '{}', language {}, size {:.2f}, menu key 0x{:02X}, accept key 0x{:02X}, rich "
					"presence {}",
		player.name, languages[static_cast<std::size_t>(choices.language)], choices.size, choices.menu_key,
		choices.accept_key, choices.rich_presence ? "on" : "off");
}

} // namespace e33::mod
