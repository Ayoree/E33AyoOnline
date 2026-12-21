#pragma once

#include <e33/core/log.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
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
struct BattleView;
} // namespace e33::game

// The bug report: a zip of this game's logs, crash dumps, debug files and state.
namespace e33::mod::bug_report
{

inline constexpr std::size_t log_limit = 8 * 1024 * 1024;
inline constexpr std::size_t log_head_lines = 2000;

// A log over `limit` bytes: its first `head_lines` lines, a line "… <n> bytes cut …", its last `limit` bytes from a
// line's start. A smaller one as it is.
[[nodiscard]] std::string cut_log(
	std::string text, std::size_t limit = log_limit, std::size_t head_lines = log_head_lines);

struct Pick
{
	std::filesystem::path path;
	std::string name; // in the zip, '/' between folders
	bool log = false; // cut when it is over the limit
};

// What the report takes from the mod's folder `directory`, of the last 7 days before `now`: `own_log` (this process's,
// may be empty) and the newest other logs, 6 in all; the newest 4 minidumps, each with its log when that is not in
// yet; the newest name journal, then the desync snapshots and the build check reports, 20 in all; Config.toml.
[[nodiscard]] std::vector<Pick> pick_files(
	const std::filesystem::path& directory, const std::filesystem::path& own_log, std::filesystem::file_time_type now);

// bug-report-YYYY-MM-DD_HH-MM-SS.zip
[[nodiscard]] std::wstring report_name(const core::log::Timestamp& time);

struct Included
{
	std::string name;
	std::uint64_t size = 0; // as the zip holds it
	std::uint64_t original = 0; // on disk; more than `size` for a cut log
};

struct Summary
{
	core::log::Timestamp time{};
	std::string mod; // the mod's version and configuration
	std::string build; // the game's build
	std::uint16_t protocol = 0;
	const net::SessionView* session = nullptr; // null without networking
	const game::CoopView* coop = nullptr; // null without the game layer
	const game::BattleView* battle = nullptr;
	std::vector<Included> files;
	std::vector<std::string> unreadable;
};

// report.txt
[[nodiscard]] std::string summary_text(const Summary& summary);

struct Context
{
	std::filesystem::path directory; // the mod's folder
	std::filesystem::path log; // this process's log; empty when it could not be opened
	std::string mod;
	std::string build;
	net::Session* session = nullptr;
	game::Coop* coop = nullptr;
};

// Once, from E33Init, before the overlay reads the view.
void install(Context context);

// As the "Co-op" window shows it. Any thread.
struct View
{
	bool saving = false;
	std::filesystem::path path; // the last report saved; empty before one
	std::string error; // why the last one could not be saved
};
[[nodiscard]] View view();

// Saves a report on a thread of its own, unless one is being saved. Any thread.
void request();

} // namespace e33::mod::bug_report
