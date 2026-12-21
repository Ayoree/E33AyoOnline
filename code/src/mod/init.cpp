// E33Init: what the mod does before the game's first instruction, in the order that keeps the most working
// if a step fails.
#include "bug_report.hpp"
#include "build_check.hpp"
#include "builds.hpp"
#include "language.hpp"
#include "names.hpp"
#include "network.hpp"
#include "overlay.hpp"
#include "pause_menu.hpp"
#include "perf.hpp"
#include "player_file.hpp"
#include "presence.hpp"
#include "settings.hpp"

#include <e33/core/build.hpp>
#include <e33/core/config.hpp>
#include <e33/core/crash.hpp>
#include <e33/core/hook.hpp>
#include <e33/core/log.hpp>
#include <e33/core/pe.hpp>
#include <e33/core/sig.hpp>
#include <e33/core/text.hpp>
#include <e33/core/version.hpp>
#include <e33/game/coop.hpp>
#include <e33/net/session.hpp>
#include <e33/net/steam.hpp>
#include <e33/ue/crash.hpp>
#include <e33/ue/levels.hpp>
#include <e33/ue/maps.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/online_presence.hpp>
#include <e33/ue/runtime.hpp>
#include <e33/ue/save_games.hpp>
#include <e33/ue/sentry.hpp>
#include <e33/ue/signatures.hpp>
#include <e33/ui/overlay.hpp>

#include <windows.h>

#include <chrono>
#include <exception>
#include <filesystem>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace
{

namespace fs = std::filesystem;
using namespace e33;

constexpr wchar_t message_box_title[] = L"E33AyoOnline";

#ifdef _DEBUG
constexpr const char* build_configuration = "Debug";
#else
constexpr const char* build_configuration = "Release";
#endif // _DEBUG

// Anything that must stop the mod ends in the same place: the failure path in E33Init
struct InitFailure : std::runtime_error
{
	using std::runtime_error::runtime_error;
};

fs::path module_path(HMODULE module)
{
	wchar_t path[MAX_PATH];
	const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
	return length > 0 && length < MAX_PATH ? fs::path(path) : fs::path();
}

fs::path mod_directory()
{
	HMODULE module = nullptr;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		reinterpret_cast<LPCWSTR>(&mod_directory), &module);
	return module_path(module).parent_path();
}

// The engine loads its own copy of dbghelp by path, so the mod uses the same file. If it is not where the
// engine keeps it, the system one does the same job.
fs::path dbghelp_path(const fs::path& exe)
{
	const fs::path engine = exe.parent_path() / L"../../../Engine/Binaries/ThirdParty/DbgHelp/dbghelp.dll";
	std::error_code error;
	if (fs::exists(engine, error))
	{
		return fs::weakly_canonical(engine, error);
	}
	wchar_t system_directory[MAX_PATH];
	GetSystemDirectoryW(system_directory, MAX_PATH);
	return fs::path(system_directory) / L"dbghelp.dll";
}

// The mod suppresses its message boxes when this is set, so automated runs do not block on a dialog.
bool ui_suppressed()
{
	return GetEnvironmentVariableW(L"E33_SUPPRESS_UI", nullptr, 0) != 0;
}

// Not the mod's fault, but nothing after this point can work. Undoes what was done and tells the player.
void fail(const std::string& reason, const std::optional<fs::path>& log_path)
{
	core::log::error("init failed: {}", reason);
	core::hook::remove_all();
	core::crash::uninstall();
	core::log::close();

	std::string text = std::format("E33AyoOnline could not start: {}\n\nThe game will run without the mod.", reason);
	if (log_path)
	{
		text += std::format("\n\nLog: {}", core::text::to_utf8(*log_path));
	}
	if (!ui_suppressed())
	{
		MessageBoxW(nullptr, core::text::to_wide(text).c_str(), message_box_title,
			MB_OK | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND);
	}
}

void install_hooks(const core::sig::Report& report, const core::pe::Image& image)
{
	core::log::info("init: hooks");
	if (const auto installed = ue::crash::install_hook(report, image); !installed)
	{
		core::log::warn("{}", installed.error());
	}

	if (const auto disabled = ue::sentry::disable(report, image); !disabled)
	{
		core::log::warn("{}", disabled.error());
	}

	// The UE layer resolves the rest of its hooks and starts on the first game-thread tick. A failure here is
	// fatal: these signatures are required.
	if (const auto installed = ue::runtime::install(report, image); !installed)
	{
		throw InitFailure("UE layer: " + installed.error());
	}
	if (const auto installed = ue::objects::install_collector(report, image); !installed)
	{
		core::log::warn(
			"objects: {}; an object a collection has marked for its purge still reads as alive", installed.error());
	}
	// Before the game's first save-system call: the hooks learn the save folder from it
	if (const auto installed = ue::save_games::install(report, image); !installed)
	{
		core::log::warn("saves: {}; joining a game is off", installed.error());
	}
	if (const auto installed = ue::levels::install(report, image); !installed)
	{
		core::log::warn("levels: {}; placed objects get no network IDs", installed.error());
	}
	if (const auto installed = ue::maps::install(report, image); !installed)
	{
		core::log::warn("maps: {}; the mod cannot add to the game's maps", installed.error());
	}
	if (const auto installed = ue::online_presence::install(report, image, &net::steam::rich_presence_overwritten);
		!installed)
	{
		core::log::warn("presence: {}; a rich presence the game writes itself hides the mod's on Steam until its next "
						"change",
			installed.error());
	}
}

