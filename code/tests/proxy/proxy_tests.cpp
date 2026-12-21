// The proxy is tested as the game would meet it: copied next to an executable, which then runs
#include "built_files.hpp"
#include "temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <string>

using e33::tests::TempDir;

namespace
{

namespace fs = std::filesystem;

struct Run
{
	DWORD exit_code = 0;
	std::map<std::string, std::string> report;
};

// Copies the proxy, the fake game and (optionally) the fake mod into `directory` and runs the game
Run run_fake_game(const fs::path& directory, const wchar_t* exe_name, bool with_mod, const wchar_t* init_result)
{
	fs::copy_file(e33::tests::fake_game_path, directory / exe_name);
	fs::copy_file(e33::tests::proxy_path, directory / L"version.dll");
	if (with_mod)
	{
		fs::create_directories(directory / L"E33AyoOnline");
		fs::copy_file(e33::tests::fake_mod_path, directory / L"E33AyoOnline" / L"E33AyoOnline.dll");
	}

	SetEnvironmentVariableW(L"E33_FAKE_INIT_RESULT", init_result);
	std::wstring command = L"\"" + (directory / exe_name).wstring() + L"\"";
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION process{};
	REQUIRE(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
		directory.c_str(), &startup, &process));
	SetEnvironmentVariableW(L"E33_FAKE_INIT_RESULT", nullptr);

	REQUIRE(WaitForSingleObject(process.hProcess, 60'000) == WAIT_OBJECT_0);
	Run run;
	GetExitCodeProcess(process.hProcess, &run.exit_code);
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);

	std::ifstream stream(directory / "report.txt");
	for (std::string line; std::getline(stream, line);)
	{
		const auto equals = line.find('=');
		if (equals != std::string::npos)
		{
			run.report[line.substr(0, equals)] = line.substr(equals + 1);
		}
	}
	return run;
}

} // namespace

TEST_CASE("The proxy forwards version.dll calls and loads the mod before main", "[proxy]")
{
	TempDir dir;
	const Run run = run_fake_game(dir.path(), L"SandFall-Win64-Shipping.exe", true, L"true");

	REQUIRE(run.exit_code == 0);
	CHECK(run.report.at("proxy_loaded") == "1");
	CHECK(run.report.at("system_version_loaded") == "1");
	CHECK(run.report.at("version_call_works") == "1");
	CHECK(run.report.at("marker_at_main") == "1");
	CHECK(run.report.at("mod_loaded") == "1");
}

TEST_CASE("The mod is unloaded when it refuses to start", "[proxy]")
{
	TempDir dir;
	const Run run = run_fake_game(dir.path(), L"SandFall-Win64-Shipping.exe", true, L"false");

	REQUIRE(run.exit_code == 0);
	CHECK(run.report.at("marker_at_main") == "1");
	CHECK(run.report.at("mod_loaded") == "0");
	CHECK(run.report.at("version_call_works") == "1");
}

TEST_CASE("The game starts normally when the mod is not installed", "[proxy]")
{
	TempDir dir;
	const Run run = run_fake_game(dir.path(), L"SandFall-Win64-Shipping.exe", false, L"true");

	REQUIRE(run.exit_code == 0);
	CHECK(run.report.at("marker_at_main") == "0");
	CHECK(run.report.at("mod_loaded") == "0");
	CHECK(run.report.at("version_call_works") == "1");
}

TEST_CASE("In any other process the proxy only forwards", "[proxy]")
{
	TempDir dir;
	// The mod is present, but this is not the game
	const Run run = run_fake_game(dir.path(), L"Launcher.exe", true, L"true");

	REQUIRE(run.exit_code == 0);
	CHECK(run.report.at("proxy_loaded") == "1");
	CHECK(run.report.at("system_version_loaded") == "1");
	CHECK(run.report.at("version_call_works") == "1");
	CHECK(run.report.at("marker_at_main") == "0");
	CHECK(run.report.at("mod_loaded") == "0");
}

TEST_CASE("The game exe name is matched without regard to case", "[proxy]")
{
	TempDir dir;
	const Run run = run_fake_game(dir.path(), L"SANDFALL-WIN64-SHIPPING.EXE", true, L"true");

	REQUIRE(run.exit_code == 0);
	CHECK(run.report.at("marker_at_main") == "1");
}
