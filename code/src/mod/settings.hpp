#pragma once

#include <e33/core/config.hpp>
#include <e33/core/log.hpp>

#include <cstddef>
#include <string>

namespace e33::mod
{

struct UiSettings
{
	bool enabled = true;
	std::string font_path; // UTF-8; empty uses the default ImGui font
	bool open_on_start = false;
	bool dev_windows = false;
};

struct NetSettings
{
	int max_players = 3;
	bool look_up_public_ip = true;
};

struct Settings
{
	core::log::Level log_level = core::log::Level::info;
	bool log_console = false;
	std::size_t log_keep_files = 20;
	std::size_t crash_keep_files = 10;
	UiSettings ui;
	NetSettings net;
};

// Reads every key the mod knows, then lets the config report the ones it does not.
[[nodiscard]] Settings read_settings(core::config::Config& config);

} // namespace e33::mod
