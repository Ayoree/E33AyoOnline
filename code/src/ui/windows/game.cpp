// The dev game window: the join flows, save isolation, the last snapshot and its per-domain hashes.
#include "windows.hpp"

#include <e33/core/text.hpp>
#include <e33/game/coop.hpp>
#include <e33/net/session.hpp>

#include <imgui.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <string>

namespace e33::ui::windows
{

namespace
{

constexpr ImVec4 dim_color{ 0.65f, 0.65f, 0.65f, 1.0f };
constexpr ImVec4 differ_color{ 0.95f, 0.45f, 0.40f, 1.0f };

const char* role_text(game::CoopView::Role role)
{
	switch (role)
	{
		case game::CoopView::Role::none:
			return "none";
		case game::CoopView::Role::host:
			return "host";
		case game::CoopView::Role::client:
			return "client";
	}
	return "?";
}

void hashes_table(const game::CoopView& view)
{
	const bool remote = view.role == game::CoopView::Role::client;
	constexpr ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg;
	if (!ImGui::BeginTable("hashes", remote ? 3 : 2, flags))
	{
		return;
	}
	ImGui::TableSetupColumn("Domain");
	ImGui::TableSetupColumn(remote ? "Here" : "Snapshot");
	if (remote)
	{
		ImGui::TableSetupColumn("Host");
	}
	ImGui::TableHeadersRow();
	for (std::size_t d = 0; d < game::domain_count; ++d)
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(std::string(game::to_string(static_cast<game::Domain>(d))).c_str());
		const bool differs = remote && view.local[d] != view.remote[d] && view.local[d] != 0;
		ImGui::TableNextColumn();
		ImGui::TextColored(differs ? differ_color : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%016llx",
			static_cast<unsigned long long>(view.local[d]));
		if (remote)
		{
			ImGui::TableNextColumn();
			ImGui::Text("%016llx", static_cast<unsigned long long>(view.remote[d]));
		}
	}
	ImGui::EndTable();
}

// A map change any player leads
void travel_lines(const game::CoopView& view)
{
	if (view.role == game::CoopView::Role::host)
	{
		if (const auto& pending = view.travel_pending)
		{
			ImGui::TextWrapped("Player %u waits to go to %s ('%s', %s); the host waits for %s",
				static_cast<unsigned>(pending->requester), pending->level.c_str(), pending->tag.c_str(),
				pending->call.c_str(), pending->waits_for.c_str());
		}
		else
		{
			ImGui::TextColored(dim_color, "No player's map change waits");
		}
	}
	else if (view.travel_requested)
	{
		ImGui::TextUnformatted("This client's map change waits for the host");
	}
	else
	{
		ImGui::TextColored(dim_color, "No map change of this client waits");
	}
	if (view.travel_started_us != 0)
	{
		ImGui::Text("Last led by player %u, %llu s ago", static_cast<unsigned>(view.travel_leader),
			static_cast<unsigned long long>((net::steady_now_us() - view.travel_started_us) / 1'000'000));
	}
	else
	{
		ImGui::TextColored(dim_color, "Nobody has led the party yet");
	}
	const game::TravelCounts& counts = view.travel_counts;
	ImGui::Text("Requests %llu, carried out %llu, taken along %llu, malformed %llu",
		static_cast<unsigned long long>(counts.requests), static_cast<unsigned long long>(counts.carried_out),
		static_cast<unsigned long long>(counts.taken_along), static_cast<unsigned long long>(counts.malformed));
	std::string dropped;
	for (std::size_t i = 0; i < counts.dropped.size(); ++i)
	{
		if (counts.dropped[i] != 0)
		{
			dropped += std::format("{}{} {}", dropped.empty() ? "" : ", ",
				game::to_string(static_cast<game::TransitionDrop>(i + 1)), counts.dropped[i]);
		}
	}
	ImGui::TextWrapped("Dropped: %s", dropped.empty() ? "none" : dropped.c_str());
	std::string sleeping;
	for (const std::uint8_t player : view.travel_sleeping)
	{
		sleeping += std::format("{}{}", sleeping.empty() ? "" : ", ", player);
	}
	if (sleeping.empty())
	{
		ImGui::TextColored(
			dim_color, "No other player's sleep shown; %llu so far", static_cast<unsigned long long>(counts.sleeps));
	}
	else
	{
		ImGui::Text("Showing the sleep of player %s, %s; %llu so far", sleeping.c_str(),
			view.travel_faded ? "faded" : "not faded here", static_cast<unsigned long long>(counts.sleeps));
	}
}

// Shared cinematics
void cinematics_lines(const game::CinematicsView& view)
{
	ImGui::Text("Here: %s", view.here ? "a cutscene plays" : "none");
	if (view.taking.empty())
	{
		ImGui::TextColored(dim_color, "No shared cutscene under way");
	}
	for (const game::CinematicsView::Taking& taking : view.taking)
	{
		ImGui::TextWrapped("%s from player %u: %s%s%s%s", game::describe(taking.key).c_str(),
			static_cast<unsigned>(taking.origin), std::string(game::to_string(taking.part)).c_str(),
			taking.copy ? ", a copy" : "", taking.matched ? ", matched" : "",
			taking.paused ? std::format(", paused by player {}", taking.paused_by).c_str() : "");
		ImGui::PushStyleColor(ImGuiCol_Text, dim_color);
		ImGui::TextWrapped("%s%s%s", taking.sequence.c_str(), taking.id.empty() ? "" : ", ID ", taking.id.c_str());
		ImGui::PopStyleColor();
		for (const game::CinematicsView::Participant& participant : taking.participants)
		{
			ImGui::BulletText("player %u: %s%s%s", static_cast<unsigned>(participant.player),
				participant.ready ? "ready" : "not ready", participant.ended ? ", ended" : "",
				participant.voted ? ", voted to skip" : "");
		}
		if (!taking.waiting.empty())
		{
			std::string waiting;
			for (const std::uint8_t player : taking.waiting)
			{
				waiting += std::format("{}{}", waiting.empty() ? "" : ", ", player);
			}
			ImGui::Text("The start waits for players %s", waiting.c_str());
		}
	}
	if (view.asked != 0)
	{
		ImGui::Text("Own cutscenes the host has yet to answer: %zu", view.asked);
	}
	for (const game::CinematicsView::Last& last : view.last)
	{
		ImGui::PushStyleColor(ImGuiCol_Text, last.end == game::CinematicsView::End::failed ? differ_color : dim_color);
		ImGui::TextWrapped("%s from player %u: %s (%s)", game::describe(last.key).c_str(),
			static_cast<unsigned>(last.origin), std::string(game::to_string(last.end)).c_str(), last.sequence.c_str());
		ImGui::PopStyleColor();
	}
	ImGui::TextWrapped("Shared %llu, copies %llu, matched %llu, refused %llu, failed %llu, skipped %llu, pauses %llu, "
					   "malformed %llu",
		static_cast<unsigned long long>(view.shared), static_cast<unsigned long long>(view.copies),
		static_cast<unsigned long long>(view.matched), static_cast<unsigned long long>(view.refused),
		static_cast<unsigned long long>(view.failed), static_cast<unsigned long long>(view.skipped),
		static_cast<unsigned long long>(view.pauses), static_cast<unsigned long long>(view.malformed));
}

// Each player's dialogue view
void dialogues_lines(const game::DialoguesView& view)
{
	if (view.views.empty())
	{
		ImGui::TextColored(dim_color, "No dialogue seen yet");
	}
	for (const game::DialoguesView::Shown& shown : view.views)
	{
		ImGui::BulletText("player %u: %s %u, %s", static_cast<unsigned>(shown.talker),
			std::string(game::to_string(shown.kind)).c_str(), static_cast<unsigned>(shown.number),
			std::string(game::to_string(shown.step)).c_str());
	}
	if (view.watching)
	{
		ImGui::Text("Watching player %u%s%s", static_cast<unsigned>(*view.watching),
			view.suspended ? " (suspended)" : "", view.native ? " in the game's dialogue box" : "");
	}
	for (const game::DialoguesView::Watcher& watcher : view.watchers)
	{
		ImGui::BulletText("player %u watches player %u", static_cast<unsigned>(watcher.player),
			static_cast<unsigned>(watcher.talker));
	}
	ImGui::Text(
		"Sent %llu, received %llu, watches %llu, presses refused %llu, texts not built here %llu, malformed %llu",
		static_cast<unsigned long long>(view.sent), static_cast<unsigned long long>(view.received),
		static_cast<unsigned long long>(view.watches), static_cast<unsigned long long>(view.refused),
		static_cast<unsigned long long>(view.unbuilt), static_cast<unsigned long long>(view.malformed));
}

} // namespace

