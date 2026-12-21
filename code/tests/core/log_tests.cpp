#include <e33/core/log.hpp>

#include "temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <charconv>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace elog = e33::core::log;
using e33::tests::TempDir;

namespace
{

std::string read_file(const std::filesystem::path& path)
{
	std::ifstream stream(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };
}

std::vector<std::filesystem::path> files_in(const std::filesystem::path& directory, std::string_view extension)
{
	std::vector<std::filesystem::path> files;
	for (const auto& entry : std::filesystem::directory_iterator(directory))
	{
		if (entry.path().extension() == extension)
		{
			files.push_back(entry.path());
		}
	}
	return files;
}

// Closes the log when a test case ends, whatever happens in it
struct LogSession
{
	~LogSession()
	{
		elog::close();
	}
};

struct CountsFormatting
{
	inline static int calls = 0;
};

} // namespace

template<> struct std::formatter<CountsFormatting>
{
	constexpr auto parse(std::format_parse_context& context)
	{
		return context.begin();
	}

	auto format(const CountsFormatting&, std::format_context& context) const
	{
		++CountsFormatting::calls;
		return std::format_to(context.out(), "counted");
	}
};

TEST_CASE("Log levels have names and parse back", "[core][log]")
{
	for (const auto level :
		{ elog::Level::trace, elog::Level::debug, elog::Level::info, elog::Level::warn, elog::Level::error })
	{
		CHECK(elog::parse_level(elog::to_string(level)) == level);
	}
	CHECK(elog::to_string(elog::Level::warn) == "warn");
	CHECK_FALSE(elog::parse_level("INFO"));
	CHECK_FALSE(elog::parse_level(""));
	CHECK_FALSE(elog::parse_level("verbose"));
}

TEST_CASE("A log line carries time, level, thread and message", "[core][log]")
{
	const elog::Timestamp time{ 2026, 10, 5, 2, 3, 4, 7 };
	CHECK(elog::format_line(time, elog::Level::info, 1234, "hello")
		  == "2026-10-05 02:03:04.007 [info] [tid 1234] hello\n");
	CHECK(elog::format_line(time, elog::Level::error, 1, "") == "2026-10-05 02:03:04.007 [error] [tid 1] \n");
	CHECK(elog::format_line({ 2026, 12, 31, 23, 59, 59, 999 }, elog::Level::trace, 4294967295, "x")
		  == "2026-12-31 23:59:59.999 [trace] [tid 4294967295] x\n");
	CHECK(elog::format_line({ 2026, 1, 2, 0, 0, 0, 0 }, elog::Level::debug, 0, "x")
		  == "2026-01-02 00:00:00.000 [debug] [tid 0] x\n");
}

TEST_CASE("The stem names the run by time and process", "[core][log]")
{
	CHECK(elog::make_stem({ 2026, 10, 15, 2, 10, 33, 123 }, 4321) == "E33AyoOnline-20261015-021033-4321");
}

TEST_CASE("Messages reach the file written in order", "[core][log]")
{
	TempDir dir;
	LogSession session;

	const auto opened = elog::open({ .directory = dir.path() / "logs", .level = elog::Level::info });
	REQUIRE(opened);
	CHECK(opened->parent_path() == dir.path() / "logs");
	CHECK(opened->filename().string() == elog::stem() + ".log");

	elog::info("first {}", 1);
	elog::warn("second {}", "two");
	elog::close();

	const std::string text = read_file(*opened);
	const auto first = text.find("[info] ");
	const auto second = text.find("[warn] ");
	REQUIRE(first != std::string::npos);
	REQUIRE(second != std::string::npos);
	CHECK(first < second);
	CHECK(text.find("first 1\n") != std::string::npos);
	CHECK(text.find("second two\n") != std::string::npos);
}

TEST_CASE("Each thread counts the lines it writes and its time writing them", "[core][log]")
{
	TempDir dir;
	LogSession session;
	REQUIRE(elog::open({ .directory = dir.path(), .level = elog::Level::info }));

	const elog::Written before = elog::written_here();
	elog::info("one");
	elog::warn("two");
	elog::debug("below the level, not written");
	std::thread(
		[]
		{
			elog::info("another thread's");
		})
		.join();
	const elog::Written after = elog::written_here();
	CHECK(after.lines - before.lines == 2);
	CHECK(after.time > before.time);
}

