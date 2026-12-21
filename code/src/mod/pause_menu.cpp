#include "pause_menu.hpp"

#include <e33/core/log.hpp>
#include <e33/game/pause_menu.hpp>
#include <e33/ui/overlay.hpp>

#include <string_view>
#include <utility>

namespace e33::mod
{

namespace
{

std::string_view to_string(ui::PauseEntry::Action action) noexcept
{
	switch (action)
	{
		case ui::PauseEntry::Action::none:
			return "nothing: the entry cannot be pressed now";
		case ui::PauseEntry::Action::host_steam:
			return "host on Steam";
		case ui::PauseEntry::Action::host_ip:
			return "host by IP, Steam being unavailable";
		case ui::PauseEntry::Action::invite:
			return "invite friends";
	}
	return "unknown";
}

} // namespace

void install_pause_menu(net::Session& session)
{
	game::pause_menu::install({
		.entry =
			[&session]
		{
			ui::PauseEntry entry = ui::pause_menu_entry(session);
			return game::pause_menu::Entry{
				.shown = entry.action != ui::PauseEntry::Action::none,
				.enabled = entry.enabled,
				.text = std::move(entry.text),
			};
		},
		.pressed =
			[&session]
		{
			core::log::info("pause menu: {}", to_string(ui::press_pause_menu_entry(session)));
		},
	});
}

} // namespace e33::mod
