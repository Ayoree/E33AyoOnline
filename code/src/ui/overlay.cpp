#include <e33/ui/overlay.hpp>

#include "fonts.hpp"
#include "input.hpp"
#include "internal.hpp"
#include "renderer_dx12.hpp"
#include "text.hpp"
#include "ui_logic.hpp"
#include "windows/windows.hpp"

#include <e33/core/log.hpp>
#include <e33/net/session.hpp>

#include <imgui.h>
#include <imgui_impl_win32.h>

#include <atomic>

namespace e33::ui
{

namespace
{

struct Shared
{
	Config config;
	Providers providers;
	std::atomic<bool> visible{ false };
	std::atomic<std::uint64_t> menu_frames{ 0 };
	std::recursive_mutex imgui;
	std::atomic<Language> language{ Language::automatic };
	std::atomic<double> size{ 1.0 };
	std::atomic<int> menu_key{ default_menu_key };
	std::atomic<int> accept_key{ default_accept_key };
	std::atomic<bool> rich_presence{ true };
	std::atomic<internal::Capturing> capturing{ internal::Capturing::none };
	Choices saved; // what save_choices last got; the render thread's
	std::atomic<bool> game_russian{ false };
	std::atomic<std::uint16_t> host_port{ net::default_port };
	std::atomic<bool> session_focus{ false };
};

Shared& state() noexcept
{
	static Shared* const instance = new Shared;
	return *instance;
}

bool g_show_hooks = true;
bool g_show_network = true;
bool g_show_game = true;
bool g_show_replication = true;
bool g_show_avatars = true;
bool g_show_battle = true;
bool g_show_performance = true;

} // namespace

namespace internal
{

const Config& config() noexcept
{
	return state().config;
}

const Providers& providers() noexcept
{
	return state().providers;
}

bool visible() noexcept
{
	return state().visible.load(std::memory_order_acquire);
}

void set_visible(bool value) noexcept
{
	state().visible.store(value, std::memory_order_release);
	if (!value)
	{
		state().capturing.store(Capturing::none, std::memory_order_release);
	}
}

Choices choices() noexcept
{
	return Choices{
		.language = state().language.load(std::memory_order_acquire),
		.size = state().size.load(std::memory_order_acquire),
		.menu_key = state().menu_key.load(std::memory_order_acquire),
		.accept_key = state().accept_key.load(std::memory_order_acquire),
		.rich_presence = state().rich_presence.load(std::memory_order_acquire),
	};
}

void set_language(Language language) noexcept
{
	state().language.store(language, std::memory_order_release);
}

void set_size(double size) noexcept
{
	state().size.store(size, std::memory_order_release);
	renderer::rebuild_fonts();
}

void set_menu_key(int key) noexcept
{
	state().menu_key.store(key, std::memory_order_release);
}

void set_accept_key(int key) noexcept
{
	state().accept_key.store(key, std::memory_order_release);
}

void set_rich_presence(bool on) noexcept
{
	state().rich_presence.store(on, std::memory_order_release);
}

void set_capturing(Capturing value) noexcept
{
	state().capturing.store(value, std::memory_order_release);
}

Capturing capturing() noexcept
{
	return state().capturing.load(std::memory_order_acquire);
}

void set_host_port(std::uint16_t port) noexcept
{
	state().host_port.store(port, std::memory_order_relaxed);
}

bool take_session_focus() noexcept
{
	return state().session_focus.exchange(false, std::memory_order_acq_rel);
}

bool game_russian() noexcept
{
	return state().game_russian.load(std::memory_order_acquire);
}

std::recursive_mutex& imgui_lock() noexcept
{
	return state().imgui;
}

void on_first_present(void* hwnd)
{
	ImGui_ImplWin32_Init(hwnd);
	input::install(hwnd);
}

void configure_fonts(unsigned dpi)
{
	const double scale = resolve_scale(choices().size, dpi);
	ImGui::GetStyle() = ImGuiStyle();
	ImGui::StyleColorsDark();
	ImGui::GetStyle().ScaleAllSizes(static_cast<float>(scale));
	fonts::build(state().config.font_path, static_cast<float>(16.0 * scale));
}

void build_ui()
{
	const Providers& active = providers();
	const Choices now = choices();
	set_russian_in_force(resolve_russian(now.language, game_russian(), fonts::cyrillic()));
	if (now != state().saved && config().save_choices)
	{
		config().save_choices(now);
	}
	state().saved = now;

	const bool menu = visible();
	windows::join_notice(active.session, active.coop, now, !menu);
	if (!menu)
	{
		return;
	}
	state().menu_frames.fetch_add(1, std::memory_order_relaxed);
	windows::session_window(active.session, active.coop, active.bug_report);
	if (!config().dev_windows)
	{
		return;
	}

	ImGui::Begin("Dev");
	ImGui::Checkbox("Hooks", &g_show_hooks);
	ImGui::SameLine();
	ImGui::Checkbox("Network", &g_show_network);
	ImGui::SameLine();
	ImGui::Checkbox("Game", &g_show_game);
	ImGui::SameLine();
	ImGui::Checkbox("Replication", &g_show_replication);
	ImGui::SameLine();
	ImGui::Checkbox("Avatars", &g_show_avatars);
	ImGui::SameLine();
	ImGui::Checkbox("Battle", &g_show_battle);
	ImGui::SameLine();
	ImGui::Checkbox("Performance", &g_show_performance);
	ImGui::Text("%.1f FPS", static_cast<double>(ImGui::GetIO().Framerate));
	ImGui::End();

	if (g_show_hooks)
	{
		windows::hook_stats_window(&g_show_hooks, active.hooks);
	}
	if (g_show_network)
	{
		windows::network_window(&g_show_network, active.session);
	}
	if (g_show_game)
	{
		windows::game_window(&g_show_game, active.coop);
	}
	if (g_show_replication)
	{
		windows::replication_window(&g_show_replication, active.coop, active.session);
	}
	if (g_show_avatars)
	{
		windows::avatars_window(&g_show_avatars, active.coop);
	}
	if (g_show_battle)
	{
		windows::battle_window(&g_show_battle, active.coop, active.session);
	}
	if (g_show_performance)
	{
		windows::performance_window(&g_show_performance, active.session, active.coop);
	}
}

} // namespace internal

std::expected<void, std::string> install(const Config& config, const Providers& providers)
{
	// Rich presence follows the choice without the overlay too
	state().rich_presence.store(config.choices.rich_presence, std::memory_order_release);
	if (!config.enabled)
	{
		core::log::info("ui: disabled by config");
		return {};
	}
	state().config = config;
	state().providers = providers;
	state().visible.store(config.open_on_start, std::memory_order_release);
	state().language.store(config.choices.language, std::memory_order_release);
	state().size.store(config.choices.size, std::memory_order_release);
	state().menu_key.store(config.choices.menu_key, std::memory_order_release);
	state().accept_key.store(config.choices.accept_key, std::memory_order_release);
	state().saved = config.choices;

	core::log::info("ui: overlay install");
	if (auto installed = renderer::install(); !installed)
	{
		return std::unexpected(std::move(installed.error()));
	}
	return {};
}

void shutdown()
{
	renderer::shutdown();
}

std::uint64_t menu_frames() noexcept
{
	return state().menu_frames.load(std::memory_order_relaxed);
}

std::optional<Presence> presence(
	const net::SessionView& session, const game::CoopView* coop, const game::BattleView* battle, std::int64_t start)
{
	return ui::presence(PresenceInput{ .session = &session,
		.coop = coop,
		.battle = battle,
		.enabled = state().rich_presence.load(std::memory_order_acquire),
		.start = start });
}

PauseEntry pause_menu_entry(const net::Session& session)
{
	return pause_entry(*session.view());
}

PauseEntry::Action press_pause_menu_entry(net::Session& session)
{
	const PauseEntry entry = pause_menu_entry(session);
	if (!entry.enabled)
	{
		return PauseEntry::Action::none;
	}
	switch (entry.action)
	{
		case PauseEntry::Action::none:
			break;
		case PauseEntry::Action::host_steam:
			session.host_steam();
			break;
		case PauseEntry::Action::host_ip:
			session.host(state().host_port.load(std::memory_order_relaxed));
			// The address friends join by is shown there alone
			state().session_focus.store(true, std::memory_order_release);
			internal::set_visible(true);
			break;
		case PauseEntry::Action::invite:
			session.invite_friends();
			internal::set_visible(false);
			break;
	}
	return entry.action;
}

void set_game_language(std::string_view tag) noexcept
{
	state().game_russian.store(is_russian_tag(tag), std::memory_order_release);
}

} // namespace e33::ui
