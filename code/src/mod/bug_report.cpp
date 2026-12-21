#include "bug_report.hpp"

#include <e33/core/text.hpp>
#include <e33/core/zip.hpp>
#include <e33/game/battle_view.hpp>
#include <e33/game/coop.hpp>
#include <e33/net/session.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
#include <expected>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <thread>
#include <utility>

namespace e33::mod::bug_report
{

namespace fs = std::filesystem;

namespace
{

constexpr auto max_age = std::chrono::days(7);
constexpr std::size_t max_logs = 6;
constexpr std::size_t max_dumps = 4;
constexpr std::size_t max_debug = 20;

template<typename... Args> void put(std::string& out, std::format_string<Args...> format, Args&&... args)
{
	std::format_to(std::back_inserter(out), format, std::forward<Args>(args)...);
}

struct Found
{
	fs::path path;
	fs::file_time_type time;
};

// The files <prefix>*<extension> in `folder` written in the last 7 days, the newest first
std::vector<Found> recent(
	const fs::path& folder, std::wstring_view prefix, std::wstring_view extension, fs::file_time_type now)
{
	std::vector<Found> out;
	std::error_code error;
	for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
	{
		std::error_code ignored;
		const std::wstring name = it->path().filename().wstring();
		if (!it->is_regular_file(ignored) || !name.starts_with(prefix) || !name.ends_with(extension))
		{
			continue;
		}
		const fs::file_time_type time = it->last_write_time(ignored);
		if (!ignored && now - time <= max_age)
		{
			out.push_back(Found{ it->path(), time });
		}
	}
	std::ranges::sort(out, std::greater{}, &Found::time);
	return out;
}

std::string size_text(std::uint64_t size)
{
	if (size < 1024)
	{
		return std::format("{} bytes", size);
	}
	if (size < 1024 * 1024)
	{
		return std::format("{:.1f} KiB", static_cast<double>(size) / 1024.0);
	}
	return std::format("{:.1f} MiB", static_cast<double>(size) / (1024.0 * 1024.0));
}

void session_lines(std::string& out, const net::SessionView* session)
{
	if (session == nullptr)
	{
		out += "Session: networking is unavailable\n";
		return;
	}
	put(out, "Session: {}", net::to_string(session->status));
	if (session->transport != net::TransportKind::none)
	{
		put(out, ", over {}", session->transport == net::TransportKind::steam ? "Steam" : "IP");
	}
	if (!session->address.empty())
	{
		put(out, ", host {}", session->address);
	}
	if (session->status == net::Status::hosting && session->port != 0)
	{
		put(out, ", port {}", session->port);
	}
	if (session->status == net::Status::reconnecting)
	{
		put(out, ", reconnect attempt {}", session->reconnect_attempt);
	}
	out += '\n';
	for (const net::PlayerView& player : session->players)
	{
		put(out, "  player {} {}: {}{}{}\n", player.id, player.name, player.is_host ? "host" : "client",
			player.is_local ? ", this game" : "", player.away ? ", away" : "");
	}
	if (session->end_reason != net::EndReason::none)
	{
		put(out, "Last end: {}{}{}\n", net::to_string(session->end_reason), session->end_detail.empty() ? "" : ": ",
			session->end_detail);
	}
}

std::string sync_text(bool out_of_sync, std::uint8_t differing)
{
	return out_of_sync ? "out of sync: " + game::describe(differing) : std::string("in sync");
}

void game_lines(std::string& out, const game::CoopView* coop)
{
	if (coop == nullptr)
	{
		out += "Game: no game layer\n";
		return;
	}
	if (!coop->available)
	{
		put(out, "Game: unavailable: {}\n", coop->unavailable);
		return;
	}
	switch (coop->role)
	{
		case game::CoopView::Role::none:
			out += "Game: not in a shared game\n";
			break;
		case game::CoopView::Role::client:
			put(out, "Game: client, {}, the host {}", game::to_string(coop->state), game::to_string(coop->host_state));
			if (coop->busy != game::Busy::none)
			{
				put(out, " ({})", game::to_string(coop->busy));
			}
			put(out, ", {}, last failure: {}\n", sync_text(coop->out_of_sync, coop->differing),
				game::to_string(coop->failure));
			break;
		case game::CoopView::Role::host:
			put(out, "Game: host{}{}{}\n", coop->paused ? ", paused" : "",
				coop->error.empty() ? "" : ", error: ", coop->error);
			for (const game::CoopView::Player& player : coop->players)
			{
				put(out, "  player {}: {}, {}, last failure: {}\n", player.id, game::to_string(player.state),
					sync_text(player.differing != 0, player.differing), game::to_string(player.failure));
			}
			break;
	}
	if (coop->role != game::CoopView::Role::none)
	{
		put(out, "Snapshot: {}, {}\n", coop->snapshot, size_text(coop->snapshot_size));
		for (const auto& [player, character] : coop->characters)
		{
			put(out, "  player {} walks as {}\n", player, character);
		}
	}
	if (coop->isolated)
	{
		put(out, "Saves kept off the disk: {}\n", coop->kept_out);
	}
}

void battle_lines(std::string& out, const game::BattleView* battle)
{
	if (battle == nullptr || !battle->active)
	{
		out += "Battle: none\n";
		return;
	}
	put(out, "Battle: {}, seed {:016x}, turn {}: {}", battle->battle, battle->seed, battle->turn, battle->character);
	if (battle->owner)
	{
		put(out, " (player {}{})", *battle->owner, battle->own_turn ? ", this game" : "");
	}
	else
	{
		out += " (an enemy)";
	}
	if (!battle->hold.empty())
	{
		put(out, ", holding {}", battle->hold);
	}
	if (battle->waiting_for)
	{
		put(out, ", waiting for player {}", *battle->waiting_for);
	}
	out += '\n';
	for (const game::BattleView::Owner& owner : battle->owners)
	{
		put(out, "  {}: player {}\n", owner.hero, owner.player);
	}
	if (!battle->state_difference.empty())
	{
		put(out, "  last state difference: {}\n", battle->state_difference);
	}
	if (!battle->repair.empty())
	{
		put(out, "  last repair: {}\n", battle->repair);
	}
	const game::BattleView::Counts& c = battle->counts;
	put(out,
		"  {} draws, {} actions, {} enemy actions, {} guards, {} holds, {} turn differences, {} state differences, "
		"{} enemy differences, {} repairs\n",
		c.draws, c.actions, c.enemy_actions, c.guards, c.holds, c.turn_differences, c.state_differences,
		c.enemy_differences, c.repairs);
}

// Another process may be writing it: one more try after a moment
std::optional<std::string> read_file(const fs::path& path)
{
	for (int attempt = 0; attempt < 2; ++attempt)
	{
		if (attempt > 0)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
		std::ifstream in(path, std::ios::binary | std::ios::ate);
		if (!in)
		{
			continue;
		}
		const std::streamoff size = in.tellg();
		in.seekg(0);
		if (size < 0 || !in)
		{
			continue;
		}
		std::string data(static_cast<std::size_t>(size), '\0');
		in.read(data.data(), size);
		if (!in.bad())
		{
			data.resize(static_cast<std::size_t>(in.gcount()));
			return data;
		}
	}
	return std::nullopt;
}

std::span<const std::byte> bytes(std::string_view text)
{
	return std::as_bytes(std::span(text.data(), text.size()));
}

struct State
{
	std::mutex mutex;
	std::optional<Context> context; // set once, never reset: a pointer to it stays valid
	bool saving = false;
	fs::path path;
	std::string error;
};

State& state()
{
	static State s;
	return s;
}

void finish(fs::path path, std::string error)
{
	State& s = state();
	std::scoped_lock lock(s.mutex);
	s.saving = false;
	s.path = std::move(path);
	s.error = std::move(error);
}

// The report's own thread
std::expected<fs::path, std::string> save(const Context& context)
{
	const core::log::Timestamp time = core::log::now();
	const fs::path path = context.directory / L"reports" / report_name(time);
	const std::shared_ptr<const net::SessionView> session
		= context.session != nullptr ? context.session->view() : nullptr;
	const std::shared_ptr<const game::CoopView> coop = context.coop != nullptr ? context.coop->view() : nullptr;
	const std::shared_ptr<const game::BattleView> battle
		= context.coop != nullptr ? context.coop->battle_view() : nullptr;
	Summary summary{ .time = time,
		.mod = context.mod,
		.build = context.build,
		.protocol = net::protocol_version(),
		.session = session.get(),
		.coop = coop.get(),
		.battle = battle.get(),
		.files = {},
		.unreadable = {} };

	std::expected<void, std::string> written;
	std::uint64_t total = 0;
	{
		auto writer = core::zip::Writer::create(
			path, core::zip::dos_time(time.year, time.month, time.day, time.hour, time.minute, time.second));
		if (!writer)
		{
			return std::unexpected(writer.error());
		}
		for (const Pick& pick : pick_files(context.directory, context.log, fs::file_time_type::clock::now()))
		{
			std::optional<std::string> data = read_file(pick.path);
			if (!data)
			{
				summary.unreadable.push_back(pick.name);
				continue;
			}
			const std::uint64_t original = data->size();
			if (pick.log)
			{
				*data = cut_log(std::move(*data));
			}
			if (!writer->add(pick.name, bytes(*data)))
			{
				break;
			}
			summary.files.push_back(Included{ pick.name, data->size(), original });
			total += data->size();
		}
		const std::string text = summary_text(summary);
		writer->add("report.txt", bytes(text));
		total += text.size();
		written = writer->finish();
	}
	if (!written)
	{
		std::error_code ignored;
		fs::remove(path, ignored);
		return std::unexpected(written.error());
	}
	core::log::info(
		"report: saved {}, {} files, {}", core::text::to_utf8(path), summary.files.size() + 1, size_text(total));
	return path;
}

void run(const Context& context)
{
	std::expected<fs::path, std::string> saved;
	try
	{
		saved = save(context);
	}
	catch (const std::exception& e)
	{
		saved = std::unexpected(std::string(e.what()));
	}
	if (!saved)
	{
		core::log::warn("report: cannot save: {}", saved.error());
		finish({}, saved.error());
		return;
	}
	finish(std::move(*saved), {});
}

} // namespace

std::string cut_log(std::string text, std::size_t limit, std::size_t head_lines)
{
	if (text.size() <= limit)
	{
		return text;
	}
	std::size_t head = 0;
	for (std::size_t line = 0; line < head_lines && head < text.size(); ++line)
	{
		const std::size_t end = text.find('\n', head);
		head = end == std::string::npos ? text.size() : end + 1;
	}
	std::size_t tail = text.size() - limit;
	if (text[tail - 1] != '\n')
	{
		const std::size_t end = text.find('\n', tail);
		tail = end == std::string::npos ? text.size() : end + 1;
	}
	if (tail <= head)
	{
		return text;
	}
	std::string out;
	out.reserve(head + 32 + (text.size() - tail));
	out.append(text, 0, head);
	put(out, "… {} bytes cut …\n", tail - head);
	out.append(text, tail);
	return out;
}

std::vector<Pick> pick_files(const fs::path& directory, const fs::path& own_log, fs::file_time_type now)
{
	std::vector<Pick> out;
	const auto has = [&](std::string_view name)
	{
		return std::ranges::contains(out, name, &Pick::name);
	};
	const auto add = [&](const fs::path& path, std::string_view folder, bool log)
	{
		const std::string name = core::text::to_utf8(path.filename());
		out.push_back(Pick{ path, folder.empty() ? name : std::format("{}/{}", folder, name), log });
	};

	const fs::path logs = directory / L"logs";
	std::size_t log_count = 0;
	std::error_code ignored;
	if (!own_log.empty() && fs::is_regular_file(own_log, ignored))
	{
		add(own_log, "logs", true);
		++log_count;
	}
	for (const Found& found : recent(logs, L"", L".log", now))
	{
		if (log_count >= max_logs)
		{
			break;
		}
		if (found.path.filename() != own_log.filename())
		{
			add(found.path, "logs", true);
			++log_count;
		}
	}

	const std::vector<Found> dumps = recent(directory / L"crashes", L"", L".dmp", now);
	for (std::size_t i = 0; i < dumps.size() && i < max_dumps; ++i)
	{
		add(dumps[i].path, "crashes", false);
		const fs::path log = logs / (dumps[i].path.stem().wstring() + L".log");
		if (!has("logs/" + core::text::to_utf8(log.filename())) && fs::is_regular_file(log, ignored))
		{
			add(log, "logs", true);
		}
	}

	const fs::path debug = directory / L"debug";
	std::size_t debug_count = 0;
	if (const std::vector<Found> journals = recent(debug, L"names-", L".txt", now); !journals.empty())
	{
		add(journals.front().path, "debug", false);
		++debug_count;
	}
	std::vector<Found> files = recent(debug, L"desync-", L".sav", now);
	std::ranges::move(recent(debug, L"build-check-", L".txt", now), std::back_inserter(files));
	std::ranges::sort(files, std::greater{}, &Found::time);
	for (std::size_t i = 0; i < files.size() && debug_count < max_debug; ++i, ++debug_count)
	{
		add(files[i].path, "debug", false);
	}

	if (const fs::path config = directory / L"Config.toml"; fs::is_regular_file(config, ignored))
	{
		add(config, "", false);
	}
	return out;
}

std::wstring report_name(const core::log::Timestamp& time)
{
	return std::format(L"bug-report-{:04}-{:02}-{:02}_{:02}-{:02}-{:02}.zip", time.year, time.month, time.day,
		time.hour, time.minute, time.second);
}

std::string summary_text(const Summary& summary)
{
	const core::log::Timestamp& t = summary.time;
	std::string out;
	put(out, "E33AyoOnline bug report, {:04}-{:02}-{:02} {:02}:{:02}:{:02}\n", t.year, t.month, t.day, t.hour, t.minute,
		t.second);
	put(out, "Mod: {}\nGame: {}\nProtocol: {}\n\n", summary.mod, summary.build, summary.protocol);
	session_lines(out, summary.session);
	out += '\n';
	game_lines(out, summary.coop);
	out += '\n';
	battle_lines(out, summary.battle);
	out += "\nFiles:\n";
	for (const Included& file : summary.files)
	{
		put(out, "  {}, {}", file.name, size_text(file.size));
		if (file.original > file.size)
		{
			put(out, ", cut from {}", size_text(file.original));
		}
		out += '\n';
	}
	if (!summary.unreadable.empty())
	{
		out += "Could not read:\n";
		for (const std::string& name : summary.unreadable)
		{
			put(out, "  {}\n", name);
		}
	}
	return out;
}

void install(Context context)
{
	State& s = state();
	std::scoped_lock lock(s.mutex);
	s.context.emplace(std::move(context));
}

View view()
{
	State& s = state();
	std::scoped_lock lock(s.mutex);
	if (!s.context)
	{
		return View{ .saving = false, .path = {}, .error = "the mod did not start" };
	}
	return View{ s.saving, s.path, s.error };
}

void request()
{
	State& s = state();
	std::scoped_lock lock(s.mutex);
	if (!s.context || std::exchange(s.saving, true))
	{
		return;
	}
	std::thread(
		[context = &*s.context]
		{
			run(*context);
		})
		.detach();
}

} // namespace e33::mod::bug_report
