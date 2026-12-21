// The bug report's parts that need no game (mod/bug_report.cpp, compiled in).
#include "bug_report.hpp"
#include "temp_dir.hpp"

#include <e33/game/battle_view.hpp>
#include <e33/game/coop.hpp>
#include <e33/net/session.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace e33;
using e33::tests::TempDir;
namespace report = e33::mod::bug_report;

namespace
{

namespace fs = std::filesystem;
using namespace std::chrono_literals;

void write(const fs::path& path, fs::file_time_type::duration age, fs::file_time_type now)
{
	fs::create_directories(path.parent_path());
	std::ofstream(path, std::ios::binary) << "x";
	fs::last_write_time(path, now - age);
}

std::vector<std::string> names(const std::vector<report::Pick>& picks)
{
	std::vector<std::string> out;
	for (const report::Pick& pick : picks)
	{
		out.push_back(pick.name);
	}
	return out;
}

net::PlayerView player(net::PlayerId id, std::string name, bool host, bool local, bool away)
{
	net::PlayerView view;
	view.id = id;
	view.name = std::move(name);
	view.is_host = host;
	view.is_local = local;
	view.away = away;
	return view;
}

bool contains(std::string_view text, std::string_view part)
{
	return text.find(part) != std::string_view::npos;
}

} // namespace

TEST_CASE("a log over the limit keeps its first lines and its last bytes from a line's start", "[mod][bug_report]")
{
	std::string text;
	for (int i = 0; i < 20; ++i)
	{
		text += std::format("line{:02}\n", i); // 7 bytes each
	}
	CHECK(report::cut_log(text, 140, 2) == text);

	// The last 30 bytes start inside line15: the tail starts at line16
	CHECK(report::cut_log(text, 30, 2) == "line00\nline01\n… 98 bytes cut …\nline16\nline17\nline18\nline19\n");
	// The last 35 bytes start at line15 itself
	CHECK(report::cut_log(text, 35, 2) == "line00\nline01\n… 91 bytes cut …\nline15\nline16\nline17\nline18\nline19\n");
	// The head and the tail meet: nothing to cut
	CHECK(report::cut_log(text, 130, 5) == text);
}

TEST_CASE("a report takes the newest logs, dumps and debug files of the last 7 days", "[mod][bug_report]")
{
	TempDir dir;
	const fs::path& root = dir.path();
	const auto now = fs::file_time_type::clock::now();
	const fs::path own = root / L"logs" / L"E33AyoOnline-own.log";
	write(own, 3h, now); // not this process's newest: it comes first anyway
	for (int i = 1; i <= 7; ++i)
	{
		write(root / L"logs" / std::format(L"E33AyoOnline-l{}.log", i), std::chrono::hours(i), now);
	}
	write(root / L"logs" / L"E33AyoOnline-old.log", 8 * 24h, now);
	for (int i = 1; i <= 5; ++i)
	{
		write(root / L"crashes" / std::format(L"E33AyoOnline-d{}.dmp", i), std::chrono::hours(i), now);
	}
	write(root / L"crashes" / L"E33AyoOnline-old.dmp", 8 * 24h, now);
	// d1's log is older than 7 days, d2's is among the newest already
	write(root / L"logs" / L"E33AyoOnline-d1.log", 9 * 24h, now);
	fs::copy_file(root / L"logs" / L"E33AyoOnline-l1.log", root / L"logs" / L"E33AyoOnline-d2.log");
	fs::last_write_time(root / L"logs" / L"E33AyoOnline-d2.log", now - 30min);

	write(root / L"debug" / L"names-old.txt", 2h, now);
	write(root / L"debug" / L"names-new.txt", 1h, now);
	write(root / L"debug" / L"snapshot-3.sav", 1h, now);
	write(root / L"debug" / L"build-check-23765773-20261020-101010.txt", 90min, now);
	for (int i = 1; i <= 22; ++i)
	{
		write(root / L"debug" / std::format(L"desync-{:02}-host.sav", i), std::chrono::minutes(100 + i), now);
	}
	write(root / L"Config.toml", 1h, now);

	const std::vector<std::string> picked = names(report::pick_files(root, own, now));
	std::vector<std::string> expected{
		"logs/E33AyoOnline-own.log",
		"logs/E33AyoOnline-d2.log",
		"logs/E33AyoOnline-l1.log",
		"logs/E33AyoOnline-l2.log",
		"logs/E33AyoOnline-l3.log",
		"logs/E33AyoOnline-l4.log",
		"crashes/E33AyoOnline-d1.dmp",
		"logs/E33AyoOnline-d1.log",
		"crashes/E33AyoOnline-d2.dmp",
		"crashes/E33AyoOnline-d3.dmp",
		"crashes/E33AyoOnline-d4.dmp",
		"debug/names-new.txt",
		"debug/build-check-23765773-20261020-101010.txt",
	};
	for (int i = 1; i <= 18; ++i)
	{
		expected.push_back(std::format("debug/desync-{:02}-host.sav", i));
	}
	expected.push_back("Config.toml");
	CHECK(picked == expected);

	const auto picks = report::pick_files(root, own, now);
	CHECK(std::ranges::all_of(picks,
		[](const report::Pick& pick)
		{
			return pick.log == pick.name.starts_with("logs/");
		}));
}

