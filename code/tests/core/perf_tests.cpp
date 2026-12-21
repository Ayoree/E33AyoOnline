#include <e33/core/perf.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <string_view>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
namespace perf = e33::core::perf;

namespace
{

// Busy for at least `time`, so a span measures something on a coarse clock
void spin(std::chrono::nanoseconds time)
{
	const perf::Clock::time_point until = perf::Clock::now() + time;
	while (perf::Clock::now() < until)
	{
	}
}

} // namespace

TEST_CASE("A section's frames make seconds: the mean per frame and the worst frame", "[core][perf]")
{
	perf::Section section("test", perf::Kind::total, perf::Thread::game);
	const perf::Clock::time_point start = perf::Clock::now();
	section.add(1ms);
	CHECK(section.end_frame(start) == 1ms);
	section.add(2ms);
	section.add(1ms);
	CHECK(section.end_frame(start + 500ms) == 3ms);
	CHECK(section.end_frame(start + 999ms) == 0ns);
	CHECK(section.last() == perf::Figures{});

	section.add(2ms);
	section.end_frame(start + 1s);
	CHECK(section.last() == perf::Figures{ 1500us, 3ms });

	// The next second begins at that frame's end
	section.add(5ms);
	section.end_frame(start + 1500ms);
	CHECK(section.last() == perf::Figures{ 1500us, 3ms });
	section.end_frame(start + 2s);
	CHECK(section.last() == perf::Figures{ 2500us, 5ms });
}

TEST_CASE("A total's span counts only when no other total's is open on its thread; a part's always", "[core][perf]")
{
	perf::Section outer("outer", perf::Kind::total, perf::Thread::game);
	perf::Section inner("inner", perf::Kind::total, perf::Thread::game);
	perf::Section part("part", perf::Kind::part, perf::Thread::game);
	const perf::Clock::time_point now = perf::Clock::now();

	std::chrono::nanoseconds outer_time{};
	std::chrono::nanoseconds part_time{};
	{
		perf::Span outer_span(outer);
		{
			const perf::Span inner_span(inner);
			perf::Span part_span(part);
			spin(50us);
			part_time = part_span.stop();
		}
		outer_time = outer_span.stop();
	}
	CHECK(part_time >= 50us);
	CHECK(outer_time >= part_time);
	CHECK(outer.end_frame(now) == outer_time);
	CHECK(inner.end_frame(now) == 0ns);
	CHECK(part.end_frame(now) == part_time);

	// The outer one closed, the inner one counts on its own; a span stops once
	perf::Span alone(inner);
	spin(50us);
	const std::chrono::nanoseconds alone_time = alone.stop();
	CHECK(alone.stop() == alone_time);
	CHECK(inner.end_frame(now) == alone_time);

	// A span with no section only measures: a total inside it still counts
	{
		perf::Span measured(nullptr);
		perf::Span counted(inner);
		spin(10us);
		const std::chrono::nanoseconds counted_time = counted.stop();
		CHECK(measured.stop() >= counted_time);
		CHECK(inner.end_frame(now) == counted_time);
	}
}

TEST_CASE("A thread's total sums its totals' frames, not its parts' nor another thread's", "[core][perf]")
{
	perf::Section& first = perf::section("test.render.first", perf::Kind::total, perf::Thread::render);
	CHECK(&perf::section("test.render.first", perf::Kind::part, perf::Thread::game) == &first);
	CHECK(first.kind() == perf::Kind::total);
	CHECK(first.thread() == perf::Thread::render);
	perf::Section& second = perf::section("test.render.second", perf::Kind::total, perf::Thread::render);
	perf::Section& part = perf::section("test.render.part", perf::Kind::part, perf::Thread::render);
	perf::Section& elsewhere = perf::section("test.game.total", perf::Kind::total, perf::Thread::game);

	const perf::Clock::time_point start = perf::Clock::now();
	perf::end_frame(perf::Thread::render, start);
	first.add(1ms);
	second.add(2ms);
	part.add(4ms);
	elsewhere.add(8ms);
	perf::end_frame(perf::Thread::render, start + 1s);

	CHECK(perf::thread_total(perf::Thread::render) == perf::Figures{ 1500us, 3ms });
	CHECK(first.last() == perf::Figures{ 500us, 1ms });
	CHECK(part.last() == perf::Figures{ 2ms, 4ms });
	CHECK(elsewhere.end_frame(start) == 8ms);

	const std::vector<perf::Listed> listed = perf::list();
	const auto found = std::ranges::find(listed, "test.render.part", &perf::Listed::name);
	REQUIRE(found != listed.end());
	CHECK(found->kind == perf::Kind::part);
	CHECK(found->thread == perf::Thread::render);
	CHECK(found->last == perf::Figures{ 2ms, 4ms });
	CHECK(std::ranges::find(listed, "test.render.first", &perf::Listed::name) < found);
}

