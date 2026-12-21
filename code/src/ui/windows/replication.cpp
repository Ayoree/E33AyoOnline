// Live replication statistics and state.
#include "windows.hpp"

#include <e33/game/coop.hpp>
#include <e33/game/replication_view.hpp>
#include <e33/net/session.hpp>

#include <imgui.h>

#include <cstdint>
#include <format>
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

using View = game::ReplicationView;

unsigned long long ull(std::uint64_t value)
{
	return static_cast<unsigned long long>(value);
}

// Milliseconds since an entry's host time
double age_ms(const net::Session* session, std::uint64_t host_time_us)
{
	const std::uint64_t now = session != nullptr ? session->host_time_us() : 0;
	return now > host_time_us ? static_cast<double>(now - host_time_us) / 1000.0 : 0.0;
}

void header(const View& view)
{
	const bool host = view.role == game::CoopView::Role::host;
	ImGui::Text("Role: %s%s%s", host ? "host" : (view.role == game::CoopView::Role::client ? "client" : "none"),
		host ? "" : ", ", host ? "" : view.mode.c_str());
	ImGui::Text("%s seq %u, snapshot cut %u, held %zu (dropped by the cut %llu, overflows %llu)",
		host ? "Last" : "Applied", view.seq, view.cut, view.held, ull(view.cut_dropped), ull(view.overflows));
	ImGui::Text("Malformed %llu, refused %llu, state sent last tick: %zu bytes", ull(view.malformed), ull(view.refused),
		view.state_bytes);
}

void ids(const View& view)
{
	ImGui::SeparatorText("Network IDs");
	if (!view.ids_off.empty())
	{
		ImGui::TextColored(bad_color, "Placed IDs off: %s", view.ids_off.c_str());
	}
	ImGui::Text("Placed %zu, bound %zu, ambiguous %zu", view.placed, view.bound, view.ambiguous);
	const std::string title = "Levels (" + std::to_string(view.levels.size()) + ")###levels";
	if (ImGui::CollapsingHeader(title.c_str()) && ImGui::BeginTable("levels", 4, table_flags))
	{
		ImGui::TableSetupColumn("Level");
		ImGui::TableSetupColumn("Actors");
		ImGui::TableSetupColumn("Ambiguous");
		ImGui::TableSetupColumn("Walk, us");
		ImGui::TableHeadersRow();
		for (const View::Level& level : view.levels)
		{
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(level.name.c_str());
			ImGui::TableNextColumn();
			ImGui::Text("%zu", level.entries);
			ImGui::TableNextColumn();
			ImGui::Text("%zu", level.ambiguous);
			ImGui::TableNextColumn();
			ImGui::Text("%llu", ull(level.walk_us));
		}
		ImGui::EndTable();
	}
}

void ownership(const View& view)
{
	ImGui::SeparatorText("Ownership");
	if (view.owners.empty())
	{
		ImGui::TextColored(dim_color, "The host owns every ID; each player owns its player ID");
		return;
	}
	for (const View::OwnerRow& owner : view.owners)
	{
		ImGui::BulletText("%s: player %u", owner.id.c_str(), static_cast<unsigned>(owner.player));
	}
}

void subsystems(const View& view)
{
	ImGui::SeparatorText("Subsystems");
	if (!ImGui::BeginTable("subsystems", 7, table_flags))
	{
		return;
	}
	ImGui::TableSetupColumn("Name");
	ImGui::TableSetupColumn("Events in");
	ImGui::TableSetupColumn("Events out");
	ImGui::TableSetupColumn("Requests in");
	ImGui::TableSetupColumn("Requests out");
	ImGui::TableSetupColumn("Forwarded in");
	ImGui::TableSetupColumn("Dropped");
	ImGui::TableHeadersRow();
	for (const View::SubsystemRow& row : view.subsystems)
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(row.name.c_str());
		for (const std::uint64_t count :
			{ row.events_in, row.events_out, row.requests_in, row.requests_out, row.forwarded_in, row.dropped })
		{
			ImGui::TableNextColumn();
			ImGui::Text("%llu", ull(count));
		}
	}
	ImGui::EndTable();
}