TEST_CASE("Messages below the level are not even formatted", "[core][log]")
{
	TempDir dir;
	LogSession session;
	REQUIRE(elog::open({ .directory = dir.path(), .level = elog::Level::warn }));

	CountsFormatting::calls = 0;
	elog::debug("{}", CountsFormatting{});
	elog::info("{}", CountsFormatting{});
	CHECK(CountsFormatting::calls == 0);

	elog::warn("{}", CountsFormatting{});
	CHECK(CountsFormatting::calls == 1);

	elog::set_level(elog::Level::trace);
	CHECK(elog::enabled(elog::Level::trace));
	elog::set_level(elog::Level::error);
	CHECK_FALSE(elog::enabled(elog::Level::warn));
}

TEST_CASE("Messages written before open come first in the file", "[core][log]")
{
	TempDir dir;
	LogSession session;

	elog::warn("before open");
	const auto opened = elog::open({ .directory = dir.path(), .level = elog::Level::info });
	REQUIRE(opened);
	elog::info("after open");
	elog::close();

	const std::string text = read_file(*opened);
	const auto before = text.find("before open");
	const auto after = text.find("after open");
	REQUIRE(before != std::string::npos);
	REQUIRE(after != std::string::npos);
	CHECK(before < after);
}

TEST_CASE("Old logs are removed so that keep_files remain", "[core][log]")
{
	TempDir dir;
	LogSession session;
	for (int i = 1; i <= 5; ++i)
	{
		std::ofstream(dir.path() / std::format("E33AyoOnline-2000010{}-000000-1.log", i)) << "old";
	}

	REQUIRE(elog::open({ .directory = dir.path(), .keep_files = 3 }));
	elog::info("x");
	elog::close();

	const auto logs = files_in(dir.path(), ".log");
	CHECK(logs.size() == 3);
	CHECK_FALSE(std::filesystem::exists(dir.path() / "E33AyoOnline-20000101-000000-1.log"));
	CHECK(std::filesystem::exists(dir.path() / "E33AyoOnline-20000105-000000-1.log"));
}

TEST_CASE("A log that cannot be opened is reported and does not throw", "[core][log]")
{
	TempDir dir;
	LogSession session;
	// A file where the directory should be
	std::ofstream(dir.path() / "logs") << "not a directory";

	elog::warn("buffered");
	const auto opened = elog::open({ .directory = dir.path() / "logs" });
	CHECK_FALSE(opened);
	CHECK_NOTHROW(elog::info("goes to the debugger"));
}

TEST_CASE("The log can be opened only once at a time", "[core][log]")
{
	TempDir dir;
	LogSession session;
	REQUIRE(elog::open({ .directory = dir.path() }));
	CHECK_FALSE(elog::open({ .directory = dir.path() }));
}

TEST_CASE("The log's own thread writes the lines, and close waits for them", "[core][log]")
{
	TempDir dir;
	LogSession session;
	const auto opened = elog::open({ .directory = dir.path() });
	REQUIRE(opened);

	elog::detail::hold_writer(true);
	elog::info("first");
	elog::warn("second");
	// Queued, not written by this thread
	CHECK(read_file(*opened).empty());

	elog::close();
	const std::string text = read_file(*opened);
	const auto first = text.find("first\n");
	const auto second = text.find("second\n");
	REQUIRE(first != std::string::npos);
	REQUIRE(second != std::string::npos);
	CHECK(first < second);
}

