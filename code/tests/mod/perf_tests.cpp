// The budgets in the log (mod/perf.cpp, compiled in): the minute's line and the warnings, from samples.
#include "perf.hpp"

#include <e33/game/coop.hpp>
#include <e33/net/session.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace e33;
using namespace std::chrono_literals;
using core::perf::Figures;
using mod::perf::Line;
using Row = game::ReplicationView::TrafficRow;

namespace
{

// The sample of the game thread's second `second` after `start`, the overlay presenting every second
mod::perf::Sample at(core::perf::Clock::time_point start, int second, mod::perf::Sample sample)
{
	sample.now = start + std::chrono::seconds(second);
	sample.game.number = static_cast<std::uint64_t>(second) + 1;
	sample.render.number = static_cast<std::uint64_t>(second) + 1;
	return sample;
}

mod::perf::Sample walking()
{
	mod::perf::Sample sample;
	sample.settled = true;
	sample.game.figures = { 200us, 1ms };
	sample.render.figures = { 40us, 300us };
	sample.links = { { .peer = 1, .name = "Bob" } };
	sample.traffic = { { "core", std::nullopt, {}, { 16, 16 } }, { "battle", std::nullopt, {}, {} },
		{ "inventory", std::nullopt, {}, {} }, { "avatars", std::uint8_t{ 3 }, {}, { 5880, 5800 } } };
	sample.sections = { { "ticks", core::perf::Kind::total, core::perf::Thread::game, { 650us, 2300us } },
		{ "hooks", core::perf::Kind::total, core::perf::Thread::game, { 50us, 1950us } },
		{ "coop.avatars", core::perf::Kind::part, core::perf::Thread::game, { 400us, 1900us } },
		{ "coop.battle", core::perf::Kind::part, core::perf::Thread::game, { 100us, 300us } },
		{ "overlay", core::perf::Kind::total, core::perf::Thread::render, { 400us, 900us } } };
	return sample;
}

} // namespace

