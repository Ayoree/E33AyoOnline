// Live network statistics and transfer progress.
#include "windows.hpp"

#include <e33/net/session.hpp>
#include <e33/net/steam.hpp>

#include <imgui.h>

#include <algorithm>
#include <cstdint>
#include <format>
#include <map>
#include <ranges>

namespace e33::ui::windows
{

namespace
{

// Smoothed per-second rates of a link's counters, updated every frame.
struct Rates
{
	std::uint64_t last_time = 0;
	std::uint64_t packets_sent = 0;
	std::uint64_t packets_received = 0;
	std::uint64_t bytes_sent = 0;
	std::uint64_t bytes_received = 0;
	double packets_out = 0;
	double packets_in = 0;
	double bytes_out = 0;
	double bytes_in = 0;
	bool seen = false;
};

void update(Rates& rates, const net::LinkStats& link, std::uint64_t now)
{
	const std::uint64_t ps = link.packets_sent.load(std::memory_order_relaxed);
	const std::uint64_t pr = link.packets_received.load(std::memory_order_relaxed);
	const std::uint64_t bs = link.bytes_sent.load(std::memory_order_relaxed);
	const std::uint64_t br = link.bytes_received.load(std::memory_order_relaxed);
	if (rates.last_time != 0 && now > rates.last_time)
	{
		const double dt = static_cast<double>(now - rates.last_time) / 1e6;
		const double blend = std::min(1.0, dt); // about a one-second average
		const auto smooth = [&](double& value, std::uint64_t now_count, std::uint64_t then_count)
		{
			value += (static_cast<double>(now_count - then_count) / dt - value) * blend;
		};
		smooth(rates.packets_out, ps, rates.packets_sent);
		smooth(rates.packets_in, pr, rates.packets_received);
		smooth(rates.bytes_out, bs, rates.bytes_sent);
		smooth(rates.bytes_in, br, rates.bytes_received);
	}
	rates.last_time = now;
	rates.packets_sent = ps;
	rates.packets_received = pr;
	rates.bytes_sent = bs;
	rates.bytes_received = br;
}

void link_table(const net::LinkStats& link, const Rates& rates)
{
	constexpr ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg;
	if (!ImGui::BeginTable("link", 2, flags))
	{
		return;
	}
	const auto row = [](const char* name, auto&&... args)
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(name);
		ImGui::TableNextColumn();
		ImGui::Text(args...);
	};
	row("srtt / rttvar / rto", "%.1f / %.1f / %.1f ms", link.srtt_us.load() / 1000.0, link.rttvar_us.load() / 1000.0,
		link.rto_us.load() / 1000.0);
	row("loss", "%.2f%%", static_cast<double>(link.loss.load()) * 100.0);
	row("packets out / in", "%.0f / %.0f per s (%llu / %llu)", rates.packets_out, rates.packets_in,
		static_cast<unsigned long long>(link.packets_sent.load()),
		static_cast<unsigned long long>(link.packets_received.load()));
	row("bytes out / in", "%.1f / %.1f KiB/s", rates.bytes_out / 1024.0, rates.bytes_in / 1024.0);
	row("resends", "%llu", static_cast<unsigned long long>(link.resends.load()));
	row("queued: control ping reliable state blob", "%u %u %u %u %u", link.queued[0].load(), link.queued[1].load(),
		link.queued[2].load(), link.queued[3].load(), link.queued[4].load());
	row("unsent reliable", "%llu bytes", static_cast<unsigned long long>(link.unsent_bytes.load()));
	if (link.has_clock.load())
	{
		row("host clock offset", "%.3f ms", static_cast<double>(link.clock_offset_us.load()) / 1000.0);
	}
	if (const std::uint8_t path = link.path.load(); path != 0)
	{
		row("Steam route", "%s, ping %u ms", path == 2 ? "relayed" : "direct", link.path_ping_ms.load());
	}
	ImGui::EndTable();
}

} // namespace

