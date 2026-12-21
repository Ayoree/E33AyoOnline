// The dev "Performance" window: the mod's time per frame on the game and render threads, each link's traffic and the
// replicator's, against the budgets.
#include "windows.hpp"

#include "../ui_logic.hpp"

#include <e33/core/perf.hpp>
#include <e33/game/battle_view.hpp>
#include <e33/game/coop.hpp>
#include <e33/game/replication_view.hpp>
#include <e33/net/session.hpp>

#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <ranges>
#include <string>
#include <vector>

namespace e33::ui::windows
{

namespace
{

constexpr ImVec4 dim_color{ 0.65f, 0.65f, 0.65f, 1.0f };
constexpr ImVec4 bad_color{ 0.95f, 0.45f, 0.40f, 1.0f };
constexpr ImGuiTableFlags table_flags
	= ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit;

double us(std::chrono::nanoseconds time)
{
	return std::chrono::duration<double, std::micro>(time).count();
}

double kib(std::uint64_t bytes)
{
	return static_cast<double>(bytes) / 1024.0;
}

unsigned long long ull(std::uint64_t value)
{
	return static_cast<unsigned long long>(value);
}

void sections()
{
	ImGui::SeparatorText("Time per frame");
	const core::perf::Budgets& budgets = core::perf::budgets;
	ImGui::TextColored(dim_color, "Budgets: the game thread %.0f us mean, %.0f us worst; the overlay %.0f us mean open",
		us(budgets.game_thread.mean), us(budgets.game_thread.worst), us(budgets.overlay_open));
	// Drawn only while the menu is open, so the render thread is held to the open overlay's budget
	const std::vector<core::perf::Listed> listed = core::perf::list();
	const std::vector<PerfRow> rows = perf_rows(listed, core::perf::thread_total(core::perf::Thread::game),
		core::perf::thread_total(core::perf::Thread::render), true);
	if (!ImGui::BeginTable("sections", 3, table_flags))
	{
		return;
	}
	ImGui::TableSetupColumn("Section");
	ImGui::TableSetupColumn("Mean, us");
	ImGui::TableSetupColumn("Worst, us");
	ImGui::TableHeadersRow();
	for (const PerfRow& row : rows)
	{
		const ImVec4 color = row.over ? bad_color : (row.part ? dim_color : ImGui::GetStyleColorVec4(ImGuiCol_Text));
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextColored(color, "%s%s", row.part ? "  " : "", row.name.c_str());
		ImGui::TableNextColumn();
		ImGui::TextColored(color, "%.1f", us(row.figures.mean));
		ImGui::TableNextColumn();
		ImGui::TextColored(color, "%.1f", us(row.figures.worst));
	}
	ImGui::EndTable();
}

struct LinkRates
{
	core::perf::Rate out;
	core::perf::Rate in;
	bool seen = false;
};

void links(net::Session* session, game::Coop* coop)
{
	ImGui::SeparatorText("Links");
	if (session == nullptr)
	{
		ImGui::TextColored(dim_color, "No session object");
		return;
	}
	const bool battle = coop != nullptr && coop->battle_view()->active;
	const std::uint64_t budget = core::perf::budgets.link(battle);
	ImGui::TextColored(dim_color, "Budget: %.0f KiB/s each way %s", kib(budget), battle ? "in a battle" : "exploring");

	// Rolled while the window shows; a link gone from the view is forgotten. Its stats are held, so a later link
	// cannot take a freed one's address and its totals.
	static std::map<std::shared_ptr<const net::LinkStats>, LinkRates> rates;
	for (LinkRates& r : rates | std::views::values)
	{
		r.seen = false;
	}
	const auto view = session->view();
	const core::perf::Clock::time_point now = core::perf::Clock::now();
	const auto host = std::ranges::find_if(view->players,
		[](const net::PlayerView& player)
		{
			return player.is_host;
		});
	if (ImGui::BeginTable("links", 4, table_flags))
	{
		ImGui::TableSetupColumn("Link");
		ImGui::TableSetupColumn("Out, KiB/s");
		ImGui::TableSetupColumn("In, KiB/s");
		ImGui::TableSetupColumn("Note");
		ImGui::TableHeadersRow();
		for (const net::PlayerView& player : view->players)
		{
			if (!player.link)
			{
				continue;
			}
			LinkRates& r = rates[player.link];
			r.seen = true;
			r.out.roll(player.link->bytes_sent.load(std::memory_order_relaxed), now);
			r.in.roll(player.link->bytes_received.load(std::memory_order_relaxed), now);
			// A client's own row holds its link to the host
			const net::PlayerId peer = player.is_local ? net::host_player : player.id;
			const bool transfer = std::ranges::any_of(view->blobs,
				[&](const net::BlobView& blob)
				{
					return blob.peer == peer;
				});
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(player.is_local ? (host != view->players.end() ? host->name.c_str() : "the host")
												   : player.name.c_str());
			for (const std::uint64_t rate : { r.out.per_second(), r.in.per_second() })
			{
				ImGui::TableNextColumn();
				ImGui::TextColored(!transfer && rate > budget ? bad_color : ImGui::GetStyleColorVec4(ImGuiCol_Text),
					"%.1f", kib(rate));
			}
			ImGui::TableNextColumn();
			if (transfer)
			{
				ImGui::TextColored(dim_color, "a transfer: not held to the budget");
			}
		}
		ImGui::EndTable();
	}
	std::erase_if(rates,
		[](const auto& entry)
		{
			return !entry.second.seen;
		});
}

void replication(game::Coop* coop)
{
	ImGui::SeparatorText("Replication");
	if (coop == nullptr)
	{
		ImGui::TextColored(dim_color, "No game layer");
		return;
	}
	const auto view = coop->replication_view();
	ImGui::Text("State messages: %llu B/s out, %llu B/s in", ull(view->state_rate.out), ull(view->state_rate.in));
	ImGui::TextColored(dim_color, "(the streams' entries with their headers and acknowledgements)");
	if (!ImGui::BeginTable("traffic", 3, table_flags))
	{
		return;
	}
	ImGui::TableSetupColumn("Subsystem or stream");
	ImGui::TableSetupColumn("Out, B/s");
	ImGui::TableSetupColumn("In, B/s");
	ImGui::TableHeadersRow();
	for (const TrafficLine& line : traffic_lines(view->traffic))
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(line.name.c_str());
		ImGui::TableNextColumn();
		ImGui::Text("%llu", ull(line.out));
		ImGui::TableNextColumn();
		ImGui::Text("%llu", ull(line.in));
	}
	ImGui::EndTable();
}

} // namespace

void performance_window(bool* open, net::Session* session, game::Coop* coop)
{
	if (!ImGui::Begin("Performance", open))
	{
		ImGui::End();
		return;
	}
	sections();
	links(session, coop);
	replication(coop);
	ImGui::End();
}

} // namespace e33::ui::windows
