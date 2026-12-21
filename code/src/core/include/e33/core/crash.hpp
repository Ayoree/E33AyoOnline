#pragma once

#include <cstddef>
#include <expected>
#include <filesystem>
#include <string>

struct _EXCEPTION_POINTERS;

namespace e33::core::crash
{

struct Settings
{
	std::filesystem::path directory;
	// Common name of the dump and the log of this run (log::stem())
	std::string stem;
	std::size_t keep_files = 10;
	// dbghelp.dll to write dumps with; the copy next to the engine is preferred to the system one by the caller
	std::filesystem::path dbghelp;
};

// Loads dbghelp, starts the dump thread and installs the unhandled exception filter.
[[nodiscard]] std::expected<void, std::string> install(const Settings& settings);

// Writes the dump and the log record of a fatal exception. Always returns EXCEPTION_CONTINUE_SEARCH (0): the caller
// keeps handling the exception. Only the first call per process writes a dump.
long handle(_EXCEPTION_POINTERS* exception) noexcept;

// Restores the previous exception filter and stops the dump thread.
void uninstall() noexcept;

// "module.exe+0x1234", or the bare address if it belongs to no module
[[nodiscard]] std::string describe_address(const void* address);

} // namespace e33::core::crash
