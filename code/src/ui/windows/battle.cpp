#include "windows.hpp"

#include <e33/game/battle_view.hpp>
#include <e33/game/coop.hpp>
#include <e33/net/session.hpp>

#include <imgui.h>

#include <algorithm>
#include <format>
#include <string>

namespace e33::ui::windows
{

namespace
{

std::string player_name(const net::SessionView* session, std::uint8_t player)
{
	if (session != nullptr)
	{
		const auto found = std::ranges::find(session->players, player, &net::PlayerView::id);
		if (found != session->players.end())
		{
			return found->name;
		}
	}
	return std::format("player {}", player);
}

} // namespace

void battle_window(bool* open, game::Coop* coop, net::Session* session)
{
	if (!ImGui::Begin("Battle", open))
	{
		ImGui::End();
		return;
	}
	const auto battle = coop != nullptr ? coop->battle_view() : nullptr;
	if (battle == nullptr)
	{
		ImGui::TextUnformatted("No game layer.");
		ImGui::End();
		return;
	}
	const auto view = session != nullptr ? session->view() : nullptr;
	if (!battle->active)
	{
		ImGui::Text("No shared battle. Last: %u", battle->battle);
		if (battle->kept_start)
		{
			ImGui::Text("%s's battle waits for this game's menus to close",
				player_name(view.get(), *battle->kept_start).c_str());
		}
	}
	else
	{
		ImGui::Text("Battle %u, seed %016llx", battle->battle, static_cast<unsigned long long>(battle->seed));
		ImGui::Text("Turn %u: %s%s", battle->turn, battle->character.c_str(),
			battle->owner ? std::format(", {}", player_name(view.get(), *battle->owner)).c_str() : "");
		if (!battle->hold.empty())
		{
			ImGui::Text("Holding %s", battle->hold.c_str());
		}
		if (!battle->trail.empty())
		{
			ImGui::Text("Trailing %s", battle->trail.c_str());
		}
		if (!battle->slow.empty())
		{
			ImGui::Text("Slow motion: %s", battle->slow.c_str());
		}
		if (battle->waiting_for)
		{
			ImGui::Text("Waiting for %s", player_name(view.get(), *battle->waiting_for).c_str());
		}
		if (!battle->ready.empty())
		{
			std::string ready;
			for (const std::uint8_t player : battle->ready)
			{
				ready += (ready.empty() ? "" : ", ") + player_name(view.get(), player);
			}
			ImGui::Text("Ready for the next turn: %s", ready.c_str());
		}
		if (ImGui::BeginTable("owners", 2, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg))
		{
			ImGui::TableSetupColumn("Hero");
			ImGui::TableSetupColumn("Player");
			ImGui::TableHeadersRow();
			for (const game::BattleView::Owner& owner : battle->owners)
			{
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(owner.hero.c_str());
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(player_name(view.get(), owner.player).c_str());
			}
			ImGui::EndTable();
		}
	}
	const game::BattleView::Counts& counts = battle->counts;
	ImGui::SeparatorText("Counts");
	ImGui::Text("Draws %llu, actions %llu, enemy actions %llu (sent after a client's own pick %llu, without one %llu)",
		static_cast<unsigned long long>(counts.draws), static_cast<unsigned long long>(counts.actions),
		static_cast<unsigned long long>(counts.enemy_actions), static_cast<unsigned long long>(counts.enemy_waits),
		static_cast<unsigned long long>(counts.enemy_waits_given_up));
	ImGui::Text("Guards %llu, combos %llu, holds %llu (projectiles %llu, own flow %llu), attacker's code behind a "
				"hold %llu",
		static_cast<unsigned long long>(counts.guards), static_cast<unsigned long long>(counts.combos),
		static_cast<unsigned long long>(counts.holds), static_cast<unsigned long long>(counts.projectile_holds),
		static_cast<unsigned long long>(counts.flow_holds), static_cast<unsigned long long>(counts.entries_deferred));
	ImGui::Text("Sequences trailed %llu; holds in a sequence followed %llu, decided %llu; calls a slow motion reached "
				"%llu",
		static_cast<unsigned long long>(counts.trails), static_cast<unsigned long long>(counts.follower_holds),
		static_cast<unsigned long long>(counts.decider_holds), static_cast<unsigned long long>(counts.calls_deferred));
	ImGui::Text("Combo histories %llu, windows ended at their track's hit %llu, keyframes behind a hold %llu",
		static_cast<unsigned long long>(counts.combo_histories),
		static_cast<unsigned long long>(counts.windows_ended_at_hit),
		static_cast<unsigned long long>(counts.keyframes_deferred));
	ImGui::Text("Exit point verdicts %llu, keyframes skipped after a stop %llu",
		static_cast<unsigned long long>(counts.exit_points),
		static_cast<unsigned long long>(counts.keyframes_after_stop));
	ImGui::Text("Jump counters %llu, free aim shots %llu, repairs %llu", static_cast<unsigned long long>(counts.jumps),
		static_cast<unsigned long long>(counts.shots), static_cast<unsigned long long>(counts.repairs));
	ImGui::Text("Differences: turn order %llu, enemy actions %llu, battle state %llu; hits outside a hold point %llu",
		static_cast<unsigned long long>(counts.turn_differences),
		static_cast<unsigned long long>(counts.enemy_differences),
		static_cast<unsigned long long>(counts.state_differences),
		static_cast<unsigned long long>(counts.outside_hold_point));
	if (!battle->state_difference.empty())
	{
		ImGui::TextWrapped("Last state difference: %s", battle->state_difference.c_str());
	}
	if (!battle->repair.empty())
	{
		ImGui::TextWrapped("Last repair: %s", battle->repair.c_str());
	}
	if (battle->active && coop != nullptr)
	{
		const auto coop_view = coop->view();
		if (coop_view != nullptr && coop_view->role == game::CoopView::Role::client && ImGui::Button("Take 10 HP here"))
		{
			coop->take_hp_here();
		}
	}
	ImGui::End();
}

} // namespace e33::ui::windows
