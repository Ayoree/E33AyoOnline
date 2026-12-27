#include <e33/core/crash.hpp>

#include <e33/core/files.hpp>
#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <windows.h>

#include <dbghelp.h>

#include <atomic>
#include <format>

namespace e33::core::crash
{

std::string describe_address(const void* address)
{
	HMODULE module = nullptr;
	if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			static_cast<LPCWSTR>(address), &module))
	{
		wchar_t path[MAX_PATH];
		const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
		if (length > 0 && length < MAX_PATH)
		{
			const std::filesystem::path name = std::filesystem::path(path).filename();
			return std::format("{}+0x{:X}", text::to_utf8(name),
				static_cast<std::uintptr_t>(
					static_cast<const std::byte*>(address) - reinterpret_cast<const std::byte*>(module)));
		}
	}
	return std::format("{}", address);
}

namespace
{

constexpr DWORD dump_timeout_ms = 60'000;
constexpr MINIDUMP_TYPE dump_type
	= static_cast<MINIDUMP_TYPE>(MiniDumpWithDataSegs | MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo
								 | MiniDumpWithUnloadedModules | MiniDumpWithHandleData);

using MiniDumpWriteDumpFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
	PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);

// The dump is written by a thread of its own: a thread that overflowed its stack has none left for dbghelp.
// Never destroyed, so the state outlives any thread that still crashes during shutdown.
struct State
{
	std::filesystem::path dump_path;
	MiniDumpWriteDumpFn write_dump = nullptr;
	HANDLE thread = nullptr;
	HANDLE request = nullptr;
	HANDLE done = nullptr;
	HANDLE stop = nullptr;
	LPTOP_LEVEL_EXCEPTION_FILTER previous_filter = nullptr;
	std::atomic<bool> handling = false;
	EXCEPTION_POINTERS* exception = nullptr;
	DWORD faulting_thread = 0;
};

std::atomic<State*> g_state = nullptr;

std::string_view exception_name(DWORD code) noexcept
{
	switch (code)
	{
		case EXCEPTION_ACCESS_VIOLATION:
			return "access violation";
		case EXCEPTION_STACK_OVERFLOW:
			return "stack overflow";
		case EXCEPTION_INT_DIVIDE_BY_ZERO:
			return "integer divide by zero";
		case EXCEPTION_ILLEGAL_INSTRUCTION:
			return "illegal instruction";
		case EXCEPTION_IN_PAGE_ERROR:
			return "in-page error";
		case EXCEPTION_BREAKPOINT:
			return "breakpoint";
		case 0xE06D7363:
			return "C++ exception";
	}
	return "exception";
}

std::string describe_exception(const EXCEPTION_RECORD& record, DWORD thread_id)
{
	std::string text = std::format("crash: 0x{:08X} ({}) at {}", record.ExceptionCode,
		exception_name(record.ExceptionCode), describe_address(record.ExceptionAddress));
	if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2)
	{
		const ULONG_PTR kind = record.ExceptionInformation[0];
		text += std::format(", {} of {}", kind == 0 ? "read" : (kind == 1 ? "write" : "execute"),
			reinterpret_cast<const void*>(record.ExceptionInformation[1]));
	}
	return text + std::format(", tid {}", thread_id);
}

void write_dump(State& s)
{
	const EXCEPTION_POINTERS* exception = s.exception;
	log::write_crash(log::Level::error, describe_exception(*exception->ExceptionRecord, s.faulting_thread));

	HANDLE file
		= CreateFileW(s.dump_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE)
	{
		log::write_crash(log::Level::error,
			std::format("crash: cannot create '{}': error {}", text::to_utf8(s.dump_path), GetLastError()));
		return;
	}

	MINIDUMP_EXCEPTION_INFORMATION info{ s.faulting_thread, s.exception, FALSE };
	const BOOL ok = s.write_dump(GetCurrentProcess(), GetCurrentProcessId(), file, dump_type, &info, nullptr, nullptr);
	const DWORD error = ok ? 0 : GetLastError();
	CloseHandle(file);

	if (ok)
	{
		log::write_crash(log::Level::error, std::format("crash: dump written to '{}'", text::to_utf8(s.dump_path)));
	}
	else
	{
		log::write_crash(log::Level::error, std::format("crash: MiniDumpWriteDump failed with 0x{:08X}", error));
	}
}