// Fills `log_path` as soon as the log is open, so that the failure path can point to it
bool run(std::optional<fs::path>& log_path)
{
	const auto started = std::chrono::steady_clock::now();
	const fs::path directory = mod_directory();
	const fs::path exe = module_path(nullptr);

	core::config::Config config;
	const auto source = config.load(directory / L"Config.toml");
	const mod::Settings settings = mod::read_settings(config);

	const auto opened = core::log::open({
		.directory = directory / L"logs",
		.level = settings.log_level,
		.console = settings.log_console,
		.keep_files = settings.log_keep_files,
	});
	if (opened)
	{
		log_path = *opened;
	}
	else
	{
		OutputDebugStringA(std::format("E33AyoOnline: {}\n", opened.error()).c_str());
	}

	core::log::info(
		"E33AyoOnline {} ({}), process {}", core::mod_version(), build_configuration, GetCurrentProcessId());
	core::log::info("exe: {}", core::text::to_utf8(exe));
	core::log::info("command line: {}", core::text::to_utf8(GetCommandLineW()));
	core::log::info(
		"config: {}", source == core::config::Config::Source::file ? "Config.toml" : "defaults, no Config.toml");
	for (const std::string& warning : config.warnings())
	{
		core::log::warn("config: {}", warning);
	}

	core::log::info("init: crash handler");
	const auto crash_installed = core::crash::install({
		.directory = directory / L"crashes",
		.stem = core::log::stem(),
		.keep_files = settings.crash_keep_files,
		.dbghelp = dbghelp_path(exe),
	});
	if (!crash_installed)
	{
		core::log::warn("crash handler is off: {}", crash_installed.error());
	}

	core::log::info("init: build");
	const auto image = core::pe::Image::from_loaded_module(GetModuleHandleW(nullptr));
	if (!image)
	{
		throw InitFailure(std::format("cannot read the game executable: {}", core::pe::describe(image.error())));
	}
	const auto build = core::read_build_id(*image);
	const core::KnownBuild* const known = build ? core::find_known_build(mod::known_builds(), *build) : nullptr;
	if (!build)
	{
		core::log::warn("the game executable has no CodeView record, the build cannot be identified");
	}
	else if (known != nullptr)
	{
		core::log::info("game build: {} (Steam build {})", *build, known->steam_build_id);
	}
	else
	{
		core::log::warn("unknown game build: {}, time stamp 0x{:08X}, image size 0x{:X}; going on anyway", *build,
			image->time_date_stamp(), image->size());
		for (const core::KnownBuild& known_build : mod::known_builds())
		{
			core::log::warn("known: {} (Steam build {})", known_build.id, known_build.steam_build_id);
		}
	}
	const mod::names::Recorder* journal = nullptr;
#ifdef _DEBUG
	if (build)
	{
		journal = &mod::names::start(directory / L"debug", *build, known);
	}
#endif // _DEBUG

	core::log::info("init: signatures");
	const core::sig::Report report = core::sig::scan(*image, ue::signatures());
	core::sig::log_report(report);
	if (!report.complete())
	{
		throw InitFailure("a signature the mod cannot work without was not found");
	}

	install_hooks(report, *image);

	// Networking and the overlay are not essential: a failure only means no co-op or no UI, so they go in after the
	// UE layer is up. The session comes first: the overlay's session window drives it.
	net::Session* const session
		= mod::install_network(settings, build ? std::format("{}", *build) : std::string("none"), *image);
	const mod::PlayerFile player = mod::load_player_file(directory / L"Player.toml");
	game::Coop* coop = nullptr;
	if (session != nullptr)
	{
		session->set_player_name(player.name);
		// Lives as long as the session: the process
		coop = game::Coop::create(*session, directory).release();
	}
	if (build)
	{
		mod::build_check::install({
			.directory = directory / L"debug",
			.mod = std::format("{} ({})", core::mod_version(), build_configuration),
			.build = *build,
			.known = known,
			.known_builds = mod::known_builds(),
			.signatures = report,
			.in_session =
				[session]
			{
				const net::Status status = session != nullptr ? session->view()->status : net::Status::idle;
				return status != net::Status::idle && status != net::Status::ended;
			},
			.journal = journal,
		});
	}
	mod::bug_report::install({
		.directory = directory,
		.log = log_path.value_or(fs::path()),
		.mod = std::format("{} ({})", core::mod_version(), build_configuration),
		.build = build ? mod::build_check::describe(mod::names::identity(*build), mod::known_builds())
					   : std::string("not known: the executable has no CodeView record"),
		.session = session,
		.coop = coop,
	});
	mod::install_overlay(settings, player, directory, session, coop, known != nullptr);
	if (settings.ui.enabled)
	{
		mod::language::install();
	}
	if (coop != nullptr)
	{
		mod::perf::install(*session, *coop, ui::menu_frames);
		mod::presence::install(*session, *coop);
		mod::install_pause_menu(*session);
		coop->set_game_over_texts(
			[]
			{
				ui::GameOverTexts texts = ui::game_over_texts();
				return game::GameOverTexts{ std::move(texts.question), std::move(texts.yes), std::move(texts.no) };
			});
	}

	const auto elapsed
		= std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
	core::log::info("init: done in {} ms", elapsed.count());
	return true;
}

} // namespace

extern "C" __declspec(dllexport) bool E33Init() noexcept
{
	std::optional<fs::path> log_path;
	try
	{
		return run(log_path);
	}
	catch (const std::exception& exception)
	{
		fail(exception.what(), log_path);
	}
	catch (...)
	{
		fail("unknown exception", log_path);
	}
	return false;
}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID reserved)
{
	// The process is exiting: the log's writer was ended with every other thread
	if (reason == DLL_PROCESS_DETACH && reserved != nullptr)
	{
		core::log::end_of_process();
	}
	return TRUE;
}