void game_window(bool* open, game::Coop* coop)
{
	ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 26.0f, 0.0f), ImGuiCond_FirstUseEver);
	if (!ImGui::Begin("Game", open))
	{
		ImGui::End();
		return;
	}
	if (coop == nullptr)
	{
		ImGui::TextUnformatted("No game layer: networking is off.");
		ImGui::End();
		return;
	}
	const auto view = coop->view();
	if (!view->available)
	{
		ImGui::TextColored(differ_color, "Unavailable: %s", view->unavailable.c_str());
		ImGui::End();
		return;
	}

	ImGui::Text("Role: %s", role_text(view->role));
	if (view->role == game::CoopView::Role::host)
	{
		ImGui::Text("Paused: %s, waiting for: %s", view->paused ? "yes" : "no",
			std::string(game::to_string(view->busy)).c_str());
		for (const game::CoopView::Player& player : view->players)
		{
			ImGui::BulletText("player %u: %s%s%s", static_cast<unsigned>(player.id),
				std::string(game::to_string(player.state)).c_str(), player.differing != 0 ? ", differs: " : "",
				player.differing != 0 ? game::describe(player.differing).c_str() : "");
		}
		if (!view->error.empty())
		{
			ImGui::TextColored(differ_color, "%s", view->error.c_str());
		}
	}
	else
	{
		ImGui::Text("State: %s, host: %s (%s)", std::string(game::to_string(view->state)).c_str(),
			std::string(game::to_string(view->host_state)).c_str(), std::string(game::to_string(view->busy)).c_str());
		if (view->failure != game::LoadResult::ok)
		{
			ImGui::TextColored(differ_color, "Last failure: %s", std::string(game::to_string(view->failure)).c_str());
		}
	}

	ImGui::SeparatorText("Travel");
	travel_lines(*view);

	ImGui::SeparatorText("Cinematics");
	cinematics_lines(view->cinematics);

	ImGui::SeparatorText("Dialogues");
	dialogues_lines(view->dialogues);

	ImGui::SeparatorText("Saves");
	ImGui::Text("Isolation: %s, kept off the disk: %llu", view->isolated ? "on" : "off",
		static_cast<unsigned long long>(view->kept_out));
	ImGui::TextWrapped(
		"Folder: %s", view->save_folder.empty() ? "not known yet" : core::text::to_utf8(view->save_folder).c_str());

	ImGui::SeparatorText("Snapshot");
	if (view->snapshot == 0)
	{
		ImGui::TextColored(dim_color, "None yet");
	}
	else
	{
		ImGui::Text("Snapshot %u, %zu bytes", view->snapshot, view->snapshot_size);
		hashes_table(*view);
	}
	if (ImGui::Button("Resync"))
	{
		coop->request_resync();
	}
	ImGui::SameLine();
	if (ImGui::Button("Save the last snapshot to a file"))
	{
		coop->save_last_snapshot();
	}
	ImGui::End();
}

} // namespace e33::ui::windows