TEST_CASE("Lines wait for a full queue's writer and none is lost or reordered", "[core][log]")
{
	TempDir dir;
	LogSession session;
	// A few lines' room: nearly every line waits for the writer
	const auto opened = elog::open({ .directory = dir.path(), .queue_limit = 256 });
	REQUIRE(opened);

	constexpr int threads = 4;
	constexpr int lines = 2000;
	std::vector<std::thread> workers;
	for (int t = 0; t < threads; ++t)
	{
		workers.emplace_back(
			[t]
			{
				for (int i = 0; i < lines; ++i)
				{
					elog::info("worker {} line {}", t, i);
				}
			});
	}
	for (auto& worker : workers)
	{
		worker.join();
	}
	elog::close();

	std::istringstream stream(read_file(*opened));
	std::string line;
	std::vector<int> next(threads, 0);
	while (std::getline(stream, line))
	{
		int t = 0;
		int i = 0;
		const auto at = line.find("worker ");
		const auto middle = line.find(" line ", at);
		REQUIRE(at != std::string::npos);
		REQUIRE(middle != std::string::npos);
		std::from_chars(line.data() + at + 7, line.data() + middle, t);
		std::from_chars(line.data() + middle + 6, line.data() + line.size(), i);
		REQUIRE(t >= 0);
		REQUIRE(t < threads);
		int& expected = next[static_cast<std::size_t>(t)];
		CHECK(i == expected);
		expected = i + 1;
	}
	CHECK(next == std::vector<int>(threads, lines));
}

// A line's cost on the thread that writes it, the game thread's at a trace draw: run by hand in Debug and Release
// (e33_core_tests "[perf]"), it prints the figures.
TEST_CASE("A log line's cost on the writing thread", "[.][perf]")
{
	TempDir dir;
	LogSession session;
	REQUIRE(elog::open({ .directory = dir.path(), .level = elog::Level::trace }));

	constexpr int lines = 20'000;
	const auto start = std::chrono::steady_clock::now();
	const elog::Written before = elog::written_here();
	for (int i = 0; i < lines; ++i)
	{
		elog::trace("battle: RandomFloatInRange from /Game/Gameplay/Battle/BP_Bench.BP_Bench_C:ExecuteUbergraph at {} "
					"on Maelle.SkillComponent",
			i);
	}
	const elog::Written after = elog::written_here();
	elog::close();
	const auto total = std::chrono::steady_clock::now() - start;

	// The text alone: the message and its line, as the writing thread builds them
	const auto format_start = std::chrono::steady_clock::now();
	std::size_t size = 0;
	for (int i = 0; i < lines; ++i)
	{
		size += elog::format_line(elog::now(), elog::Level::trace, 1,
			std::format("battle: RandomFloatInRange from /Game/Gameplay/Battle/BP_Bench.BP_Bench_C:ExecuteUbergraph at "
						"{} on Maelle.SkillComponent",
				i))
					.size();
	}
	const auto formatting = std::chrono::steady_clock::now() - format_start;

	const auto per_line = [](auto time)
	{
		return static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(time).count()) / lines;
	};
	std::printf("log: %d trace lines (%zu bytes), %.0f ns a line on the writing thread (its text alone %.0f ns), %.0f "
				"ns a line until closed\n",
		lines, size, per_line(after.time - before.time), per_line(formatting), per_line(total));
}

TEST_CASE("Concurrent writers never interleave inside a line", "[core][log]")
{
	TempDir dir;
	LogSession session;
	const auto opened = elog::open({ .directory = dir.path() });
	REQUIRE(opened);

	constexpr int threads = 8;
	constexpr int lines = 200;
	std::vector<std::thread> workers;
	for (int t = 0; t < threads; ++t)
	{
		workers.emplace_back(
			[t]
			{
				for (int i = 0; i < lines; ++i)
				{
					elog::info("worker {} line {} {}", t, i, std::string(64, static_cast<char>('a' + t)));
				}
			});
	}
	for (auto& worker : workers)
	{
		worker.join();
	}
	elog::close();

	std::istringstream stream(read_file(*opened));
	std::string line;
	int count = 0;
	while (std::getline(stream, line))
	{
		++count;
		const auto padding = line.rfind(' ');
		REQUIRE(padding != std::string::npos);
		const std::string tail = line.substr(padding + 1);
		REQUIRE(tail.size() == 64);
		CHECK(tail.find_first_not_of(tail[0]) == std::string::npos);
	}
	CHECK(count == threads * lines);
}
