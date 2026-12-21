#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace e33::core::log
{

enum class Level : std::uint8_t
{
	trace,
	debug,
	info,
	warn,
	error,
};

[[nodiscard]] std::string_view to_string(Level level) noexcept;
[[nodiscard]] std::optional<Level> parse_level(std::string_view text) noexcept;

struct Timestamp
{
	int year;
	int month;
	int day;
	int hour;
	int minute;
	int second;
	int millisecond;
};

[[nodiscard]] Timestamp now() noexcept;

// YYYY-MM-DD HH:MM:SS.mmm [level] [tid <thread ID>] message
[[nodiscard]] std::string format_line(
	const Timestamp& time, Level level, std::uint32_t thread_id, std::string_view message);

// The log and crash dump share the stem E33AyoOnline-YYYYMMDD-HHMMSS-<pid>.
[[nodiscard]] std::string make_stem(const Timestamp& time, std::uint32_t process_id);

struct Settings
{
	std::filesystem::path directory;
	Level level = Level::info;
	bool console = false;
	std::size_t keep_files = 20;
	// A line waits for the writer only once this much is queued: minutes of the trace, not reached while the disk
	// keeps up
	std::size_t queue_limit = 8 << 20;
};

// Until open() is called, messages are kept in memory and written first once the file is open.
// If the file cannot be opened, they go to the debugger output. close() returns the log to its initial state.
// While open, a thread of the log's own writes the lines: write() only queues them, and waits only for a writer
// that has fallen far behind. close() returns once every line is written.
[[nodiscard]] std::expected<std::filesystem::path, std::string> open(const Settings& settings);
void close() noexcept;

// Stem of the file opened by open(); empty before it.
[[nodiscard]] std::string stem();

[[nodiscard]] bool enabled(Level level) noexcept;
void set_level(Level level) noexcept;

void write(Level level, std::string_view message) noexcept;

// The lines this thread has handed to write() since it began, and its time in write() for them
struct Written
{
	std::uint64_t lines = 0;
	std::chrono::nanoseconds time{};
};
[[nodiscard]] Written written_here() noexcept;

// Same as write(), but returns with the lines before it and itself written. It does not wait for the log lock, and
// for the writer only a while: the thread that crashed may be the one holding the lock, or the writer.
void write_crash(Level level, std::string_view message) noexcept;

// Writes what the writer had not, when the process ends with every other thread already gone (a DLL's
// DLL_PROCESS_DETACH at the process's exit). Nothing may be written after it.
void end_of_process() noexcept;

namespace detail
{

// Tests: the writer takes no lines while held, as one fallen behind; close() still drains it
void hold_writer(bool held) noexcept;

} // namespace detail

template<typename... Args> void log(Level level, std::format_string<Args...> format, Args&&... args)
{
	if (enabled(level))
	{
		write(level, std::format(format, std::forward<Args>(args)...));
	}
}

template<typename... Args> void trace(std::format_string<Args...> format, Args&&... args)
{
	log(Level::trace, format, std::forward<Args>(args)...);
}

template<typename... Args> void debug(std::format_string<Args...> format, Args&&... args)
{
	log(Level::debug, format, std::forward<Args>(args)...);
}

template<typename... Args> void info(std::format_string<Args...> format, Args&&... args)
{
	log(Level::info, format, std::forward<Args>(args)...);
}

template<typename... Args> void warn(std::format_string<Args...> format, Args&&... args)
{
	log(Level::warn, format, std::forward<Args>(args)...);
}

template<typename... Args> void error(std::format_string<Args...> format, Args&&... args)
{
	log(Level::error, format, std::forward<Args>(args)...);
}

} // namespace e33::core::log
