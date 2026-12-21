#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace e33::core::perf
{

using Clock = std::chrono::steady_clock;

// The thread whose frames a section's time is cut into
enum class Thread : std::uint8_t
{
	game, // from one engine loop tick to the next
	render, // one Present
};

enum class Kind : std::uint8_t
{
	// Counted only when no other total's span is open on its thread, so work nested in another total's counts once
	total,
	// Always counted: a breakdown of a total's time, never added to one
	part,
};

struct Figures
{
	std::chrono::nanoseconds mean{}; // per frame, over one second
	std::chrono::nanoseconds worst{}; // that second's longest frame

	friend bool operator==(const Figures&, const Figures&) = default;
};

// Provisional Release targets for two players outside loads, joins and resyncs.
struct Budgets
{
	Figures game_thread; // the mod's time per frame on the game thread: a second's mean, and its worst frame
	std::chrono::nanoseconds overlay_closed; // the overlay's frame, a second's mean, with the menu closed
	std::chrono::nanoseconds overlay_open;
	std::uint64_t link_exploring; // bytes a second on each link, each way, outside a snapshot's or a save's transfer
	std::uint64_t link_battle; // the same in a shared battle

	[[nodiscard]] constexpr bool game_thread_over(const Figures& figures) const noexcept
	{
		return figures.mean > game_thread.mean || figures.worst > game_thread.worst;
	}
	[[nodiscard]] constexpr bool overlay_over(const Figures& figures, bool menu_open) const noexcept
	{
		return figures.mean > (menu_open ? overlay_open : overlay_closed);
	}
	[[nodiscard]] constexpr std::uint64_t link(bool battle) const noexcept
	{
		return battle ? link_battle : link_exploring;
	}
};

inline constexpr Budgets budgets{ .game_thread = { std::chrono::microseconds(500), std::chrono::milliseconds(2) },
	.overlay_closed = std::chrono::microseconds(300),
	.overlay_open = std::chrono::milliseconds(1),
	.link_exploring = 32 * 1024,
	.link_battle = 48 * 1024 };

// A game-thread frame this long or longer is named in the log with what the mod did in it
inline constexpr std::chrono::milliseconds slow_frame{ 50 };

// The time added to it in frames, the frames in seconds. add() and end_frame() on its thread, or serialized with it;
// last() from any thread.
class Section
{
public:
	Section(std::string name, Kind kind, Thread thread);

	Section(const Section&) = delete;
	Section& operator=(const Section&) = delete;

	void add(std::chrono::nanoseconds time) noexcept;
	// Ends the frame at `now`. A second after the first frame's end, the second's figures are published and the next
	// begins. Returns the frame's time.
	std::chrono::nanoseconds end_frame(Clock::time_point now) noexcept;
	// The last whole second's figures; zero before the first
	[[nodiscard]] Figures last() const noexcept;
	// The whole seconds so far
	[[nodiscard]] std::uint64_t seconds() const noexcept
	{
		return m_seconds.load(std::memory_order_acquire);
	}

	[[nodiscard]] const std::string& name() const noexcept
	{
		return m_name;
	}
	[[nodiscard]] Kind kind() const noexcept
	{
		return m_kind;
	}
	[[nodiscard]] Thread thread() const noexcept
	{
		return m_thread;
	}

private:
	std::string m_name;
	Kind m_kind;
	Thread m_thread;
	std::chrono::nanoseconds m_frame{};
	std::chrono::nanoseconds m_second{};
	std::chrono::nanoseconds m_worst{};
	std::uint32_t m_frames = 0;
	bool m_started = false;
	Clock::time_point m_second_start;
	// The mean in the low half and the worst in the high half, in nanoseconds: one value, so a reader gets a pair
	std::atomic<std::uint64_t> m_last = 0;
	std::atomic<std::uint64_t> m_seconds = 0;
};

// Times a span of work into a section, on the section's thread. A null section only measures.
class Span
{
public:
	explicit Span(Section* section) noexcept;
	explicit Span(Section& section) noexcept : Span(&section)
	{}
	~Span()
	{
		stop();
	}

	Span(const Span&) = delete;
	Span& operator=(const Span&) = delete;

	// Ends the span the first time; returns its time
	std::chrono::nanoseconds stop() noexcept;

private:
	Section* m_section;
	Clock::time_point m_start;
	bool m_counts = false;
	bool m_open = true;
	std::chrono::nanoseconds m_time{};
};

// The section registered under `name`, made by the first call with its kind and thread; it lives to the process's end
[[nodiscard]] Section& section(std::string_view name, Kind kind, Thread thread);

// A section's time in one frame
struct FrameSection
{
	std::string_view name; // the section's, which lives to the process's end
	std::chrono::nanoseconds time{};
	friend bool operator==(const FrameSection&, const FrameSection&) = default;
};

// Ends the frame of every registered section of `thread` and the thread's own total, and returns that total. On that
// thread. `sections`, when given, gets each section with time in the frame, the longest first.
std::chrono::nanoseconds end_frame(
	Thread thread, Clock::time_point now = Clock::now(), std::vector<FrameSection>* sections = nullptr);

// The thread's measured time per frame, its totals summed, over the last whole second. Any thread.
[[nodiscard]] Figures thread_total(Thread thread);

// A thread's total over one whole second, numbered from 1 in the order the seconds ended
struct Second
{
	std::uint64_t number = 0; // 0 before the first
	Figures figures;
	friend bool operator==(const Second&, const Second&) = default;
};
// The thread's last whole second, its number and figures of one second. A reader keeping the number takes each second
// once, and tells one it missed by the gap. Any thread.
[[nodiscard]] Second last_second(Thread thread);

struct Listed
{
	std::string name;
	Kind kind;
	Thread thread;
	Figures last;
};
// Every registered section, in the order they were made. Any thread.
[[nodiscard]] std::vector<Listed> list();

// A total that never falls, as a growth per second: at a roll a second or more after the last, the growth since over
// the time between. One owner rolls and reads it.
class Rate
{
public:
	void roll(std::uint64_t total, Clock::time_point now) noexcept;
	[[nodiscard]] std::uint64_t per_second() const noexcept
	{
		return m_per_second;
	}

private:
	bool m_started = false;
	Clock::time_point m_since;
	std::uint64_t m_base = 0;
	std::uint64_t m_per_second = 0;
};

} // namespace e33::core::perf
