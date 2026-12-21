#include "perf.hpp"

#include <e33/core/log.hpp>
#include <e33/game/battle_view.hpp>
#include <e33/game/coop.hpp>
#include <e33/net/session.hpp>
#include <e33/ue/runtime.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <format>
#include <memory>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

namespace e33::mod::perf
{

namespace
{

using namespace std::chrono_literals;
using game::ReplicationView;

constexpr std::chrono::seconds minute = 60s;

long long us(std::chrono::nanoseconds time)
{
	return std::chrono::duration_cast<std::chrono::microseconds>(time).count();
}

double kib(double bytes)
{
	return bytes / 1024.0;
}

double seconds_of(std::chrono::nanoseconds time)
{
	return std::chrono::duration<double>(time).count();
}

std::string row_name(const ReplicationView::TrafficRow& row)
{
	return row.stream ? std::format("stream {} ({})", *row.stream, row.subsystem) : row.subsystem;
}

std::string separated(std::span<const std::string> parts, std::string_view separator)
{
	std::string text;
	for (const std::string& part : parts)
	{
		if (!text.empty())
		{
			text += separator;
		}
		text += part;
	}
	return text;
}

// The thread's three largest sections of the last second, by its mean or its worst frame
std::string largest_sections(std::span<const core::perf::Listed> sections, core::perf::Thread thread, bool by_worst)
{
	std::vector<const core::perf::Listed*> own;
	for (const core::perf::Listed& section : sections)
	{
		if (section.thread == thread)
		{
			own.push_back(&section);
		}
	}
	std::ranges::stable_sort(own, std::ranges::greater{},
		[by_worst](const core::perf::Listed* section)
		{
			return by_worst ? section->last.worst : section->last.mean;
		});
	std::vector<std::string> parts;
	for (const core::perf::Listed* section : own | std::views::take(3))
	{
		parts.push_back(std::format("{} {} and {} us", section->name, us(section->last.mean), us(section->last.worst)));
	}
	return separated(parts, ", ");
}

// The three largest of the replicator's rows, its bytes out and in each
std::string largest_rows(std::vector<std::pair<std::string, ReplicationView::Bytes>> rows)
{
	std::ranges::stable_sort(rows, std::ranges::greater{},
		[](const std::pair<std::string, ReplicationView::Bytes>& row)
		{
			return row.second.out + row.second.in;
		});
	std::vector<std::string> parts;
	for (const auto& [name, bytes] : rows | std::views::take(3))
	{
		parts.push_back(std::format("{} {} and {} B/s", name, bytes.out, bytes.in));
	}
	return separated(parts, ", ");
}

struct Ticked
{
	net::Session& session;
	game::Coop& coop;
	std::function<std::uint64_t()> menu_frames;
	Log log;
	std::uint64_t second = 0;
};

void tick(Ticked& ticked)
{
	const core::perf::Second game = core::perf::last_second(core::perf::Thread::game);
	if (game.number == ticked.second)
	{
		return;
	}
	ticked.second = game.number;
	const std::shared_ptr<const game::CoopView> coop = ticked.coop.view();
	if (coop->role == game::CoopView::Role::none)
	{
		ticked.log.reset();
		return;
	}
	const std::shared_ptr<const net::SessionView> session = ticked.session.view();
	const std::shared_ptr<const game::ReplicationView> replication = ticked.coop.replication_view();
	const Sample sample{
		.now = core::perf::Clock::now(),
		.game = game,
		.render = core::perf::last_second(core::perf::Thread::render),
		.menu_frames = ticked.menu_frames(),
		.battle = ticked.coop.battle_view()->active,
		.settled = settled(*coop, *session),
		.links = links(*session),
		.traffic = replication->traffic,
		.enemy_samples = replication->enemy_samples_by_change,
		.sections = core::perf::list(),
	};
	for (const Line& line : ticked.log.second(sample))
	{
		if (line.warn)
		{
			core::log::warn("{}", line.text);
		}
		else
		{
			core::log::info("{}", line.text);
		}
	}
}

} // namespace

bool settled(const game::CoopView& coop, const net::SessionView& session)
{
	if (!session.blobs.empty())
	{
		return false;
	}
	switch (coop.role)
	{
		case game::CoopView::Role::host:
			return !coop.paused
				   && std::ranges::all_of(coop.players,
					   [](const game::CoopView::Player& player)
					   {
						   return game::in_host_game(player.state);
					   });
		case game::CoopView::Role::client:
			return coop.state == game::ClientState::in_game && !coop.paused;
		case game::CoopView::Role::none:
			break;
	}
	return false;
}

std::vector<Link> links(const net::SessionView& session)
{
	const auto host = std::ranges::find_if(session.players, &net::PlayerView::is_host);
	const std::string host_name = host != session.players.end() ? host->name : std::string("the host");
	std::vector<Link> out;
	for (const net::PlayerView& player : session.players)
	{
		if (!player.link)
		{
			continue;
		}
		// A client's own row holds its link to the host
		out.push_back({
			.peer = player.is_local ? net::host_player : player.id,
			.name = player.is_local ? host_name : player.name,
			.sent = player.link->bytes_sent.load(std::memory_order_relaxed),
			.received = player.link->bytes_received.load(std::memory_order_relaxed),
			.resends = player.link->resends.load(std::memory_order_relaxed),
			.rtt_us = player.link->srtt_us.load(std::memory_order_relaxed),
			.rto_us = player.link->rto_us.load(std::memory_order_relaxed),
		});
	}
	return out;
}

void Log::start(const Sample& sample)
{
	m_minute_start = sample.now;
	m_game = {};
	m_render = {};
	m_links.clear();
	for (const Link& link : sample.links)
	{
		m_links[link.peer] = { .name = link.name,
			.sent = link.sent,
			.received = link.received,
			.resends = link.resends,
			.rtt_us = link.rtt_us,
			.rto_us = link.rto_us };
	}
	m_traffic.clear();
	for (const ReplicationView::TrafficRow& row : sample.traffic)
	{
		m_traffic[row_name(row)] = row.total;
	}
	m_enemy_samples = sample.enemy_samples;
	m_seconds = 0;
	m_unjudged = 0;
	m_over = 0;
}

void Log::reset()
{
	m_started = false;
	m_warned.reset();
}

std::vector<Line> Log::second(const Sample& sample)
{
	if (!m_started)
	{
		m_started = true;
		m_last = sample.now;
		m_settled = sample.settled;
		m_render_number = sample.render.number;
		m_menu_frames = sample.menu_frames;
		m_menu_frames_before = sample.menu_frames;
		start(sample);
		return {};
	}
	const core::perf::Budgets& budgets = core::perf::budgets;
	const std::chrono::nanoseconds elapsed = sample.now - m_last;
	m_last = sample.now;
	++m_seconds;
	const bool judged = m_settled && sample.settled;
	m_settled = sample.settled;
	// No Present since the last second (the window minimized, the overlay off): no overlay figures
	const bool render_second = sample.render.number != m_render_number;
	m_render_number = sample.render.number;
	// That render second ended after the last sample and lasted about a second, the samples a second or more apart: it
	// began after the sample before, and the menu shown in any frame since holds it to the open menu's budget
	const bool menu_shown = sample.menu_frames != m_menu_frames_before;
	m_menu_frames_before = std::exchange(m_menu_frames, sample.menu_frames);

	std::vector<std::string> passed;
	if (!judged)
	{
		++m_unjudged;
	}
	else
	{
		const core::perf::Figures& game = sample.game.figures;
		m_game.means += game.mean;
		m_game.worst = std::max(m_game.worst, game.worst);
		++m_game.count;
		if (budgets.game_thread_over(game))
		{
			passed.push_back(std::format("the game thread {} us mean, {} us worst (the budget {} and {} us); its "
										 "largest, mean and worst: {}",
				us(game.mean), us(game.worst), us(budgets.game_thread.mean), us(budgets.game_thread.worst),
				largest_sections(sample.sections, core::perf::Thread::game, game.mean <= budgets.game_thread.mean)));
		}
		if (render_second)
		{
			const core::perf::Figures& render = sample.render.figures;
			m_render.means += render.mean;
			m_render.worst = std::max(m_render.worst, render.worst);
			++m_render.count;
			if (budgets.overlay_over(render, menu_shown))
			{
				passed.push_back(std::format("the overlay {} us mean (the budget {} us, the menu {}); its largest, "
											 "mean and worst: {}",
					us(render.mean), us(menu_shown ? budgets.overlay_open : budgets.overlay_closed),
					menu_shown ? "open" : "closed",
					largest_sections(sample.sections, core::perf::Thread::render, false)));
			}
		}
	}

	std::map<std::uint8_t, Kept> links;
	for (const Link& link : sample.links)
	{
		Kept kept{ .name = link.name,
			.sent = link.sent,
			.received = link.received,
			.resends = link.resends,
			.rtt_us = link.rtt_us,
			.rto_us = link.rto_us };
		const auto found = m_links.find(link.peer);
		if (found != m_links.end())
		{
			const Kept& before = found->second;
			kept.judged_sent = before.judged_sent;
			kept.judged_received = before.judged_received;
			kept.judged_time = before.judged_time;
			// A link begun again counts its resends from zero
			kept.minute_resends = before.minute_resends
								  + (link.resends >= before.resends ? link.resends - before.resends : link.resends);
			// A link begun again under the same peer (a return after a drop) has no rate until its next second
			if (judged && link.sent >= before.sent && link.received >= before.received && elapsed > 0ns)
			{
				const std::uint64_t sent = link.sent - before.sent;
				const std::uint64_t received = link.received - before.received;
				kept.judged_sent += sent;
				kept.judged_received += received;
				kept.judged_time += elapsed;
				const double out = static_cast<double>(sent) / seconds_of(elapsed);
				const double in = static_cast<double>(received) / seconds_of(elapsed);
				const auto budget = static_cast<double>(budgets.link(sample.battle));
				if (out > budget || in > budget)
				{
					std::vector<std::pair<std::string, ReplicationView::Bytes>> rows;
					for (const ReplicationView::TrafficRow& row : sample.traffic)
					{
						rows.emplace_back(row_name(row), row.rate);
					}
					passed.push_back(std::format("the link with {} {:.1f} KiB/s out, {:.1f} KiB/s in (the budget "
												 "{:.0f} KiB/s {}); the replicator's largest, out and in: {}",
						link.name, kib(out), kib(in), kib(budget), sample.battle ? "in a battle" : "exploring",
						largest_rows(std::move(rows))));
				}
			}
		}
		links.emplace(link.peer, std::move(kept));
	}
	m_links = std::move(links);

	std::vector<Line> lines;
	if (!passed.empty())
	{
		++m_over;
		if (!m_warned || sample.now - *m_warned >= minute)
		{
			m_warned = sample.now;
			lines.push_back({ true, "perf: over budget: " + separated(passed, "; ") });
		}
	}
	if (sample.now - m_minute_start >= minute)
	{
		lines.push_back({ false, minute_text(sample) });
		start(sample);
	}
	return lines;
}

std::string Log::minute_text(const Sample& sample) const
{
	const auto thread = [](std::string_view name, const Seconds& seconds)
	{
		return seconds.count == 0 ? std::format("{} not judged", name)
								  : std::format("{} {} us mean, {} us worst", name, us(seconds.means / seconds.count),
										us(seconds.worst));
	};
	std::vector<std::string> parts{ thread("the game thread", m_game), thread("the overlay", m_render) };
	for (const Kept& kept : m_links | std::views::values)
	{
		const std::string round_trip = std::format(
			"RTT {} ms (RTO {}), {} resends", kept.rtt_us / 1000, kept.rto_us / 1000, kept.minute_resends);
		if (kept.judged_time > 0ns)
		{
			const double time = seconds_of(kept.judged_time);
			parts.push_back(std::format("the link with {} {:.1f} KiB/s out, {:.1f} KiB/s in, {}", kept.name,
				kib(static_cast<double>(kept.judged_sent) / time),
				kib(static_cast<double>(kept.judged_received) / time), round_trip));
		}
		else
		{
			parts.push_back(std::format("the link with {} not judged, {}", kept.name, round_trip));
		}
	}
	// The replicator's rows over the whole minute: a row new since its start had nothing before
	const double time = seconds_of(sample.now - m_minute_start);
	std::vector<std::pair<std::string, ReplicationView::Bytes>> rows;
	for (const ReplicationView::TrafficRow& row : sample.traffic)
	{
		std::string name = row_name(row);
		const auto found = m_traffic.find(name);
		const ReplicationView::Bytes base = found != m_traffic.end() ? found->second : ReplicationView::Bytes{};
		rows.emplace_back(std::move(name),
			ReplicationView::Bytes{ static_cast<std::uint64_t>(static_cast<double>(row.total.out - base.out) / time),
				static_cast<std::uint64_t>(static_cast<double>(row.total.in - base.in) / time) });
	}
	if (!rows.empty())
	{
		parts.push_back("the replicator's largest, out and in: " + largest_rows(std::move(rows)));
	}
	std::array<double, 5> samples{};
	for (std::size_t i = 0; i < samples.size(); ++i)
	{
		samples[i] = static_cast<double>(sample.enemy_samples[i] - m_enemy_samples[i]) / time;
	}
	if (std::ranges::any_of(samples,
			[](double rate)
			{
				return rate > 0;
			}))
	{
		parts.push_back(std::format("the world enemies' new samples a second: {:.1f} first, {:.1f} discrete, {:.1f} "
									"moved, {:.1f} turned, {:.1f} montage",
			samples[0], samples[1], samples[2], samples[3], samples[4]));
	}
	parts.push_back(std::format("{} s over a budget, {} of {} s not judged", m_over, m_unjudged, m_seconds));
	return "perf: the last minute: " + separated(parts, "; ");
}

void install(net::Session& session, game::Coop& coop, std::function<std::uint64_t()> menu_frames)
{
	// Lives as long as the process: a tick callback uses it
	auto* ticked = new Ticked{ .session = session, .coop = coop, .menu_frames = std::move(menu_frames), .log = {} };
	ue::runtime::post_to_game_thread(
		[ticked]
		{
			ue::runtime::add_tick(
				[ticked]
				{
					tick(*ticked);
				});
		});
}

} // namespace e33::mod::perf
