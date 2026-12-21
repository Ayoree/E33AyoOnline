#include "settings.hpp"

#include <array>
#include <string_view>

namespace e33::mod
{

namespace
{

constexpr std::array<std::string_view, 5> log_levels{ "trace", "debug", "info", "warn", "error" };

#ifdef _DEBUG
constexpr bool console_by_default = true;
constexpr bool dev_windows_by_default = true;
#else
constexpr bool console_by_default = false;
constexpr bool dev_windows_by_default = false;
#endif // _DEBUG

} // namespace

Settings read_settings(core::config::Config& config)
{
	Settings settings;
	settings.log_level = static_cast<core::log::Level>(config.get_choice("log.level", log_levels, 2));
	settings.log_console = config.get_bool("log.console", console_by_default);
	settings.log_keep_files = static_cast<std::size_t>(config.get_int("log.keep_files", 20, 1, 1000));
	settings.crash_keep_files = static_cast<std::size_t>(config.get_int("crash.keep_files", 10, 1, 1000));

	settings.ui.enabled = config.get_bool("ui.enabled", true);
	settings.ui.font_path = config.get_string("ui.font_path", "C:\\Windows\\Fonts\\segoeui.ttf");
	settings.ui.open_on_start = config.get_bool("ui.open_on_start", false);
	settings.ui.dev_windows = config.get_bool("ui.dev_windows", dev_windows_by_default);

	settings.net.max_players = static_cast<int>(config.get_int("net.max_players", 3, 2, 6));
	settings.net.look_up_public_ip = config.get_bool("net.look_up_public_ip", true);

	config.finish();
	return settings;
}

} // namespace e33::mod