TEST_CASE("the log's minute line: the judged seconds' figures, each link's and the replicator's largest", "[mod][perf]")
{
	const core::perf::Clock::time_point start = core::perf::Clock::now();
	mod::perf::Log log;
	mod::perf::Sample sample = walking();
	const auto second = [&](int at_second)
	{
		// A load at 20, its last frames (the arrival's snapshot, a transfer's tail) in 21, which ends settled: neither
		// second's figures nor bytes count
		sample.links[0].sent = 6000ull * at_second + (at_second >= 21 ? 100'000 : 0);
		sample.links[0].received = 5000ull * at_second;
		// The round trip as the last second has it; the resends of every second, judged or not
		sample.links[0].rtt_us = 30'000 + static_cast<std::uint32_t>(at_second) * 100;
		sample.links[0].rto_us = 75'500;
		sample.links[0].resends = 1000 + static_cast<std::uint64_t>(at_second) / 4;
		sample.traffic[0].total = { 10ull * at_second, 10ull * at_second };
		sample.traffic[1].total = { 100ull * at_second, 0 };
		sample.traffic[3].total = { 5880ull * at_second, 5800ull * at_second };
		sample.game.figures = at_second == 10   ? Figures{ 300us, 1500us }
							  : at_second == 21 ? Figures{ 900us, 30ms }
												: Figures{ 200us, 1ms };
		sample.settled = at_second != 20;
		return log.second(at(start, at_second, sample));
	};

	CHECK(second(0).empty()); // the minute starts
	for (int at_second = 1; at_second < 60; ++at_second)
	{
		CHECK(second(at_second).empty());
	}
	// 58 judged seconds: (57 * 200 + 300) / 58 us
	CHECK(second(60)
		  == std::vector<Line>{ { false,
			  "perf: the last minute: the game thread 201 us mean, 1500 us worst; the overlay 40 us mean, 300 us "
			  "worst; the link with Bob 5.9 KiB/s out, 4.9 KiB/s in, RTT 36 ms (RTO 75), 15 resends; the replicator's "
			  "largest, out and in: stream 3 "
			  "(avatars) 5880 and 5800 B/s, battle 100 and 0 B/s, core 10 and 10 B/s; 0 s over a budget, 2 of 60 s "
			  "not judged" } });

	// The next minute counts from there
	for (int at_second = 61; at_second < 120; ++at_second)
	{
		CHECK(second(at_second).empty());
	}
	const std::vector<Line> next = second(120);
	REQUIRE(next.size() == 1);
	CHECK(next.front().text.ends_with("; 0 s over a budget, 0 of 60 s not judged"));

	// Out of a session and back: the first second only starts the minute
	log.reset();
	CHECK(second(130).empty());
	CHECK(second(189).empty());
	CHECK(second(190).size() == 1);
}

TEST_CASE("the log's minute line: the world enemies' new samples a second by what made them new", "[mod][perf]")
{
	const core::perf::Clock::time_point start = core::perf::Clock::now();
	mod::perf::Log log;
	mod::perf::Sample sample = walking();
	const auto second = [&](int at_second)
	{
		return log.second(at(start, at_second, sample));
	};
	const auto samples = [](const std::vector<Line>& lines)
	{
		REQUIRE(lines.size() == 1);
		const std::string& text = lines.front().text;
		const std::size_t from = text.find("the world enemies'");
		return from == std::string::npos ? std::string() : text.substr(from, text.find(';', from) - from);
	};

	sample.enemy_samples = { 7, 100, 200, 300, 400 };
	CHECK(second(0).empty()); // the minute starts
	sample.enemy_samples = { 7 + 6, 100 + 60, 200 + 600, 300 + 30, 400 + 6000 };
	CHECK(samples(second(60))
		  == "the world enemies' new samples a second: 0.1 first, 1.0 discrete, 10.0 moved, 0.5 turned, 100.0 "
			 "montage");
	// None written in the next minute: no part
	CHECK(samples(second(120)).empty());
}

TEST_CASE(
	"a second over a budget warns at most once a minute, naming what passed; one not judged never warns", "[mod][perf]")
{
	const core::perf::Clock::time_point start = core::perf::Clock::now();
	mod::perf::Log log;
	mod::perf::Sample sample = walking();
	sample.traffic[3].rate = { 40000, 0 };
	const Figures fine{ 200us, 1ms };
	const Figures heavy{ 700us, 2500us };
	const Figures worst_only{ 100us, 2100us };
	std::uint64_t sent = 0;
	std::vector<std::pair<int, std::vector<Line>>> logged;
	for (int at_second = 0; at_second <= 130; ++at_second)
	{
		sample.game.figures = at_second >= 5 && at_second <= 8 ? heavy : at_second == 65 ? worst_only : fine;
		sample.settled = at_second != 7; // a load, its last frames in 8
		// 40,960 bytes in a second: over 32 KiB
		sent += (at_second >= 6 && at_second <= 8) || at_second == 127 ? 40960 : 1000;
		sample.links[0].sent = sent;
		std::vector<Line> lines = log.second(at(start, at_second, sample));
		if (!lines.empty())
		{
			logged.emplace_back(at_second, std::move(lines));
		}
	}

	// 6 over and 7 and 8 not judged, not logged; 65 and 127 a minute after the last warning
	REQUIRE(logged.size() == 5);
	CHECK(
		logged[0]
		== std::pair<int, std::vector<Line>>{ 5,
			{ { true, "perf: over budget: the game thread 700 us mean, 2500 us worst (the budget 500 and 2000 us); its "
					  "largest, mean and worst: ticks 650 and 2300 us, coop.avatars 400 and 1900 us, coop.battle 100 "
					  "and 300 us" } } });
	CHECK(logged[1].first == 60);
	REQUIRE(logged[1].second.size() == 1);
	CHECK(logged[1].second.front().text.ends_with("; 2 s over a budget, 2 of 60 s not judged"));
	// Only the worst frame passed: its largest by the worst
	CHECK(
		logged[2]
		== std::pair<int, std::vector<Line>>{ 65,
			{ { true, "perf: over budget: the game thread 100 us mean, 2100 us worst (the budget 500 and 2000 us); its "
					  "largest, mean and worst: ticks 650 and 2300 us, hooks 50 and 1950 us, coop.avatars 400 and 1900 "
					  "us" } } });
	CHECK(logged[3].first == 120);
	REQUIRE(logged[3].second.size() == 1);
	CHECK(logged[3].second.front().text.ends_with("; 1 s over a budget, 0 of 60 s not judged"));
	CHECK(logged[4]
		  == std::pair<int, std::vector<Line>>{ 127,
			  { { true,
				  "perf: over budget: the link with Bob 40.0 KiB/s out, 0.0 KiB/s in (the budget 32 KiB/s "
				  "exploring); the replicator's largest, out and in: stream 3 (avatars) 40000 and 0 B/s, core 16 and "
				  "16 B/s, battle 0 and 0 B/s" } } });
}

TEST_CASE(
	"the overlay is held to the open menu's budget in a second it showed in, and a link to the battle's", "[mod][perf]")
{
	const core::perf::Clock::time_point start = core::perf::Clock::now();
	mod::perf::Log log;
	mod::perf::Sample sample = walking();
	sample.traffic.clear();
	sample.render.figures = { 400us, 900us };
	sample.menu_frames = 60;
	CHECK(log.second(at(start, 0, sample)).empty());
	sample.menu_frames = 120;
	CHECK(log.second(at(start, 1, sample)).empty()); // 400 us is within the open menu's 1 ms
	// Closed at 1: the render second judged at 2 began before it, and the menu showed then
	CHECK(log.second(at(start, 2, sample)).empty());
	CHECK(log.second(at(start, 3, sample))
		  == std::vector<Line>{ { true,
			  "perf: over budget: the overlay 400 us mean (the budget 300 us, the menu closed); its largest, mean and "
			  "worst: overlay 400 and 900 us" } });

	// Opened and closed between two samples: shown all the same
	log.reset();
	CHECK(log.second(at(start, 10, sample)).empty());
	sample.menu_frames = 130;
	CHECK(log.second(at(start, 11, sample)).empty());

	// No Present in the second: no overlay figures to judge
	log.reset();
	sample.render.figures = { 0us, 0us };
	CHECK(log.second(at(start, 14, sample)).empty());
	mod::perf::Sample still = at(start, 15, sample);
	still.render.number = 15; // the start's
	still.render.figures = { 900us, 900us };
	CHECK(log.second(still).empty());

	// 40 KiB in a second: within a battle's 48 KiB
	log.reset();
	CHECK(log.second(at(start, 20, sample)).empty());
	sample.battle = true;
	sample.links[0].sent = 40960;
	CHECK(log.second(at(start, 21, sample)).empty());
	sample.battle = false;
	sample.links[0].sent = 2 * 40960;
	const std::vector<Line> link = log.second(at(start, 22, sample));
	REQUIRE(link.size() == 1);
	CHECK(link.front().text.starts_with(
		"perf: over budget: the link with Bob 40.0 KiB/s out, 0.0 KiB/s in (the budget 32 KiB/s exploring)"));
}

TEST_CASE("a link begun again under its peer gives no rate in that second", "[mod][perf]")
{
	const core::perf::Clock::time_point start = core::perf::Clock::now();
	mod::perf::Log log;
	mod::perf::Sample sample = walking();
	sample.traffic.clear();
	std::uint64_t sent = 100'000;
	for (int at_second = 0; at_second < 60; ++at_second)
	{
		// The client's return after a drop: a new link, counting from zero
		sent = at_second == 3 ? 200 : sent + 1000;
		sample.links[0].sent = sent;
		// 5 resends on the old link, 2 when the new one starts, then 1 a second on
		sample.links[0].resends = at_second < 3 ? 50 + 5 * static_cast<std::uint64_t>(at_second)
												: static_cast<std::uint64_t>(at_second) - 1;
		CHECK(log.second(at(start, at_second, sample)).empty());
	}
	sample.links[0].sent = sent + 1000;
	sample.links[0].resends = 60;
	const std::vector<Line> minute = log.second(at(start, 60, sample));
	REQUIRE(minute.size() == 1);
	// 59 judged seconds of 1,000 bytes
	CHECK(minute.front().text.find("the link with Bob 1.0 KiB/s out, 0.0 KiB/s in, RTT 0 ms (RTO 0), 70 resends;")
		  != std::string::npos);

	// A link that went is not in the next minute's line
	sample.links.clear();
	for (int at_second = 61; at_second < 120; ++at_second)
	{
		CHECK(log.second(at(start, at_second, sample)).empty());
	}
	const std::vector<Line> next = log.second(at(start, 120, sample));
	REQUIRE(next.size() == 1);
	CHECK(next.front().text.find("Bob") == std::string::npos);
}

TEST_CASE("a second is judged with every client in the host's game, nothing paused and no transfer", "[mod][perf]")
{
	game::CoopView coop;
	net::SessionView session;
	CHECK_FALSE(mod::perf::settled(coop, session)); // no session

	coop.role = game::CoopView::Role::host;
	CHECK(mod::perf::settled(coop, session)); // alone
	coop.players
		= { { .id = 1, .state = game::HostState::in_game }, { .id = 2, .state = game::HostState::out_of_sync } };
	CHECK(mod::perf::settled(coop, session));
	coop.players[1].state = game::HostState::loading; // a join or a resync
	CHECK_FALSE(mod::perf::settled(coop, session));
	coop.players[1].state = game::HostState::in_game;
	coop.paused = true;
	CHECK_FALSE(mod::perf::settled(coop, session));
	coop.paused = false;
	session.blobs.push_back({ .id = 4, .peer = 2, .outgoing = true, .total = 1000, .done = {} });
	CHECK_FALSE(mod::perf::settled(coop, session));
	session.blobs.clear();

	coop = {};
	coop.role = game::CoopView::Role::client;
	coop.state = game::ClientState::in_game;
	CHECK(mod::perf::settled(coop, session));
	coop.paused = true; // held while other players load
	CHECK_FALSE(mod::perf::settled(coop, session));
	coop.paused = false;
	for (const game::ClientState state : { game::ClientState::waiting, game::ClientState::loading,
			 game::ClientState::checking, game::ClientState::leaving })
	{
		coop.state = state;
		CHECK_FALSE(mod::perf::settled(coop, session));
	}
}

TEST_CASE("the links: the host's one per client, a client's own named after the host", "[mod][perf]")
{
	const auto stats = [](std::uint64_t sent, std::uint64_t received)
	{
		auto link = std::make_shared<net::LinkStats>();
		link->bytes_sent = sent;
		link->bytes_received = received;
		return std::shared_ptr<const net::LinkStats>(std::move(link));
	};

	net::SessionView client;
	client.players = { { .id = 0, .name = "Ann", .is_host = true, .link = {} },
		{ .id = 1, .name = "Bob", .is_local = true, .link = stats(10, 20) }, { .id = 2, .name = "Cid", .link = {} } };
	CHECK(mod::perf::links(client)
		  == std::vector<mod::perf::Link>{ { .peer = 0, .name = "Ann", .sent = 10, .received = 20 } });

	net::SessionView host;
	host.players = { { .id = 0, .name = "Ann", .is_host = true, .is_local = true, .link = {} },
		{ .id = 1, .name = "Bob", .link = stats(30, 40) }, { .id = 2, .name = "Cid", .link = stats(50, 60) } };
	CHECK(mod::perf::links(host)
		  == std::vector<mod::perf::Link>{ { .peer = 1, .name = "Bob", .sent = 30, .received = 40 },
			  { .peer = 2, .name = "Cid", .sent = 50, .received = 60 } });
}
