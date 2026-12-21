// Crashes on purpose for crash_tests.cpp: crash_helper <mode> <directory>
#include <e33/core/crash.hpp>
#include <e33/core/log.hpp>

#include <windows.h>

#include <cstdio>
#include <string_view>
#include <thread>

namespace
{

constexpr int queued_lines = 20'000;

[[clang::noinline]] void write_through_null()
{
	*static_cast<volatile int*>(nullptr) = 1;
}

[[clang::noinline]] int overflow(int depth)
{
	// The way out never taken at run time; without it the compiler rejects the recursion
	if (depth < 0)
	{
		return 0;
	}
	volatile char padding[1024];
	padding[0] = static_cast<char>(depth);
	return overflow(depth + 1) + padding[0];
}

void write_lines(int count)
{
	for (int i = 0; i < count; ++i)
	{
		e33::core::log::info("queued line {}", i);
	}
}

// The exe's own DLL_PROCESS_DETACH: an exe's TLS callbacks are called at the process's exit, after every other thread
// has ended, as a DLL's DllMain is
void NTAPI on_tls(PVOID, DWORD reason, PVOID)
{
	if (reason == DLL_PROCESS_DETACH)
	{
		e33::core::log::end_of_process();
	}
}

} // namespace

#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:tls_callback")
#pragma section(".CRT$XLB", read)
extern "C" __declspec(allocate(".CRT$XLB")) const PIMAGE_TLS_CALLBACK tls_callback = on_tls;

int main(int argc, char** argv)
{
	if (argc != 3)
	{
		return 2;
	}
	const std::string_view mode = argv[1];
	const std::filesystem::path directory = std::filesystem::path(argv[2]);

	// Without this a crash raises the Windows Error Reporting window and the test waits forever
	SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);

	if (!e33::core::log::open({ .directory = directory }))
	{
		return 3;
	}

	wchar_t system_directory[MAX_PATH];
	GetSystemDirectoryW(system_directory, MAX_PATH);
	const auto installed = e33::core::crash::install({
		.directory = directory / "crashes",
		.stem = e33::core::log::stem(),
		.keep_files = 5,
		.dbghelp = std::filesystem::path(system_directory) / L"dbghelp.dll",
	});
	if (!installed)
	{
		std::fprintf(stderr, "%s\n", installed.error().c_str());
		return 4;
	}

	if (mode == "av_main")
	{
		write_through_null();
	}
	else if (mode == "av_thread")
	{
		std::thread(
			[]
			{
				write_through_null();
			})
			.join();
	}
	else if (mode == "stack_overflow")
	{
		return overflow(0);
	}
	else if (mode == "lines_then_crash")
	{
		write_lines(queued_lines);
		write_through_null();
	}
	else if (mode == "lines_then_exit")
	{
		e33::core::log::detail::hold_writer(true);
		write_lines(queued_lines);
		ExitProcess(0);
	}
	else if (mode == "no_crash")
	{
		e33::core::crash::uninstall();
		e33::core::log::close();
		return 0;
	}
	return 5;
}
