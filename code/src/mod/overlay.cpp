#include "overlay.hpp"

#include "bug_report.hpp"
#include "build_check.hpp"
#include "player_file.hpp"

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>
#include <e33/ue/hooks.hpp>
#include <e33/ui/overlay.hpp>

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace e33::mod
{

namespace
{

// Reports the UE hooks and their counters to the dev stats window.
struct HookStats : ui::HookStatsProvider
{
	std::vector<ui::HookStatsRow> rows() override
	{
		std::vector<ui::HookStatsRow> out;
		for (const ue::hooks::Stat& stat : ue::hooks::stats())
		{
			out.push_back(ui::HookStatsRow{ stat.path, stat.pre, stat.post, stat.skipped, stat.time, stat.id });
		}
		return out;
	}

	ui::BuildCheckView build_check() override
	{
		const build_check::View view = build_check::view();
		const build_check::Counts& counts = view.counts;
		return ui::BuildCheckView{
			.refused = view.refused,
			.running = view.running,
			.done = view.done,
			.reference = view.reference,
			.signatures = counts.signatures,
			.signatures_found = counts.signatures_found,
			.hooks = counts.hooks,
			.hooks_found = counts.hooks_found,
			.names = counts.names,
			.names_found = counts.names_found,
			.owners_loaded = counts.owners_loaded,
			.owners_not_loadable = counts.owners_not_loadable,
			.failed = counts.failed(),
			.report = view.report,
			.journal = view.journal,
			.journal_entries = view.journal_entries,
		};
	}

	void start_build_check() override
	{
		build_check::request();
	}
};

struct BugReport : ui::BugReportProvider
{
	ui::BugReportView bug_report() override
	{
		const bug_report::View view = bug_report::view();
		return ui::BugReportView{ view.saving, view.path.wstring(), view.error };
	}

	void save_bug_report() override
	{
		bug_report::request();
	}
};

} // namespace

void install_overlay(const Settings& settings, const PlayerFile& player, const std::filesystem::path& directory,
	net::Session* session, game::Coop* coop, bool known_build)
{
	static HookStats hooks;
	static BugReport report;

	ui::Config config;
	config.enabled = settings.ui.enabled;
	config.choices = player.choices;
	config.font_path = core::text::to_wide(settings.ui.font_path);
	config.ini_path = (directory / L"imgui.ini").wstring();
	config.open_on_start = settings.ui.open_on_start;
	config.dev_windows = settings.ui.dev_windows;
	config.known_build = known_build;
	// The file holds both: each change writes it whole, with the other part as last written
	const auto kept = std::make_shared<PlayerFile>(player);
	config.save_player_name = [kept, file = directory / L"Player.toml"](const std::string& name)
	{
		kept->name = name;
		save_player_file(file, *kept);
	};
	config.save_choices = [kept, file = directory / L"Player.toml"](const ui::Choices& choices)
	{
		kept->choices = choices;
		save_player_file(file, *kept);
	};

	const ui::Providers providers{ .hooks = &hooks, .session = session, .coop = coop, .bug_report = &report };
	if (auto installed = ui::install(config, providers); !installed)
	{
		core::log::warn("ui: {}", installed.error());
	}
}

} // namespace e33::mod
