#include "windows.hpp"

#include "../ui_logic.hpp"

#include <e33/core/perf.hpp>
#include <e33/core/text.hpp>

#include <imgui.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace e33::ui::windows
{

namespace
{

constexpr ImVec4 dim_color{ 0.65f, 0.65f, 0.65f, 1.0f };
constexpr ImVec4 good_color{ 0.45f, 0.85f, 0.45f, 1.0f };
constexpr ImVec4 bad_color{ 0.95f, 0.45f, 0.40f, 1.0f };

// The height the section under the table takes: the table fills the rest
float build_check_height(const BuildCheckView& view)
{
	const int lines = 1 + (view.done ? 4 : 0) + (view.journal.empty() ? 0 : 1);
	return ImGui::GetStyle().ItemSpacing.y + ImGui::GetFrameHeightWithSpacing()
		   + static_cast<float>(lines) * ImGui::GetTextLineHeightWithSpacing();
}

void build_check_section(HookStatsProvider& provider, const BuildCheckView& view)
{
	ImGui::Separator();
	ImGui::TextUnformatted("Build check");
	ImGui::BeginDisabled(view.running || !view.refused.empty());
	if (ImGui::Button("Check this build"))
	{
		provider.start_build_check();
	}
	ImGui::EndDisabled();
	if (view.running || !view.refused.empty())
	{
		ImGui::SameLine();
		ImGui::TextColored(dim_color, "%s", view.running ? "checking..." : view.refused.c_str());
	}
	if (view.done)
	{
		ImGui::Text("Reference: %s", view.reference.c_str());
		ImGui::Text("Signatures %zu/%zu, hooks %zu/%zu, names %zu/%zu; owners loaded %zu, not loadable %zu",
			view.signatures_found, view.signatures, view.hooks_found, view.hooks, view.names_found, view.names,
			view.owners_loaded, view.owners_not_loadable);
		if (view.failed == 0)
		{
			ImGui::TextColored(good_color, "Everything resolved");
		}
		else
		{
			ImGui::TextColored(bad_color, "%zu did not resolve", view.failed);
		}
		if (view.report.empty())
		{
			ImGui::TextColored(bad_color, "The report could not be written; see the log");
		}
		else
		{
			ImGui::Text("Report: %s", view.report.c_str());
		}
	}
	if (!view.journal.empty())
	{
		ImGui::Text("Journal: %s, %zu entries", view.journal.c_str(), view.journal_entries);
	}
}

} // namespace

void hook_stats_window(bool* open, HookStatsProvider* provider)
{
	if (!ImGui::Begin("Hook stats", open))
	{
		ImGui::End();
		return;
	}
	if (provider == nullptr)
	{
		ImGui::TextUnformatted("no hook-stats provider");
		ImGui::End();
		return;
	}

	const std::vector<HookStatsRow> rows = provider->rows();
	const BuildCheckView check = provider->build_check();
	// Each hook's callback time per second, rolled while the window shows
	static HookTimes times;
	const std::vector<std::uint64_t> per_second = times.roll(rows, core::perf::Clock::now());
	ImGui::Text("%d hooks", static_cast<int>(rows.size()));
	constexpr ImGuiTableFlags flags
		= ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable;
	if (ImGui::BeginTable("hooks", 5, flags, ImVec2(0.0f, -build_check_height(check))))
	{
		ImGui::TableSetupColumn("path", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("pre", ImGuiTableColumnFlags_WidthFixed);
		ImGui::TableSetupColumn("post", ImGuiTableColumnFlags_WidthFixed);
		ImGui::TableSetupColumn("skipped", ImGuiTableColumnFlags_WidthFixed);
		ImGui::TableSetupColumn("us/s", ImGuiTableColumnFlags_WidthFixed);
		ImGui::TableHeadersRow();
		for (std::size_t i = 0; i < rows.size(); ++i)
		{
			const HookStatsRow& row = rows[i];
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(core::text::to_utf8(row.path).c_str());
			ImGui::TableNextColumn();
			ImGui::Text("%llu", static_cast<unsigned long long>(row.pre));
			ImGui::TableNextColumn();
			ImGui::Text("%llu", static_cast<unsigned long long>(row.post));
			ImGui::TableNextColumn();
			ImGui::Text("%llu", static_cast<unsigned long long>(row.skipped));
			ImGui::TableNextColumn();
			ImGui::Text("%llu", static_cast<unsigned long long>(per_second[i] / 1000));
		}
		ImGui::EndTable();
	}
	build_check_section(*provider, check);
	ImGui::End();
}

} // namespace e33::ui::windows