void streams(const View& view, const net::Session* session)
{
	ImGui::SeparatorText("State streams");
	if (view.streams.empty())
	{
		ImGui::TextColored(dim_color, "None");
		return;
	}
	if (!ImGui::BeginTable("streams", 5, table_flags))
	{
		return;
	}
	ImGui::TableSetupColumn("ID");
	ImGui::TableSetupColumn("Stream");
	ImGui::TableSetupColumn("Bytes");
	ImGui::TableSetupColumn("Entries");
	ImGui::TableSetupColumn("Age, ms");
	ImGui::TableHeadersRow();
	for (const View::StreamRow& row : view.streams)
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::Text("%s%s", row.id.c_str(), row.own ? " (own)" : "");
		ImGui::TableNextColumn();
		ImGui::Text("%u", static_cast<unsigned>(row.stream));
		ImGui::TableNextColumn();
		ImGui::Text("%zu", row.bytes);
		ImGui::TableNextColumn();
		ImGui::Text("%llu", ull(row.entries));
		ImGui::TableNextColumn();
		ImGui::Text("%.1f", age_ms(session, row.host_time_us));
	}
	ImGui::EndTable();
}

void points(const View& view)
{
	ImGui::SeparatorText("Decision points");
	if (!ImGui::BeginTable("points", 10, table_flags))
	{
		return;
	}
	for (const char* column :
		{ "Point", "Decider", "Epoch", "Decided", "Hits", "Misses", "Late", "Waiting", "Draws", "Seed" })
	{
		ImGui::TableSetupColumn(column);
	}
	ImGui::TableHeadersRow();
	for (const View::PointRow& row : view.points)
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(row.name.c_str());
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(row.decider.c_str());
		ImGui::TableNextColumn();
		ImGui::Text("%u", static_cast<unsigned>(row.epoch));
		for (const std::uint64_t count :
			{ row.decided, row.hits, row.misses, row.late, static_cast<std::uint64_t>(row.waiting), row.draws })
		{
			ImGui::TableNextColumn();
			ImGui::Text("%llu", ull(count));
		}
		ImGui::TableNextColumn();
		if (row.decider == "seeded")
		{
			ImGui::Text("%016llx", ull(row.seed));
		}
	}
	ImGui::EndTable();
}

void flags(const View& view)
{
	ImGui::SeparatorText("Story flags");
	ImGui::Text("Sent %llu, applied %llu, already equal %llu, unknown %llu", ull(view.flags_sent),
		ull(view.flags_applied), ull(view.flags_equal), ull(view.flags_unknown));
	if (view.flags.empty() || !ImGui::BeginTable("flags", 4, table_flags))
	{
		return;
	}
	ImGui::TableSetupColumn("Flag");
	ImGui::TableSetupColumn("Value");
	ImGui::TableSetupColumn("From");
	ImGui::TableSetupColumn("Here");
	ImGui::TableHeadersRow();
	for (const View::FlagChange& change : view.flags)
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(change.name.c_str());
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(change.value ? "true" : "false");
		ImGui::TableNextColumn();
		ImGui::Text("player %u", static_cast<unsigned>(change.origin));
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(change.applied ? "written" : "had it");
	}
	ImGui::EndTable();
}