void network_window(bool* open, net::Session* session)
{
	if (!ImGui::Begin("Network", open))
	{
		ImGui::End();
		return;
	}
	if (session == nullptr)
	{
		ImGui::TextUnformatted("no session object: networking failed to start (see the log)");
		ImGui::End();
		return;
	}

	static std::map<const net::LinkStats*, Rates> rates;
	const auto view = session->view();
	const std::uint64_t now = net::steady_now_us();
	ImGui::Text("status: %s", net::to_string(view->status).data());
	if (view->status == net::Status::ended)
	{
		ImGui::Text("ended: %s %s", net::to_string(view->end_reason).data(), view->end_detail.c_str());
	}
	if (view->status == net::Status::reconnecting)
	{
		ImGui::Text("reconnecting: attempt %u, %.0f s left", view->reconnect_attempt,
			view->reconnect_until_us > now ? static_cast<double>(view->reconnect_until_us - now) / 1e6 : 0.0);
	}
	for (const net::PlayerView& player : view->players)
	{
		if (player.away)
		{
			ImGui::Text("kept place: player %u '%s'%s", static_cast<unsigned>(player.id), player.name.c_str(),
				player.away_until_us > now
					? std::format(", {:.0f} s left", static_cast<double>(player.away_until_us - now) / 1e6).c_str()
					: "");
		}
	}
	if (const std::uint64_t host_time = session->host_time_us(); host_time != 0)
	{
		ImGui::Text("host session clock: %.3f s", static_cast<double>(host_time) / 1e6);
	}

	// Wakes of the network thread per second, smoothed like the link rates.
	static std::uint64_t last_wakes = 0;
	static std::uint64_t last_wakes_time = 0;
	static double wake_rate = 0;
	const std::uint64_t wakes = session->wakes();
	if (last_wakes_time != 0 && now > last_wakes_time)
	{
		const double dt = static_cast<double>(now - last_wakes_time) / 1e6;
		wake_rate += (static_cast<double>(wakes - last_wakes) / dt - wake_rate) * std::min(1.0, dt);
	}
	last_wakes = wakes;
	last_wakes_time = now;
	ImGui::Text("network thread: %.0f wakes/s", wake_rate);

	const char* const steam_states[] = { "waiting", "ready", "unavailable" };
	ImGui::Text("Steam: %s%s%s", steam_states[static_cast<int>(view->steam.state)],
		view->steam.reason.empty() ? "" : " - ", view->steam.reason.c_str());
	const net::steam::DispatchStats dispatch = net::steam::dispatch_stats();
	if (dispatch.calls > 1)
	{
		ImGui::Text("SteamAPI_RunCallbacks: every %.1f ms on average, longest %.1f ms (%llu calls)",
			static_cast<double>(dispatch.average_interval_us) / 1000.0,
			static_cast<double>(dispatch.longest_interval_us) / 1000.0,
			static_cast<unsigned long long>(dispatch.calls));
	}
	if (view->steam_lobby.state != net::SteamLobby::State::none)
	{
		ImGui::Text("Steam lobby: %llu (%s)", static_cast<unsigned long long>(view->steam_lobby.id),
			view->steam_lobby.state == net::SteamLobby::State::ready ? "ready" : "pending");
	}

	for (Rates& r : rates | std::views::values)
	{
		r.seen = false;
	}
	for (const net::PlayerView& player : view->players)
	{
		if (!player.link)
		{
			continue;
		}
		Rates& r = rates[player.link.get()];
		r.seen = true;
		update(r, *player.link, now);
		ImGui::PushID(player.id);
		// "###" keeps the name out of the ID, whatever it holds.
		if (ImGui::CollapsingHeader(std::format("{}###player", player.name).c_str(), ImGuiTreeNodeFlags_DefaultOpen))
		{
			link_table(*player.link, r);
		}
		ImGui::PopID();
	}
	std::erase_if(rates,
		[](const auto& entry)
		{
			return !entry.second.seen;
		});

	if (!view->blobs.empty())
	{
		ImGui::SeparatorText("Blobs");
		for (const net::BlobView& blob : view->blobs)
		{
			const double done = static_cast<double>(blob.done->load(std::memory_order_relaxed));
			const double fraction = blob.total == 0 ? 1.0 : done / static_cast<double>(blob.total);
			ImGui::Text("%s player %u: %.1f / %.1f MiB", blob.outgoing ? "to" : "from",
				static_cast<unsigned>(blob.peer), done / 1048576.0, static_cast<double>(blob.total) / 1048576.0);
			ImGui::ProgressBar(static_cast<float>(fraction));
		}
	}

	ImGui::End();
}

} // namespace e33::ui::windows
