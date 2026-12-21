#pragma once

#include <e33/core/perf.hpp>
#include <e33/game/replication_view.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace e33::net
{
class Session;
struct SessionView;
} // namespace e33::net

namespace e33::game
{
class Coop;
struct CoopView;
} // namespace e33::game

// The budgets in the log: while in a session, a line a minute with the minute's figures, and a warning at most once a
// minute when a second passes a budget, naming what passed.
namespace e33::mod::perf
{

// This machine's link with one peer
struct Link
{
	std::uint8_t peer = 0;
	std::string name; // the peer's
	std::uint64_t sent = 0; // bytes since the link began
	std::uint64_t received = 0;
	std::uint64_t resends = 0; // since the link began
	std::uint32_t rtt_us = 0; // smoothed, now
	std::uint32_t rto_us = 0;
	friend bool operator==(const Link&, const Link&) = default;
};

// One second of the game thread's, as the mod sees it at its end
struct Sample
{
	core::perf::Clock::time_point now;
	core::perf::Second game;
	core::perf::Second render;
	std::uint64_t menu_frames = 0; // the overlay's frames with the menu showing, so far
	bool battle = false; // a shared battle: the links are held to the battle's budget
	bool settled = false; // outside a load, a join, a resync and a transfer
	std::vector<Link> links;
	std::vector<game::ReplicationView::TrafficRow> traffic;
	std::array<std::uint64_t, 5> enemy_samples{}; // so far, ReplicationView's enemy_samples_by_change
	std::vector<core::perf::Listed> sections; // for the warning's names
};

struct Line
{
	bool warn = false;
	std::string text;
	friend bool operator==(const Line&, const Line&) = default;
};

// Whether the views are settled: in a session, every client in the host's game and none getting it, the host's game not
// paused for a load, no snapshot or save in flight.
[[nodiscard]] bool settled(const game::CoopView& coop, const net::SessionView& session);

// The session view's links: the host's one per client, a client's own named after the host.
[[nodiscard]] std::vector<Link> links(const net::SessionView& session);

class Log
{
public:
	// The lines a game-thread second gives: a warning, the minute's line, both or neither. The first second after a
	// start only starts the minute. A second is judged when settled at its start and its end: a load's or a join's last
	// frames (the arrival's snapshot and hashes, a transfer's tail) fall in the first second that ends settled.
	[[nodiscard]] std::vector<Line> second(const Sample& sample);
	// Out of a session: the next second starts afresh
	void reset();

private:
	// A thread's judged seconds of the minute
	struct Seconds
	{
		std::chrono::nanoseconds means{};
		std::chrono::nanoseconds worst{};
		std::uint32_t count = 0;
	};
	struct Kept
	{
		std::string name;
		std::uint64_t sent = 0; // at the last second
		std::uint64_t received = 0;
		std::uint64_t judged_sent = 0; // the minute's judged seconds' bytes
		std::uint64_t judged_received = 0;
		std::chrono::nanoseconds judged_time{};
		std::uint64_t resends = 0; // at the last second
		std::uint64_t minute_resends = 0;
		std::uint32_t rtt_us = 0; // at the last second
		std::uint32_t rto_us = 0;
	};

	void start(const Sample& sample);
	[[nodiscard]] std::string minute_text(const Sample& sample) const;

	bool m_started = false;
	core::perf::Clock::time_point m_minute_start;
	core::perf::Clock::time_point m_last;
	std::optional<core::perf::Clock::time_point> m_warned;
	bool m_settled = false; // at the last sample
	std::uint64_t m_render_number = 0;
	std::uint64_t m_menu_frames = 0; // at the last sample
	std::uint64_t m_menu_frames_before = 0; // at the sample before it
	Seconds m_game;
	Seconds m_render;
	std::map<std::uint8_t, Kept> m_links;
	std::map<std::string, game::ReplicationView::Bytes> m_traffic; // each row's totals at the minute's start
	std::array<std::uint64_t, 5> m_enemy_samples{}; // at the minute's start
	std::uint32_t m_seconds = 0;
	std::uint32_t m_unjudged = 0;
	std::uint32_t m_over = 0;
};

// Logs the budgets at each game-thread second while the game layer is in a session. Called once from E33Init; the
// session and the game layer live as long as the process.
void install(net::Session& session, game::Coop& coop, std::function<std::uint64_t()> menu_frames);

} // namespace e33::mod::perf