TEST_CASE("A frame's end gives its total and, asked, each section with time in it, the longest first", "[core][perf]")
{
	perf::Section& total = perf::section("test.frame.total", perf::Kind::total, perf::Thread::render);
	perf::Section& part = perf::section("test.frame.part", perf::Kind::part, perf::Thread::render);
	perf::Section& idle = perf::section("test.frame.idle", perf::Kind::total, perf::Thread::render);
	const perf::Clock::time_point start = perf::Clock::now();
	perf::end_frame(perf::Thread::render, start);

	total.add(2ms);
	part.add(3ms);
	std::vector<perf::FrameSection> sections{ { "stale", 1ms } };
	CHECK(perf::end_frame(perf::Thread::render, start + 10ms, &sections) == 2ms);
	// Every section of this thread with time, a part too; an idle one left out
	const auto named = [&](std::string_view name)
	{
		return std::ranges::find(sections, name, &perf::FrameSection::name) != sections.end();
	};
	CHECK(named("test.frame.total"));
	CHECK(named("test.frame.part"));
	CHECK_FALSE(named("test.frame.idle"));
	CHECK_FALSE(named("stale"));
	CHECK(std::ranges::is_sorted(sections, std::ranges::greater{}, &perf::FrameSection::time));
	CHECK(std::ranges::find(sections, "test.frame.part", &perf::FrameSection::name)
		  < std::ranges::find(sections, "test.frame.total", &perf::FrameSection::name));

	// Not asked: the total alone
	idle.add(1ms);
	CHECK(perf::end_frame(perf::Thread::render, start + 20ms) == 1ms);
}

TEST_CASE("A second's figures read on another thread are a pair from one second", "[core][perf]")
{
	perf::Section section("test", perf::Kind::part, perf::Thread::render);
	constexpr int seconds = 20000;
	std::atomic<bool> done = false;
	std::thread writer(
		[&]
		{
			// Every frame of a second alike, so each second's mean is its worst
			perf::Clock::time_point now = perf::Clock::now();
			section.add(1ns);
			section.end_frame(now);
			for (int i = 1; i <= seconds; ++i)
			{
				now += 1s;
				section.add(std::chrono::nanoseconds(i));
				section.end_frame(now);
			}
			done.store(true);
		});
	bool paired = true;
	while (!done.load())
	{
		const perf::Figures last = section.last();
		paired = paired && last.mean == last.worst;
	}
	writer.join();
	CHECK(paired);
	CHECK(section.last() == perf::Figures{ std::chrono::nanoseconds(seconds), std::chrono::nanoseconds(seconds) });
}

TEST_CASE(
	"A rate is a total's growth since the last roll over the time between, once a second has passed", "[core][perf]")
{
	perf::Rate rate;
	const perf::Clock::time_point start = perf::Clock::now();
	rate.roll(100, start);
	CHECK(rate.per_second() == 0);
	rate.roll(400, start + 999ms);
	CHECK(rate.per_second() == 0); // not a second yet
	rate.roll(600, start + 1s);
	CHECK(rate.per_second() == 500);
	rate.roll(700, start + 1500ms);
	CHECK(rate.per_second() == 500); // kept until a second has passed again
	rate.roll(1200, start + 2500ms);
	CHECK(rate.per_second() == 400); // 600 over a second and a half

	// An hour without a roll: its whole growth at once, no overflow
	rate.roll(1200 + 3'600'000'000'000, start + 2500ms + 1h);
	CHECK(rate.per_second() == 1'000'000'000);
}

TEST_CASE("The budgets: the game thread's mean and worst, the overlay's mean by the menu, a link's by the battle",
	"[core][perf]")
{
	constexpr const perf::Budgets& budgets = perf::budgets;
	CHECK_FALSE(budgets.game_thread_over({ 500us, 2ms }));
	CHECK(budgets.game_thread_over({ 501us, 1ms }));
	CHECK(budgets.game_thread_over({ 100us, 2001us }));

	CHECK_FALSE(budgets.overlay_over({ 300us, 5ms }, false)); // its worst frame is not held to it
	CHECK(budgets.overlay_over({ 301us, 0ns }, false));
	CHECK_FALSE(budgets.overlay_over({ 1ms, 0ns }, true));
	CHECK(budgets.overlay_over({ 1001us, 0ns }, true));

	CHECK(budgets.link(false) == 32 * 1024);
	CHECK(budgets.link(true) == 48 * 1024);
}

TEST_CASE("A thread's last second is numbered, so a reader takes each once and sees one it missed", "[core][perf]")
{
	perf::Section& ticks = perf::section("test.game.seconds", perf::Kind::total, perf::Thread::game);
	const perf::Second before = perf::last_second(perf::Thread::game);
	const perf::Clock::time_point start = perf::Clock::now();
	perf::end_frame(perf::Thread::game, start);
	ticks.add(3ms);
	perf::end_frame(perf::Thread::game, start + 500ms);
	CHECK(perf::last_second(perf::Thread::game) == before); // not a whole second yet

	ticks.add(1ms);
	perf::end_frame(perf::Thread::game, start + 1s);
	const perf::Second first = perf::last_second(perf::Thread::game);
	CHECK(first.number == before.number + 1);
	CHECK(first.figures == perf::Figures{ 4'000'000ns / 3, 3ms });
	CHECK(first.figures == perf::thread_total(perf::Thread::game));

	ticks.add(2ms);
	perf::end_frame(perf::Thread::game, start + 2s);
	ticks.add(5ms);
	perf::end_frame(perf::Thread::game, start + 3s);
	const perf::Second third = perf::last_second(perf::Thread::game);
	CHECK(third.number == first.number + 2); // the second between was not read
	CHECK(third.figures == perf::Figures{ 5ms, 5ms });
}