TEST_CASE("a report with no log of its own and no folders holds what there is", "[mod][bug_report]")
{
	TempDir dir;
	const auto now = fs::file_time_type::clock::now();
	CHECK(report::pick_files(dir.path(), {}, now).empty());
	write(dir.path() / L"logs" / L"E33AyoOnline-a.log", 1h, now);
	CHECK(names(report::pick_files(dir.path(), {}, now)) == std::vector<std::string>{ "logs/E33AyoOnline-a.log" });
}

TEST_CASE("a report's file is named by its local time", "[mod][bug_report]")
{
	CHECK(report::report_name({ 2026, 10, 20, 13, 5, 9, 412 }) == L"bug-report-2026-10-20_13-05-09.zip");
}

TEST_CASE("report.txt names the build, the session, the game, the battle and the files", "[mod][bug_report]")
{
	net::SessionView session;
	session.status = net::Status::connected;
	session.transport = net::TransportKind::ip;
	session.address = "192.168.1.20:33033";
	session.end_reason = net::EndReason::timeout;
	session.players.push_back(player(0, "Ayo", true, false, false));
	session.players.push_back(player(1, "Bea", false, true, false));
	session.players.push_back(player(2, "Cid", false, false, true));

	game::CoopView coop;
	coop.available = true;
	coop.role = game::CoopView::Role::client;
	coop.state = game::ClientState::in_game;
	coop.out_of_sync = true;
	coop.differing = 1u << static_cast<int>(game::Domain::inventory);
	coop.snapshot = 7;
	coop.characters = { { 0, "Gustave" }, { 1, "Lune" } };

	game::BattleView battle;
	battle.active = true;
	battle.battle = 3;
	battle.turn = 12;
	battle.character = "Lune";
	battle.owner = 1;
	battle.own_turn = true;
	battle.waiting_for = 2;
	battle.repair = "Lune's HP";

	const report::Summary summary{ .time = { 2026, 10, 20, 13, 5, 9, 0 },
		.mod = "0.8.0 (Debug)",
		.build = "Steam build 23765773",
		.protocol = net::protocol_version(),
		.session = &session,
		.coop = &coop,
		.battle = &battle,
		.files = { { "logs/a.log", 2048, 2048 }, { "logs/b.log", 8 * 1024 * 1024, 100 * 1024 * 1024 } },
		.unreadable = { "crashes/c.dmp" } };
	const std::string text = report::summary_text(summary);
	CHECK(text.starts_with("E33AyoOnline bug report, 2026-10-20 13:05:09\n"));
	CHECK(contains(text, "Mod: 0.8.0 (Debug)\nGame: Steam build 23765773\n"));
	CHECK(contains(text, std::format("Protocol: {}\n", net::protocol_version())));
	CHECK(contains(text, "Session: connected, over IP, host 192.168.1.20:33033\n"));
	CHECK(contains(text, "  player 0 Ayo: host\n  player 1 Bea: client, this game\n  player 2 Cid: client, away\n"));
	CHECK(contains(text, "Last end: timeout\n"));
	CHECK(contains(text, "Game: client, in game, the host preparing, out of sync: inventory, last failure: ok\n"));
	CHECK(contains(text, "  player 1 walks as Lune\n"));
	CHECK(contains(
		text, "Battle: 3, seed 0000000000000000, turn 12: Lune (player 1, this game), waiting for player 2\n"));
	CHECK(contains(text, "  last repair: Lune's HP\n"));
	CHECK(contains(text, "Files:\n  logs/a.log, 2.0 KiB\n  logs/b.log, 8.0 MiB, cut from 100.0 MiB\n"));
	CHECK(contains(text, "Could not read:\n  crashes/c.dmp\n"));

	report::Summary bare;
	bare.mod = "0.8.0 (Release)";
	bare.build = "not known";
	const std::string none = report::summary_text(bare);
	CHECK(contains(none, "Session: networking is unavailable\n"));
	CHECK(contains(none, "Game: no game layer\n"));
	CHECK(contains(none, "Battle: none\n"));
	CHECK(!contains(none, "Could not read"));
}

TEST_CASE("report.txt keeps a player's Cyrillic name as its UTF-8 bytes", "[mod][bug_report]")
{
	net::SessionView session;
	session.status = net::Status::connected;
	session.transport = net::TransportKind::ip;
	session.players.push_back(player(1, "Не Физик", false, false, false));
	report::Summary summary;
	summary.session = &session;
	CHECK(contains(report::summary_text(summary),
		"  player 1 \xD0\x9D\xD0\xB5 \xD0\xA4\xD0\xB8\xD0\xB7\xD0\xB8\xD0\xBA: client\n"));
}