void inventory(const View& view)
{
	ImGui::SeparatorText("Inventory");
	ImGui::Text("Sent %llu, applied %llu, echoes %llu, failed %llu, waiting %zu, dropped %llu, malformed %llu, skipped "
				"in a cutscene %llu",
		ull(view.inventory_sent), ull(view.inventory_applied), ull(view.inventory_echoes), ull(view.inventory_failed),
		view.inventory_waiting, ull(view.inventory_dropped), ull(view.inventory_malformed),
		ull(view.inventory_skipped));
	if (view.inventory.empty() || !ImGui::BeginTable("inventory", 6, table_flags))
	{
		return;
	}
	for (const char* column : { "Change", "Item", "Amount", "From", "Number", "Here" })
	{
		ImGui::TableSetupColumn(column);
	}
	ImGui::TableHeadersRow();
	for (const View::InventoryChange& change : view.inventory)
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(change.change.c_str());
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(change.name.c_str());
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(change.amount.c_str());
		ImGui::TableNextColumn();
		ImGui::Text("player %u", static_cast<unsigned>(change.origin));
		ImGui::TableNextColumn();
		ImGui::Text("%u", change.number);
		ImGui::TableNextColumn();
		if (change.missed)
		{
			ImGui::TextColored(bad_color, "%s", change.state.c_str());
		}
		else
		{
			ImGui::TextUnformatted(change.state.c_str());
		}
	}
	ImGui::EndTable();
}

void changes(const std::vector<View::ChangeRow>& rows, const char* id)
{
	if (rows.empty() || !ImGui::BeginTable(id, 3, table_flags))
	{
		return;
	}
	for (const char* column : { "Change", "From", "Here" })
	{
		ImGui::TableSetupColumn(column);
	}
	ImGui::TableHeadersRow();
	for (const View::ChangeRow& change : rows)
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(change.change.c_str());
		ImGui::TableNextColumn();
		ImGui::Text("player %u", static_cast<unsigned>(change.origin));
		ImGui::TableNextColumn();
		if (change.missed)
		{
			ImGui::TextColored(bad_color, "%s", change.state.c_str());
		}
		else
		{
			ImGui::TextUnformatted(change.state.c_str());
		}
	}
	ImGui::EndTable();
}

void world(const View& view)
{
	ImGui::SeparatorText("World");
	ImGui::Text(
		"Sent %llu, applied %llu, equal %llu, no object %llu, failed %llu, echoes %llu, waiting %zu, malformed %llu",
		ull(view.world_sent), ull(view.world_applied), ull(view.world_equal), ull(view.world_stored),
		ull(view.world_failed), ull(view.world_echoes), view.world_waiting, ull(view.world_malformed));
	ImGui::Text("Chests granted %llu, refused %llu; objects indexed %zu; unload writes skipped %llu",
		ull(view.claims_granted), ull(view.claims_refused), view.world_indexed, ull(view.world_unloads));
	for (const View::ClaimRow& claim : view.claims)
	{
		ImGui::Text("Held: %s by player %u", claim.chest.c_str(), static_cast<unsigned>(claim.player));
	}
	ImGui::Text("Zones in play elsewhere %zu; runs held here %llu", view.zones.size(), ull(view.zones_held));
	for (const View::ZoneRow& zone : view.zones)
	{
		ImGui::Text("In play: %s for player %u", zone.zone.c_str(), static_cast<unsigned>(zone.player));
	}
	changes(view.world, "world");
}

void story(const View& view)
{
	ImGui::SeparatorText("Story");
	ImGui::Text("Sent %llu, applied %llu, equal %llu, failed %llu, malformed %llu; game actions after a battle "
				"skipped %llu",
		ull(view.story_sent), ull(view.story_applied), ull(view.story_equal), ull(view.story_failed),
		ull(view.story_malformed), ull(view.story_skipped));
	changes(view.story, "story");
}

void roster(const View& view)
{
	ImGui::SeparatorText("Roster");
	ImGui::Text(
		"Sent %llu, applied %llu, equal %llu, failed %llu, held %zu, dropped %llu, refused %llu, malformed %llu",
		ull(view.roster_sent), ull(view.roster_applied), ull(view.roster_equal), ull(view.roster_failed),
		view.roster_held, ull(view.roster_dropped), ull(view.roster_refused), ull(view.roster_malformed));
	changes(view.roster, "roster");
}

