#include <e33/core/crash.hpp>

#include "temp_dir.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <windows.h>

#include <dbghelp.h>

#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using Catch::Matchers::ContainsSubstring;
using e33::tests::TempDir;

namespace
{

struct RunResult
{
	DWORD exit_code;
	bool timed_out;
};

RunResult run_helper(std::wstring_view mode, const std::filesystem::path& directory)
{
	wchar_t self[MAX_PATH];
	GetModuleFileNameW(nullptr, self, MAX_PATH);
	const std::filesystem::path helper = std::filesystem::path(self).parent_path() / L"e33_crash_helper.exe";

	std::wstring command
		= L"\"" + helper.wstring() + L"\" " + std::wstring(mode) + L" \"" + directory.wstring() + L"\"";
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION process{};
	REQUIRE(CreateProcessW(
		nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process));

	const bool timed_out = WaitForSingleObject(process.hProcess, 120'000) != WAIT_OBJECT_0;
	if (timed_out)
	{
		TerminateProcess(process.hProcess, 0xDEAD);
	}
	DWORD exit_code = 0;
	GetExitCodeProcess(process.hProcess, &exit_code);
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
	return { exit_code, timed_out };
}

std::vector<std::filesystem::path> files_with_extension(
	const std::filesystem::path& directory, std::string_view extension)
{
	std::vector<std::filesystem::path> files;
	std::error_code error;
	for (const auto& entry : std::filesystem::directory_iterator(directory, error))
	{
		if (entry.path().extension() == extension)
		{
			files.push_back(entry.path());
		}
	}
	return files;
}

std::string read_file(const std::filesystem::path& path)
{
	std::ifstream stream(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };
}

// The helper's "queued line <i>" count
constexpr int helper_queued_lines = 20'000;

// How many of "queued line 0" to "queued line <count - 1>" the log lacks
int lines_missing(const std::string& log, int count)
{
	std::vector<bool> seen(static_cast<std::size_t>(count));
	std::istringstream stream(log);
	std::string line;
	constexpr std::string_view marker = "queued line ";
	while (std::getline(stream, line))
	{
		const auto at = line.find(marker);
		if (at != std::string::npos)
		{
			const int index = std::stoi(line.substr(at + marker.size()));
			if (index >= 0 && index < count)
			{
				seen[static_cast<std::size_t>(index)] = true;
			}
		}
	}
	return static_cast<int>(std::ranges::count(seen, false));
}

// The exception code the dump says the process died of, or 0 if the dump has no exception stream
DWORD exception_code_in(const std::filesystem::path& dump)
{
	HANDLE file = CreateFileW(dump.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	REQUIRE(file != INVALID_HANDLE_VALUE);
	HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
	REQUIRE(mapping != nullptr);
	void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
	REQUIRE(view != nullptr);

	DWORD code = 0;
	PMINIDUMP_DIRECTORY directory = nullptr;
	void* stream = nullptr;
	ULONG size = 0;
	if (MiniDumpReadDumpStream(view, ExceptionStream, &directory, &stream, &size)
		&& size >= sizeof(MINIDUMP_EXCEPTION_STREAM))
	{
		code = static_cast<MINIDUMP_EXCEPTION_STREAM*>(stream)->ExceptionRecord.ExceptionCode;
	}

	UnmapViewOfFile(view);
	CloseHandle(mapping);
	CloseHandle(file);
	return code;
}

void check_crash(std::wstring_view mode, DWORD expected_code, std::string_view expected_name)
{
	TempDir dir;
	const RunResult result = run_helper(mode, dir.path());
	const auto logs = files_with_extension(dir.path(), ".log");
	const auto dumps = files_with_extension(dir.path() / "crashes", ".dmp");
	const std::string log = logs.size() == 1 ? read_file(logs[0]) : std::string{};
	INFO(std::format("Helper exit code 0x{:08X}, {} dumps, {} logs", result.exit_code, dumps.size(), logs.size()));
	INFO("Crash log:\n" << log);

	REQUIRE_FALSE(result.timed_out);
	CHECK(result.exit_code == expected_code);

	REQUIRE(dumps.size() == 1);
	CHECK(exception_code_in(dumps[0]) == expected_code);

	REQUIRE(logs.size() == 1);
	CHECK(dumps[0].stem() == logs[0].stem());

	CHECK_THAT(log, ContainsSubstring(std::format("crash: 0x{:08X} ({})", expected_code, expected_name)));
	CHECK_THAT(log, ContainsSubstring("e33_crash_helper.exe+0x"));
	CHECK_THAT(log, ContainsSubstring("crash: dump written to"));
}

} // namespace

TEST_CASE("An access violation in the main thread leaves a dump and a log record", "[core][crash]")
{
	check_crash(L"av_main", EXCEPTION_ACCESS_VIOLATION, "access violation");
}

TEST_CASE("An access violation in another thread leaves a dump and a log record", "[core][crash]")
{
	check_crash(L"av_thread", EXCEPTION_ACCESS_VIOLATION, "access violation");
}

TEST_CASE("A stack overflow still leaves a dump", "[core][crash]")
{
	check_crash(L"stack_overflow", EXCEPTION_STACK_OVERFLOW, "stack overflow");
}

TEST_CASE("Installing the crash handler reserves stack space for the exception filter", "[core][crash]")
{
	TempDir dir;
	REQUIRE(e33::core::crash::install({
		.directory = dir.path() / "crashes",
		.stem = "E33AyoOnline-test",
		.dbghelp = L"dbghelp.dll",
	}));
	ULONG bytes = 0;
	const BOOL queried = SetThreadStackGuarantee(&bytes);
	e33::core::crash::uninstall();
	REQUIRE(queried);
	CHECK(bytes >= 64 * 1024);
}

TEST_CASE("An uninstalled handler leaves no dump and no trace", "[core][crash]")
{
	TempDir dir;
	const RunResult result = run_helper(L"no_crash", dir.path());

	REQUIRE_FALSE(result.timed_out);
	CHECK(result.exit_code == 0);
	CHECK(files_with_extension(dir.path() / "crashes", ".dmp").empty());
}

TEST_CASE("A crash's line follows every line the log's writer had not written yet", "[core][crash]")
{
	TempDir dir;
	const RunResult result = run_helper(L"lines_then_crash", dir.path());
	REQUIRE_FALSE(result.timed_out);
	CHECK(result.exit_code == EXCEPTION_ACCESS_VIOLATION);

	const auto logs = files_with_extension(dir.path(), ".log");
	REQUIRE(logs.size() == 1);
	const std::string log = read_file(logs[0]);
	const auto last = log.find(std::format("queued line {}\n", helper_queued_lines - 1));
	const auto crash = log.find("crash: 0xC0000005");
	REQUIRE(last != std::string::npos);
	REQUIRE(crash != std::string::npos);
	CHECK(last < crash);
	CHECK(lines_missing(log, helper_queued_lines) == 0);
}

TEST_CASE("Lines still queued when the process exits are written", "[core][crash]")
{
	TempDir dir;
	const RunResult result = run_helper(L"lines_then_exit", dir.path());
	REQUIRE_FALSE(result.timed_out);
	CHECK(result.exit_code == 0);

	const auto logs = files_with_extension(dir.path(), ".log");
	REQUIRE(logs.size() == 1);
	CHECK(lines_missing(read_file(logs[0]), helper_queued_lines) == 0);
}

TEST_CASE("Old dumps are rotated when the handler is installed", "[core][crash]")
{
	TempDir dir;
	std::filesystem::create_directories(dir.path() / "crashes");
	for (int i = 1; i <= 5; ++i)
	{
		std::ofstream(dir.path() / "crashes" / std::format("E33AyoOnline-2000010{}-000000-1.dmp", i)) << "old";
	}

	// keep_files is 5 in the helper: four old dumps survive to leave room for this run's dump
	const RunResult result = run_helper(L"av_main", dir.path());
	REQUIRE_FALSE(result.timed_out);

	const auto dumps = files_with_extension(dir.path() / "crashes", ".dmp");
	CHECK(dumps.size() == 5);
	CHECK_FALSE(std::filesystem::exists(dir.path() / "crashes" / "E33AyoOnline-20000101-000000-1.dmp"));
}

TEST_CASE("The handler refuses to install twice", "[core][crash]")
{
	TempDir dir;
	const e33::core::crash::Settings settings{
		.directory = dir.path() / "crashes",
		.stem = "E33AyoOnline-test",
		.keep_files = 3,
		.dbghelp = L"dbghelp.dll",
	};

	REQUIRE(e33::core::crash::install(settings));
	CHECK_FALSE(e33::core::crash::install(settings));
	e33::core::crash::uninstall();
	// After uninstall it works again
	CHECK(e33::core::crash::install(settings));
	e33::core::crash::uninstall();
}

TEST_CASE("A dbghelp that cannot be loaded is reported", "[core][crash]")
{
	TempDir dir;
	const auto result = e33::core::crash::install({
		.directory = dir.path() / "crashes",
		.stem = "E33AyoOnline-test",
		.keep_files = 3,
		.dbghelp = dir.path() / "missing" / "dbghelp.dll",
	});

	REQUIRE_FALSE(result);
	CHECK_THAT(result.error(), ContainsSubstring("cannot load"));
}
