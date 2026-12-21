#include <e33/core/log.hpp>

#include <e33/core/files.hpp>
#include <e33/core/text.hpp>

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace e33::core::log
{

namespace
{

constexpr std::wstring_view file_prefix = L"E33AyoOnline-";
constexpr std::wstring_view file_extension = L".log";
constexpr std::size_t max_pending_lines = 1024;
// How long a crash's line waits for the writer to write it, as the writer may be the thread that crashed
constexpr ULONGLONG crash_wait_ms = 2'000;

enum class Phase
{
	before_open,
	open,
	closed,
};

// Never destroyed: other threads may still log while the process shuts down
struct State
{
	SRWLOCK lock = SRWLOCK_INIT;
	CONDITION_VARIABLE work = CONDITION_VARIABLE_INIT; // the writer's: lines queued, or stopping
	CONDITION_VARIABLE room = CONDITION_VARIABLE_INIT; // the writer took or wrote a batch
	Phase phase = Phase::before_open;
	HANDLE file = INVALID_HANDLE_VALUE;
	HANDLE console = INVALID_HANDLE_VALUE;
	bool console_allocated = false;
	std::vector<std::string> pending;
	std::string stem;
	std::atomic<Level> level = Level::info;

	HANDLE writer = nullptr;
	bool writer_waiting = false;
	bool stopping = false;
	bool held = false; // detail::hold_writer
	std::size_t queue_limit = 0;
	std::string queue;
	// The batch the writer is writing, outside the lock: here so that the process's end can see it
	std::string batch;
	std::uint64_t queued = 0; // bytes ever queued
	std::uint64_t written = 0; // of them, written by the writer
};

State& state() noexcept
{
	static State* const instance = new State;
	return *instance;
}

thread_local Written t_written;

class LockGuard
{
public:
	explicit LockGuard(SRWLOCK& lock) noexcept : m_lock(lock)
	{
		AcquireSRWLockExclusive(&m_lock);
	}

	~LockGuard()
	{
		ReleaseSRWLockExclusive(&m_lock);
	}

	LockGuard(const LockGuard&) = delete;
	LockGuard& operator=(const LockGuard&) = delete;

private:
	SRWLOCK& m_lock;
};

char* put_number(char* at, std::uint32_t value, std::ptrdiff_t width)
{
	char digits[10];
	const char* const end = std::to_chars(std::begin(digits), std::end(digits), value).ptr;
	for (std::ptrdiff_t pad = width - (end - digits); pad > 0; --pad)
	{
		*at++ = '0';
	}
	return std::copy(static_cast<const char*>(digits), end, at);
}

char* put_text(char* at, std::string_view text)
{
	return std::copy(text.begin(), text.end(), at);
}

// The prefix by hand: std::format costs microseconds a call in a Debug build, at every line of the trace
void append_line(
	std::string& out, const Timestamp& time, Level level, std::uint32_t thread_id, std::string_view message)
{
	const auto number = [](int value)
	{
		return static_cast<std::uint32_t>(value);
	};
	char prefix[64];
	char* at = put_number(prefix, number(time.year), 4);
	*at++ = '-';
	at = put_number(at, number(time.month), 2);
	*at++ = '-';
	at = put_number(at, number(time.day), 2);
	*at++ = ' ';
	at = put_number(at, number(time.hour), 2);
	*at++ = ':';
	at = put_number(at, number(time.minute), 2);
	*at++ = ':';
	at = put_number(at, number(time.second), 2);
	*at++ = '.';
	at = put_number(at, number(time.millisecond), 3);
	at = put_text(at, " [");
	at = put_text(at, to_string(level));
	at = put_text(at, "] [tid ");
	at = put_number(at, thread_id, 1);
	at = put_text(at, "] ");

	out.reserve(out.size() + static_cast<std::size_t>(at - prefix) + message.size() + 1);
	out.append(prefix, at);
	out.append(message);
	out += '\n';
}

void write_all(HANDLE handle, std::string_view text) noexcept
{
	DWORD written = 0;
	WriteFile(handle, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
}

void write_out(const State& s, std::string_view text) noexcept
{
	if (text.empty())
	{
		return;
	}
	write_all(s.file, text);
	if (s.console != INVALID_HANDLE_VALUE)
	{
		write_all(s.console, text);
	}
}

// A line that does not go through the writer: before open, after a failed open, or a crash's that cannot queue
void emit(State& s, std::string_view line)
{
	switch (s.phase)
	{
		case Phase::before_open:
			if (s.pending.size() < max_pending_lines)
			{
				s.pending.emplace_back(line);
			}
			break;
		case Phase::open:
			write_out(s, line);
			break;
		case Phase::closed:
			OutputDebugStringA(std::string(line).c_str());
			break;
	}
}

// With the lock held; true if the writer is to be woken
bool enqueue(State& s, std::string_view line)
{
	s.queue += line;
	s.queued += line.size();
	return s.writer_waiting;
}

DWORD WINAPI writer_thread(void*)
{
	SetThreadDescription(GetCurrentThread(), L"E33 log");
	State& s = state();
	AcquireSRWLockExclusive(&s.lock);
	for (;;)
	{
		while ((s.queue.empty() || s.held) && !s.stopping)
		{
			s.writer_waiting = true;
			SleepConditionVariableSRW(&s.work, &s.lock, INFINITE, 0);
			s.writer_waiting = false;
		}
		if (s.queue.empty())
		{
			break;
		}
		s.batch.swap(s.queue);
		ReleaseSRWLockExclusive(&s.lock);
		WakeAllConditionVariable(&s.room);

		write_out(s, s.batch);

		AcquireSRWLockExclusive(&s.lock);
		s.written += s.batch.size();
		s.batch.clear();
		WakeAllConditionVariable(&s.room);
	}
	ReleaseSRWLockExclusive(&s.lock);
	return 0;
}

} // namespace

std::string_view to_string(Level level) noexcept
{
	constexpr std::array<std::string_view, 5> names{ "trace", "debug", "info", "warn", "error" };
	return names[static_cast<std::size_t>(level)];
}

std::optional<Level> parse_level(std::string_view text) noexcept
{
	for (std::size_t i = 0; i < 5; ++i)
	{
		if (text == to_string(static_cast<Level>(i)))
		{
			return static_cast<Level>(i);
		}
	}
	return std::nullopt;
}

Timestamp now() noexcept
{
	SYSTEMTIME time;
	GetLocalTime(&time);
	return { time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond, time.wMilliseconds };
}

std::string format_line(const Timestamp& time, Level level, std::uint32_t thread_id, std::string_view message)
{
	std::string line;
	append_line(line, time, level, thread_id, message);
	return line;
}

std::string make_stem(const Timestamp& time, std::uint32_t process_id)
{
	return std::format("E33AyoOnline-{:04}{:02}{:02}-{:02}{:02}{:02}-{}", time.year, time.month, time.day, time.hour,
		time.minute, time.second, process_id);
}

std::expected<std::filesystem::path, std::string> open(const Settings& settings)
{
	State& s = state();
	LockGuard guard(s.lock);
	if (s.phase == Phase::open)
	{
		return std::unexpected("log is already open");
	}

	std::string failure;
	std::filesystem::path path;
	try
	{
		std::error_code error;
		std::filesystem::create_directories(settings.directory, error);
		if (error)
		{
			failure = std::format("cannot create '{}': {}", text::to_utf8(settings.directory), error.message());
		}
		else
		{
			// Leave room for the file about to be created
			files::remove_oldest(
				settings.directory, file_prefix, file_extension, settings.keep_files > 0 ? settings.keep_files - 1 : 0);

			s.stem = make_stem(now(), GetCurrentProcessId());
			path = settings.directory / (s.stem + ".log");
			// No FILE_SHARE_DELETE: another instance rotating the directory cannot delete a log that is in use
			s.file = CreateFileW(
				path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (s.file == INVALID_HANDLE_VALUE)
			{
				failure = std::format("cannot open '{}': error {}", text::to_utf8(path), GetLastError());
			}
		}
	}
	catch (const std::exception& exception)
	{
		failure = exception.what();
	}

	if (failure.empty())
	{
		// It waits for the lock until open() returns
		s.writer = CreateThread(nullptr, 0, writer_thread, nullptr, 0, nullptr);
		if (s.writer == nullptr)
		{
			failure = std::format("cannot start the log's writer: error {}", GetLastError());
			CloseHandle(s.file);
			s.file = INVALID_HANDLE_VALUE;
		}
	}

	s.level = settings.level;
	s.queue_limit = settings.queue_limit;
	if (settings.console && failure.empty())
	{
		s.console_allocated = AllocConsole() != FALSE;
		SetConsoleOutputCP(CP_UTF8);
		s.console = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
	}

	s.phase = failure.empty() ? Phase::open : Phase::closed;
	for (const auto& line : std::exchange(s.pending, {}))
	{
		if (s.phase == Phase::open)
		{
			enqueue(s, line);
		}
		else
		{
			emit(s, line);
		}
	}

	if (!failure.empty())
	{
		return std::unexpected(std::move(failure));
	}
	return path;
}

void close() noexcept
{
	State& s = state();
	HANDLE writer = nullptr;
	{
		LockGuard guard(s.lock);
		writer = std::exchange(s.writer, nullptr);
		s.stopping = true;
	}
	// The writer drains the queue before it ends
	if (writer != nullptr)
	{
		WakeConditionVariable(&s.work);
		WaitForSingleObject(writer, INFINITE);
		CloseHandle(writer);
	}

	LockGuard guard(s.lock);
	// Lines queued after the writer's last look
	if (s.phase == Phase::open)
	{
		write_out(s, s.queue);
	}
	s.queue.clear();
	s.batch.clear();
	s.queued = 0;
	s.written = 0;
	s.stopping = false;
	s.held = false;
	s.phase = Phase::before_open;
	s.pending.clear();
	s.stem.clear();
	if (s.file != INVALID_HANDLE_VALUE)
	{
		CloseHandle(s.file);
		s.file = INVALID_HANDLE_VALUE;
	}
	if (s.console != INVALID_HANDLE_VALUE)
	{
		CloseHandle(s.console);
		s.console = INVALID_HANDLE_VALUE;
	}
	if (s.console_allocated)
	{
		FreeConsole();
		s.console_allocated = false;
	}
	// A line that waited for room goes to the pending ones
	WakeAllConditionVariable(&s.room);
}

std::string stem()
{
	State& s = state();
	LockGuard guard(s.lock);
	return s.stem;
}

bool enabled(Level level) noexcept
{
	return level >= state().level.load(std::memory_order_relaxed);
}

void set_level(Level level) noexcept
{
	state().level.store(level, std::memory_order_relaxed);
}

void write(Level level, std::string_view message) noexcept
{
	const auto start = std::chrono::steady_clock::now();
	try
	{
		thread_local std::string line;
		line.clear();
		append_line(line, now(), level, GetCurrentThreadId(), message);
		State& s = state();
		bool wake = false;
		{
			LockGuard guard(s.lock);
			// Only a writer this far behind makes a line wait: none is ever dropped
			while (s.phase == Phase::open && !s.queue.empty() && s.queue.size() + line.size() > s.queue_limit)
			{
				SleepConditionVariableSRW(&s.room, &s.lock, INFINITE, 0);
			}
			if (s.phase == Phase::open)
			{
				wake = enqueue(s, line);
			}
			else
			{
				emit(s, line);
			}
		}
		if (wake)
		{
			WakeConditionVariable(&s.work);
		}
	}
	catch (...)
	{}
	++t_written.lines;
	t_written.time += std::chrono::steady_clock::now() - start;
}

Written written_here() noexcept
{
	return t_written;
}

void write_crash(Level level, std::string_view message) noexcept
{
	try
	{
		const std::string line = format_line(now(), level, GetCurrentThreadId(), message);
		State& s = state();
		if (TryAcquireSRWLockExclusive(&s.lock) == FALSE)
		{
			emit(s, line);
			return;
		}
		if (s.phase != Phase::open)
		{
			emit(s, line);
			ReleaseSRWLockExclusive(&s.lock);
			return;
		}

		// Behind the lines queued before it, written by the writer
		const bool wake = enqueue(s, line);
		const std::uint64_t target = s.queued;
		if (wake)
		{
			WakeConditionVariable(&s.work);
		}
		const ULONGLONG deadline = GetTickCount64() + crash_wait_ms;
		for (ULONGLONG time = GetTickCount64(); s.written < target && time < deadline; time = GetTickCount64())
		{
			SleepConditionVariableSRW(&s.room, &s.lock, static_cast<DWORD>(deadline - time), 0);
		}
		if (s.written < target)
		{
			write_out(s, s.queue);
			s.written += s.queue.size();
			s.queue.clear();
		}
		ReleaseSRWLockExclusive(&s.lock);
	}
	catch (...)
	{}
}

void end_of_process() noexcept
{
	State& s = state();
	if (s.phase != Phase::open)
	{
		return;
	}
	// No lock: the writer and every other thread are gone, perhaps holding it. A batch the writer was ended in the
	// middle of is written again whole.
	write_out(s, s.batch);
	write_out(s, s.queue);
	s.batch.clear();
	s.queue.clear();
}

void detail::hold_writer(bool held) noexcept
{
	State& s = state();
	{
		LockGuard guard(s.lock);
		s.held = held;
	}
	WakeConditionVariable(&s.work);
}

} // namespace e33::core::log