void progression(const View& view)
{
	ImGui::SeparatorText("Progression");
	ImGui::Text("Sent %llu, applied %llu, echoes run again %llu, echoes skipped %llu, waiting %zu, failed %llu, "
				"dropped %llu, refused %llu, malformed %llu",
		ull(view.progression_sent), ull(view.progression_applied), ull(view.progression_echoes_run),
		ull(view.progression_echoes_skipped), view.progression_waiting, ull(view.progression_failed),
		ull(view.progression_dropped), ull(view.progression_refused), ull(view.progression_malformed));
	changes(view.progression, "progression");
}

void world_enemies(const View& view)
{
	ImGui::SeparatorText("World enemies");
	ImGui::Text(
		"Loaded %zu: driven here %zu, puppets %zu", view.enemies_loaded, view.enemies_driven, view.enemies_puppets);
	ImGui::Text("Takes sent %llu, granted %llu, refused %llu; stuns sent %llu, run %llu; samples %llu, malformed %llu",
		ull(view.takes_sent), ull(view.takes_granted), ull(view.takes_refused), ull(view.stuns_sent),
		ull(view.stuns_run), ull(view.enemy_samples), ull(view.enemies_malformed));
	const auto& by_change = view.enemy_samples_by_change;
	ImGui::Text("Samples: first %llu, discrete %llu, moved %llu, turned %llu, montage %llu", ull(by_change[0]),
		ull(by_change[1]), ull(by_change[2]), ull(by_change[3]), ull(by_change[4]));
	ImGui::Text("Puppets' calls skipped %llu, flee stuns left to the driver %llu; engages of an enemy not loaded here "
				"%llu",
		ull(view.puppet_calls_skipped), ull(view.flee_stuns_left), ull(view.hostless_engages));
	std::string hits = "Breaks and hits:";
	for (const View::HitRow& row : view.hits)
	{
		hits += std::format(" {} sent {}, replayed {}, skipped {};", row.type, row.sent, row.replayed, row.skipped);
	}
	hits += std::format(" malformed {}", view.hits_malformed);
	ImGui::TextWrapped("%s", hits.c_str());
	if (view.enemies.empty() || !ImGui::BeginTable("enemies", 5, table_flags))
	{
		return;
	}
	for (const char* column : { "Enemy", "Driver", "Here", "State", "Samples" })
	{
		ImGui::TableSetupColumn(column);
	}
	ImGui::TableHeadersRow();
	for (const View::EnemyRow& enemy : view.enemies)
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(enemy.id.c_str());
		ImGui::TableNextColumn();
		ImGui::Text("player %u", static_cast<unsigned>(enemy.driver));
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(enemy.driven ? "driven" : enemy.asking ? "puppet, asking" : "puppet");
		ImGui::TableNextColumn();
		ImGui::Text(
			"%s%s", enemy.state.empty() ? "-" : enemy.state.c_str(), enemy.extrapolating ? ", extrapolated" : "");
		ImGui::TableNextColumn();
		if (enemy.driven)
		{
			ImGui::Text("%llu, last %s", ull(enemy.samples), enemy.change.empty() ? "-" : enemy.change.c_str());
		}
	}
	ImGui::EndTable();
}

} // namespace

void replication_window(bool* open, game::Coop* coop, net::Session* session)
{
	ImGui::SetNextWindowSize(
		ImVec2(ImGui::GetFontSize() * 34.0f, ImGui::GetFontSize() * 40.0f), ImGuiCond_FirstUseEver);
	if (!ImGui::Begin("Replication", open))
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
	if (!view->available)
	{
		ImGui::TextColored(bad_color, "The game layer is off");
		ImGui::End();
		return;
	}
	header(*view);
	ids(*view);
	ownership(*view);
	subsystems(*view);
	streams(*view, session);
	state_links(*view);
	points(*view);
	flags(*view);
	inventory(*view);
	world(*view);
	world_enemies(*view);
	story(*view);
	roster(*view);
	progression(*view);
	ImGui::End();
}

} // namespace e33::ui::windows
