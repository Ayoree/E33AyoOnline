// The real proxy and the real mod in a stand-in game. The UE signatures do not match the stand-in, so the UE
// layer cannot start and initialization ends on its failure path. What is checked here is the mod's startup
// plumbing up to that point: log, config, crash handler, build check, signature scan, and a graceful failure
// that still lets the game run. The message box of the failure path is suppressed by E33_SUPPRESS_UI.
#include "built_files.hpp"
#include "temp_dir.hpp"

#include <e33/core/version.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <windows.h>

#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using Catch::Matchers::ContainsSubstring;
using e33::tests::TempDir;

namespace
{

namespace fs = std::filesystem;

struct Installation
{
	explicit Installation(const fs::path& root) : root(root), mod_directory(root / L"E33AyoOnline")
	{
		fs::copy_file(e33::tests::fake_game_path, root / L"SandFall-Win64-Shipping.exe");
		fs::copy_file(e33::tests::proxy_path, root / L"version.dll");
		fs::create_directories(mod_directory);
		fs::copy_file(e33::tests::mod_path, mod_directory / L"E33AyoOnline.dll");
	}

	void write_config(std::string_view text) const
	{
		std::ofstream(mod_directory / L"Config.toml", std::ios::binary) << text;
	}

	[[nodiscard]] std::string log() const
	{
		const auto logs = files("logs", ".log");
		REQUIRE(logs.size() == 1);
		std::ifstream stream(logs[0], std::ios::binary);
		return { std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };
	}

	[[nodiscard]] std::vector<fs::path> files(const char* folder, std::string_view extension) const
	{
		std::vector<fs::path> found;
		std::error_code error;
		for (const auto& entry : fs::directory_iterator(mod_directory / folder, error))
		{
			if (entry.path().extension() == extension)
			{
				found.push_back(entry.path());
			}
		}
		return found;
	}

	fs::path root;
	fs::path mod_directory;
};

DWORD run_game(const Installation& installation)
{
	// A crash must end the process, not raise the error dialog of Windows; and the mod must not pop a message box
	const UINT old_mode = SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
	SetEnvironmentVariableW(L"E33_SUPPRESS_UI", L"1");

	std::wstring command = L"\"" + (installation.root / L"SandFall-Win64-Shipping.exe").wstring() + L"\"";
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION process{};
	const BOOL created = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
		installation.root.c_str(), &startup, &process);
	SetErrorMode(old_mode);
	REQUIRE(created);

	REQUIRE(WaitForSingleObject(process.hProcess, 120'000) == WAIT_OBJECT_0);
	DWORD exit_code = 0;
	GetExitCodeProcess(process.hProcess, &exit_code);
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
	return exit_code;
}

} // namespace

TEST_CASE("The mod logs its startup steps, then fails gracefully without the game's UE", "[mod]")
{
	TempDir dir;
	const Installation installation(dir.path());

	// The UE layer cannot resolve its required signatures in the stand-in, so init fails and the mod unloads;
	// the game still runs and exits normally.
	CHECK(run_game(installation) == 0);

	const std::string log = installation.log();
	CHECK_THAT(log, ContainsSubstring(std::format("E33AyoOnline {} (", e33::core::mod_version())));
	CHECK_THAT(log, ContainsSubstring("config: defaults, no Config.toml"));
	CHECK_THAT(log, ContainsSubstring("init: crash handler"));
	CHECK_THAT(log, ContainsSubstring("init: build"));
	CHECK_THAT(log, ContainsSubstring("unknown game build"));
	CHECK_THAT(log, ContainsSubstring("init: signatures"));
	CHECK_THAT(log, ContainsSubstring("sig ue.object_array (required): not found"));
	CHECK_THAT(log, ContainsSubstring("init failed: a signature the mod cannot work without was not found"));
	CHECK_THAT(log, !ContainsSubstring("init: done"));
}

TEST_CASE("The steps of the log come in the order of the startup", "[mod]")
{
	TempDir dir;
	const Installation installation(dir.path());
	REQUIRE(run_game(installation) == 0);

	const std::string log = installation.log();
	std::size_t position = 0;
	for (const char* step : { "init: crash handler", "init: build", "init: signatures", "init failed" })
	{
		const std::size_t found = log.find(step, position);
		REQUIRE(found != std::string::npos);
		position = found;
	}
}

TEST_CASE("Settings come from the config file and its mistakes are reported", "[mod]")
{
	TempDir dir;
	const Installation installation(dir.path());
	installation.write_config("[log]\nlevel = \"warn\"\nkeep_files = \"many\"\nlevell = 1\n");

	CHECK(run_game(installation) == 0);

	const std::string log = installation.log();
	CHECK_THAT(log, ContainsSubstring("config: Config.toml: log.keep_files: expected an integer"));
	CHECK_THAT(log, ContainsSubstring("config: Config.toml: unknown key log.levell"));
	// level = "warn": the progress messages at info are not written, the warnings are
	CHECK_THAT(log, !ContainsSubstring("init: build"));
	CHECK_THAT(log, ContainsSubstring("[warn]"));
}

TEST_CASE("The host's port is no longer a config key: a leftover one is reported as unknown", "[mod]")
{
	TempDir dir;
	const Installation installation(dir.path());
	installation.write_config("[net]\nport = 40000\nmax_players = 2\n");

	CHECK(run_game(installation) == 0);

	const std::string log = installation.log();
	CHECK_THAT(log, ContainsSubstring("config: Config.toml: unknown key net.port"));
	CHECK_THAT(log, !ContainsSubstring("unknown key net.max_players"));
}

TEST_CASE("A config that does not parse leaves the defaults", "[mod]")
{
	TempDir dir;
	const Installation installation(dir.path());
	installation.write_config("[log\n");

	CHECK(run_game(installation) == 0);
	const std::string log = installation.log();
	CHECK_THAT(log, ContainsSubstring("Config.toml:1:"));
	// The defaults carry init as far as the UE layer, which then fails in the stand-in
	CHECK_THAT(log, ContainsSubstring("init: signatures"));
}

TEST_CASE("Old logs are rotated at startup", "[mod]")
{
	TempDir dir;
	const Installation installation(dir.path());
	installation.write_config("[log]\nkeep_files = 2\n");
	fs::create_directories(installation.mod_directory / "logs");
	for (int i = 1; i <= 4; ++i)
	{
		std::ofstream(installation.mod_directory / "logs" / std::format("E33AyoOnline-2000010{}-000000-1.log", i))
			<< "old";
	}

	CHECK(run_game(installation) == 0);
	CHECK(installation.files("logs", ".log").size() == 2);
}

#ifdef _DEBUG

TEST_CASE("A Debug build names its build's journal at startup and writes it only from the game's ticks", "[mod]")
{
	TempDir dir;
	const Installation installation(dir.path());
	REQUIRE(run_game(installation) == 0);

	const std::string log = installation.log();
	CHECK_THAT(log, ContainsSubstring("names: journal "));
	CHECK(log.find("names: journal ") < log.find("init: signatures"));
	CHECK(installation.files("debug", ".txt").empty());
}

#else

TEST_CASE("A Release build keeps no name journal", "[mod]")
{
	TempDir dir;
	const Installation installation(dir.path());
	REQUIRE(run_game(installation) == 0);
	CHECK_THAT(installation.log(), !ContainsSubstring("names: "));
}

#endif // _DEBUG
