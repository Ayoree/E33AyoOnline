// The dev Avatars window.
#include "windows.hpp"

#include "../ui_logic.hpp"

#include <e33/game/coop.hpp>
#include <e33/game/replication_view.hpp>

#include <imgui.h>

#include <cstdint>
#include <string>

namespace e33::ui::windows
{

namespace
{

constexpr ImVec4 dim_color{ 0.65f, 0.65f, 0.65f, 1.0f };
constexpr ImGuiTableFlags table_flags
	= ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit;

unsigned long long ull(std::uint64_t value)
{
	return static_cast<unsigned long long>(value);
}

void avatars_table(const game::ReplicationView& view)
{
	if (view.avatars.empty())
	{
		ImGui::TextColored(dim_color, "No other players");
		return;
	}
	if (!ImGui::BeginTable("avatars", 9, table_flags))
	{
		return;
	}
	for (const char* column :
		{ "Player", "Character", "Presence", "Samples", "Delay, ms", "Age, ms", "Avatar", "Montage", "Mode" })
	{
		ImGui::TableSetupColumn(column);
	}
	ImGui::TableHeadersRow();
	for (const game::ReplicationView::AvatarRow& row : view.avatars)
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::Text("%u", static_cast<unsigned>(row.player));
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(walker_text(row.character, row.stand_in).c_str());
		ImGui::TableNextColumn();
		ImGui::Text("%s%s", row.presence.c_str(), row.same_map ? "" : " (another map)");
		ImGui::TableNextColumn();
		ImGui::Text("%zu", row.samples);
		ImGui::TableNextColumn();
		ImGui::Text("%.0f%s", static_cast<double>(row.delay_us) / 1000.0, row.extrapolating ? " (ahead)" : "");
		ImGui::TableNextColumn();
		if (row.newest_age_us)
		{
			ImGui::Text("%.0f", static_cast<double>(*row.newest_age_us) / 1000.0);
		}
		else
		{
			ImGui::TextColored(dim_color, "-");
		}
		ImGui::TableNextColumn();
		ImGui::Text("%s%s", row.state.c_str(), row.aiming ? ", aiming" : "");
		ImGui::TableNextColumn();
		if (row.montage != 0)
		{
			ImGui::Text("%016llx", ull(row.montage));
		}
		else
		{
			ImGui::TextColored(dim_color, "-");
		}
		ImGui::TableNextColumn();
		ImGui::Text("%u/%u", static_cast<unsigned>(row.movement_mode), static_cast<unsigned>(row.custom_mode));
	}
	ImGui::EndTable();
}

void links_table(const game::ReplicationView& view)
{
	ImGui::SeparatorText("State links");
	if (view.links.empty())
	{
		ImGui::TextColored(dim_color, "None");
		return;
	}
	if (!ImGui::BeginTable("links", 6, table_flags))
	{
		return;
	}
	for (const char* column : { "Player", "Sent", "Received", "Acknowledged", "Left out", "Empty" })
	{
		ImGui::TableSetupColumn(column);
	}
	ImGui::TableHeadersRow();
	for (const game::ReplicationView::LinkRow& row : view.links)
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::Text("%u", static_cast<unsigned>(row.player));
		ImGui::TableNextColumn();
		ImGui::Text("%u", row.sent);
		ImGui::TableNextColumn();
		ImGui::Text("%u", row.received);
		ImGui::TableNextColumn();
		ImGui::Text("%zu", row.acknowledged);
		ImGui::TableNextColumn();
		ImGui::Text("%zu", row.left_out);
		ImGui::TableNextColumn();
		ImGui::Text("%llu", ull(row.empty));
	}
	ImGui::EndTable();
}

} // namespace

void state_links(const game::ReplicationView& view)
{
	links_table(view);
}

void avatars_window(bool* open, game::Coop* coop)
{
	ImGui::SetNextWindowSize(
		ImVec2(ImGui::GetFontSize() * 40.0f, ImGui::GetFontSize() * 20.0f), ImGuiCond_FirstUseEver);
	if (!ImGui::Begin("Avatars", open))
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
	const auto view = coop->replication_view();
	ImGui::Text("This player: %s, walking as %s; the game's companions %s", view->presence.c_str(),
		walker_text(view->character, view->stand_in).c_str(), view->companions ? "on" : "off");
	ImGui::Text(
		"Switches %llu, players watching for want of a character %llu", ull(view->switches), ull(view->watchers));
	std::string skipped;
	for (const auto& [function, count] : view->puppet_skips)
	{
		skipped += (skipped.empty() ? "" : ", ") + function + " " + std::to_string(count);
	}
	ImGui::TextWrapped("Skipped on another player's Esquie: %s", skipped.c_str());
	ImGui::Text(
		"The others' free aim shots: %llu shown, %llu not shown", ull(view->shots_shown), ull(view->shots_missed));
	avatars_table(*view);
	links_table(*view);
	ImGui::End();
}

} // namespace e33::ui::windows
