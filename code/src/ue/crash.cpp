#include <e33/ue/crash.hpp>

#include <e33/core/crash.hpp>
#include <e33/core/hook.hpp>
#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <format>
#include <string_view>
#include <utility>

namespace e33::ue::crash
{

namespace
{

using ReportCrashFn = int (*)(void*);

constexpr std::size_t max_message = 1024;

// Empty for an exception that is not one of the engine's reports
constexpr std::string_view report_name(DWORD code) noexcept
{
	switch (code)
	{
		case 0x4000:
			return "fatal error";
		case 0x8000:
			return "GPU crash";
		case 0xC000:
			return "out-of-memory";
		default:
			return {};
	}
}

// The engine's FAssertInfo
struct ReportInfo
{
	const wchar_t* message;
	void* program_counter;
};

core::hook::Hook g_report_crash;

bool read(std::uintptr_t address, void* into, std::size_t size)
{
	SIZE_T copied = 0;
	return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), into, size, &copied) != FALSE
		   && copied == size;
}

// A page at a time: the text may end just before a page that cannot be read
std::wstring read_message(std::uintptr_t address)
{
	constexpr std::uintptr_t page = 0x1000;
	std::wstring text;
	while (text.size() < max_message)
	{
		wchar_t chunk[512];
		const std::size_t count
			= std::min({ (page - address % page) / sizeof(wchar_t), std::size(chunk), max_message - text.size() });
		if (count == 0 || !read(address, chunk, count * sizeof(wchar_t)))
		{
			break;
		}
		const std::wstring_view part(chunk, count);
		const std::size_t end = part.find(L'\0');
		text.append(part.substr(0, end));
		if (end != std::wstring_view::npos)
		{
			break;
		}
		address += count * sizeof(wchar_t);
	}
	return text;
}

// The engine's messages span lines; the log's line does not
std::wstring one_line(std::wstring_view text)
{
	std::wstring line;
	bool space = false;
	for (const wchar_t c : text)
	{
		if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n')
		{
			space = !line.empty();
			continue;
		}
		if (std::exchange(space, false))
		{
			line += L' ';
		}
		line += c;
	}
	return line;
}

// Kept out of the detour's frame: the detour also runs on a thread that overflowed its stack
[[clang::noinline]] void log_report(const EXCEPTION_RECORD& record) noexcept
{
	try
	{
		if (const auto line = describe_report(record))
		{
			core::log::write_crash(core::log::Level::error, *line);
		}
	}
	catch (...)
	{}
}

int report_crash_detour(void* exception_pointers)
{
	auto* const exception = static_cast<_EXCEPTION_POINTERS*>(exception_pointers);
	if (!report_name(exception->ExceptionRecord->ExceptionCode).empty())
	{
		log_report(*exception->ExceptionRecord);
	}
	// dbghelp is not thread safe: our dump is finished before the engine starts on its own
	core::crash::handle(exception);
	return g_report_crash.original<ReportCrashFn>()(exception_pointers);
}

} // namespace

std::optional<std::string> describe_report(const _EXCEPTION_RECORD& record)
{
	const std::string_view name = report_name(record.ExceptionCode);
	if (name.empty())
	{
		return std::nullopt;
	}
	std::string line = std::format("crash: the engine's {} report", name);
	ReportInfo info{};
	if (record.NumberParameters < 1 || !read(record.ExceptionInformation[0], &info, sizeof(info)))
	{
		return line + ", its message unreadable";
	}
	if (info.program_counter != nullptr)
	{
		line += std::format(" from {}", core::crash::describe_address(info.program_counter));
	}
	const std::wstring message
		= info.message != nullptr ? one_line(read_message(reinterpret_cast<std::uintptr_t>(info.message))) : L"";
	if (message.empty())
	{
		return line + ", its message unreadable";
	}
	return line + std::format(": \"{}\"", core::text::to_utf8(message));
}

std::expected<void, std::string> install_hook(const core::sig::Report& report, const core::pe::Image& image)
{
	const auto rva = report.rva(report_crash);
	if (!rva)
	{
		return std::unexpected("ReportCrash was not found; crashes of engine threads will not get a dump from the mod");
	}

	auto installed
		= core::hook::install("ue.report_crash", image.address(*rva), reinterpret_cast<void*>(&report_crash_detour));
	if (!installed)
	{
		return std::unexpected(std::move(installed.error()));
	}
	g_report_crash = *installed;
	return {};
}

} // namespace e33::ue::crash