DWORD WINAPI dump_thread(void* parameter)
{
	State& s = *static_cast<State*>(parameter);
	const HANDLE events[]{ s.request, s.stop };
	while (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0)
	{
		try
		{
			write_dump(s);
		}
		catch (...)
		{}
		SetEvent(s.done);
	}
	return 0;
}

LONG WINAPI unhandled_filter(EXCEPTION_POINTERS* exception)
{
	handle(exception);
	State* s = g_state.load();
	return s != nullptr && s->previous_filter != nullptr ? s->previous_filter(exception) : EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

std::expected<void, std::string> install(const Settings& settings)
{
	if (g_state.load() != nullptr)
	{
		return std::unexpected("crash handler is already installed");
	}

	std::error_code error;
	std::filesystem::create_directories(settings.directory, error);
	if (error)
	{
		return std::unexpected(
			std::format("cannot create '{}': {}", text::to_utf8(settings.directory), error.message()));
	}
	// Leave room for the dump this run may write
	files::remove_oldest(
		settings.directory, L"E33AyoOnline-", L".dmp", settings.keep_files > 0 ? settings.keep_files - 1 : 0);

	// Loaded now: the loader lock and the heap are not safe to touch from a crashed process
	HMODULE dbghelp = LoadLibraryW(settings.dbghelp.c_str());
	if (dbghelp == nullptr)
	{
		return std::unexpected(
			std::format("cannot load '{}': error {}", text::to_utf8(settings.dbghelp), GetLastError()));
	}
	const auto write_dump_fn = reinterpret_cast<MiniDumpWriteDumpFn>(GetProcAddress(dbghelp, "MiniDumpWriteDump"));
	if (write_dump_fn == nullptr)
	{
		return std::unexpected(std::format("'{}' has no MiniDumpWriteDump", text::to_utf8(settings.dbghelp)));
	}

	auto* s = new State;
	s->dump_path = settings.directory / (settings.stem + ".dmp");
	s->write_dump = write_dump_fn;
	s->request = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	s->done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	s->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	s->thread = CreateThread(nullptr, 0, dump_thread, s, 0, nullptr);
	if (s->request == nullptr || s->done == nullptr || s->stop == nullptr || s->thread == nullptr)
	{
		const DWORD failure = GetLastError();
		SetEvent(s->stop);
		return std::unexpected(std::format("cannot start the dump thread: error {}", failure));
	}

	// The installing thread needs enough stack to signal the dump thread after an overflow.
	ULONG stack_bytes = 64 * 1024;
	if (!SetThreadStackGuarantee(&stack_bytes))
	{
		log::warn("crash: cannot reserve stack for the exception filter: error {}", GetLastError());
	}

	g_state.store(s);
	s->previous_filter = SetUnhandledExceptionFilter(unhandled_filter);
	return {};
}

long handle(_EXCEPTION_POINTERS* exception) noexcept
{
	State* s = g_state.load();
	if (s == nullptr || exception == nullptr || s->handling.exchange(true))
	{
		return EXCEPTION_CONTINUE_SEARCH;
	}

	s->exception = exception;
	s->faulting_thread = GetCurrentThreadId();
	SetEvent(s->request);
	WaitForSingleObject(s->done, dump_timeout_ms);
	return EXCEPTION_CONTINUE_SEARCH;
}

void uninstall() noexcept
{
	State* s = g_state.exchange(nullptr);
	if (s == nullptr)
	{
		return;
	}

	SetUnhandledExceptionFilter(s->previous_filter);
	SetEvent(s->stop);
	WaitForSingleObject(s->thread, INFINITE);
	CloseHandle(s->thread);
	CloseHandle(s->request);
	CloseHandle(s->done);
	CloseHandle(s->stop);
	// State is left allocated on purpose: a thread may still be inside handle()
}

} // namespace e33::core::crash
