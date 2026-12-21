#include <e33/ue/crash.hpp>

#include <windows.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstring>

using namespace e33;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::EndsWith;
using Catch::Matchers::StartsWith;

namespace
{

// The engine's FAssertInfo, as its reports pass it
struct ReportInfo
{
	const wchar_t* message;
	void* program_counter;
};

[[clang::noinline]] void reporting_function()
{}

EXCEPTION_RECORD report(DWORD code, const ReportInfo& info)
{
	EXCEPTION_RECORD record{};
	record.ExceptionCode = code;
	record.NumberParameters = 1;
	record.ExceptionInformation[0] = reinterpret_cast<ULONG_PTR>(&info);
	return record;
}

// Two committed pages, the second made unreadable
struct GuardedPages
{
	std::byte* base = nullptr;

	GuardedPages()
	{
		base = static_cast<std::byte*>(VirtualAlloc(nullptr, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
		REQUIRE(base != nullptr);
		DWORD old = 0;
		REQUIRE(VirtualProtect(base + 0x1000, 0x1000, PAGE_NOACCESS, &old));
	}

	~GuardedPages()
	{
		VirtualFree(base, 0, MEM_RELEASE);
	}
};

} // namespace

TEST_CASE("The engine's GPU crash report is named with where it came from and its message", "[ue][crash]")
{
	const ReportInfo info{ L"GPU Crash dump Triggered", reinterpret_cast<void*>(&reporting_function) };
	const auto line = ue::crash::describe_report(report(0x8000, info));
	REQUIRE(line);
	CHECK_THAT(*line, StartsWith("crash: the engine's GPU crash report from e33_ue_tests.exe+0x"));
	CHECK_THAT(*line, EndsWith(": \"GPU Crash dump Triggered\""));
}

TEST_CASE("The engine's fatal error report keeps its message on one line", "[ue][crash]")
{
	const ReportInfo info{ L"LowLevelFatalError [File:D3D12Util.cpp] [Line: 1077] \r\nPresent failed \n at "
						   L"StreamlineD3D12RHI.cpp:438 \n with error DXGI_ERROR_INVALID_CALL\r\n",
		nullptr };
	const auto line = ue::crash::describe_report(report(0x4000, info));
	REQUIRE(line);
	CHECK(*line
		  == "crash: the engine's fatal error report: \"LowLevelFatalError [File:D3D12Util.cpp] [Line: 1077] Present "
			 "failed at StreamlineD3D12RHI.cpp:438 with error DXGI_ERROR_INVALID_CALL\"");
}

TEST_CASE("The engine's out-of-memory report is named as one", "[ue][crash]")
{
	const ReportInfo info{ L"Ran out of memory allocating 4096 bytes", nullptr };
	CHECK(ue::crash::describe_report(report(0xC000, info))
		  == "crash: the engine's out-of-memory report: \"Ran out of memory allocating 4096 bytes\"");
}

TEST_CASE("A report whose memory cannot be read is named without its message", "[ue][crash]")
{
	const GuardedPages pages;

	SECTION("the report's own data")
	{
		EXCEPTION_RECORD record{};
		record.ExceptionCode = 0x8000;
		record.NumberParameters = 1;
		record.ExceptionInformation[0] = reinterpret_cast<ULONG_PTR>(pages.base + 0x1000);
		CHECK(ue::crash::describe_report(record) == "crash: the engine's GPU crash report, its message unreadable");
	}
	SECTION("no parameter")
	{
		EXCEPTION_RECORD record{};
		record.ExceptionCode = 0x4000;
		CHECK(ue::crash::describe_report(record) == "crash: the engine's fatal error report, its message unreadable");
	}
	SECTION("the message")
	{
		const ReportInfo info{ reinterpret_cast<const wchar_t*>(pages.base + 0x1000), nullptr };
		CHECK(ue::crash::describe_report(report(0x4000, info))
			  == "crash: the engine's fatal error report, its message unreadable");
	}
	SECTION("a message running into a page that cannot be read: the text before it")
	{
		constexpr wchar_t tail[] = { L'c', L'u', L't' };
		std::byte* const at = pages.base + 0x1000 - sizeof(tail);
		std::memcpy(at, tail, sizeof(tail));
		const ReportInfo info{ reinterpret_cast<const wchar_t*>(at), nullptr };
		CHECK(ue::crash::describe_report(report(0x4000, info)) == "crash: the engine's fatal error report: \"cut\"");
	}
}

TEST_CASE("Any other exception is not the engine's report", "[ue][crash]")
{
	EXCEPTION_RECORD record{};
	record.ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
	record.NumberParameters = 2;
	CHECK_FALSE(ue::crash::describe_report(record));
}
