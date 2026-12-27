// The proxy is tested as the game would meet it: copied next to an executable, which then runs
#include "built_files.hpp"
#include "temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

using e33::tests::TempDir;

extern "C" decltype(VerInstallFileA) e33_forward_VerInstallFileA;
extern "C" decltype(VerInstallFileW) e33_forward_VerInstallFileW;
extern "C" decltype(GetFileVersionInfoSizeW) e33_forward_GetFileVersionInfoSizeW;

namespace
{

namespace fs = std::filesystem;

int load_attempts = 0;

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

HMODULE load_version_library(LPCWSTR path)
{
	if (++load_attempts <= 2)
	{
		SetLastError(ERROR_MOD_NOT_FOUND);
		return nullptr;
	}
	return LoadLibraryW(path);
}

TEST_CASE("The proxy reports failed installs and retries loading the system DLL", "[proxy]")
{
	char temporary[MAX_PATH]{};
	wchar_t wide_temporary[MAX_PATH]{};
	UINT length = MAX_PATH;
	const DWORD ansi = e33_forward_VerInstallFileA(0, "missing", "target", ".", ".", ".", temporary, &length);
	const DWORD ansi_error = GetLastError();
	length = MAX_PATH;
	const DWORD wide = e33_forward_VerInstallFileW(0, L"missing", L"target", L".", L".", L".", wide_temporary, &length);
	const DWORD wide_error = GetLastError();
	CHECK(ansi == VIF_CANNOTREADSRC);
	CHECK(wide == VIF_CANNOTREADSRC);
	CHECK(ansi_error == ERROR_PROC_NOT_FOUND);
	CHECK(wide_error == ERROR_PROC_NOT_FOUND);

	wchar_t system_directory[MAX_PATH];
	REQUIRE(GetSystemDirectoryW(system_directory, MAX_PATH) > 0);
	const auto kernel32 = fs::path(system_directory) / L"kernel32.dll";
	DWORD handle = 0;
	CHECK(e33_forward_GetFileVersionInfoSizeW(kernel32.c_str(), &handle) > 0);
	CHECK(e33_forward_GetFileVersionInfoSizeW(kernel32.c_str(), &handle) > 0);
	CHECK(load_attempts == 3);
}

TEST_CASE("The proxy forwards version.dll calls and loads the mod before main", "[proxy]")
{
	TempDir dir;
	const Run run = run_fake_game(dir.path(), L"SandFall-Win64-Shipping.exe", true, L"true");

	REQUIRE(run.exit_code == 0);
	CHECK(run.report.at("proxy_loaded") == "1");
	CHECK(run.report.at("system_version_loaded") == "1");
	CHECK(run.report.at("version_call_works") == "1");
	CHECK(run.report.at("version_query_works") == "1");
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
	CHECK(run.report.at("version_query_works") == "1");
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

TEST_CASE("The proxy exports all version.dll functions without PE forwarders", "[proxy]")
{
	constexpr std::array expected{
		"GetFileVersionInfoA",
		"GetFileVersionInfoByHandle",
		"GetFileVersionInfoExA",
		"GetFileVersionInfoExW",
		"GetFileVersionInfoSizeA",
		"GetFileVersionInfoSizeExA",
		"GetFileVersionInfoSizeExW",
		"GetFileVersionInfoSizeW",
		"GetFileVersionInfoW",
		"VerFindFileA",
		"VerFindFileW",
		"VerInstallFileA",
		"VerInstallFileW",
		"VerLanguageNameA",
		"VerLanguageNameW",
		"VerQueryValueA",
		"VerQueryValueW",
	};

	const HMODULE module = LoadLibraryExW(e33::tests::proxy_path, nullptr, DONT_RESOLVE_DLL_REFERENCES);
	REQUIRE(module != nullptr);

	const auto* base = reinterpret_cast<const std::uint8_t*>(module);
	const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
	const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
	const IMAGE_DATA_DIRECTORY export_dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
	REQUIRE(export_dir.VirtualAddress != 0);
	REQUIRE(export_dir.Size != 0);

	const auto* exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + export_dir.VirtualAddress);
	const auto* functions = reinterpret_cast<const DWORD*>(base + exports->AddressOfFunctions);
	const auto* names = reinterpret_cast<const DWORD*>(base + exports->AddressOfNames);
	const auto* ordinals = reinterpret_cast<const WORD*>(base + exports->AddressOfNameOrdinals);

	std::map<std::string, DWORD> by_name;
	for (DWORD i = 0; i < exports->NumberOfNames; ++i)
	{
		const char* name = reinterpret_cast<const char*>(base + names[i]);
		by_name[name] = functions[ordinals[i]];
	}

	CHECK(by_name.size() == expected.size());
	for (const char* name : expected)
	{
		REQUIRE(by_name.contains(name));
		const DWORD rva = by_name.at(name);
		const bool is_forwarder = rva >= export_dir.VirtualAddress && rva < export_dir.VirtualAddress + export_dir.Size;
		CHECK_FALSE(is_forwarder);
	}

	FreeLibrary(module);
}
