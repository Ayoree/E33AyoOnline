#pragma once

#include <e33/ui/overlay.hpp>

namespace e33::game
{
struct ReplicationView;
} // namespace e33::game

namespace e33::ui::windows
{

void hook_stats_window(bool* open, HookStatsProvider* provider);
void network_window(bool* open, net::Session* session);
void game_window(bool* open, game::Coop* coop);
void replication_window(bool* open, game::Coop* coop, net::Session* session);
void avatars_window(bool* open, game::Coop* coop);
void battle_window(bool* open, game::Coop* coop, net::Session* session);
void performance_window(bool* open, net::Session* session, game::Coop* coop);
// The state links' acknowledgements, as both the Replication and the Avatars windows show them.
void state_links(const game::ReplicationView& view);

// The player window: hosting and joining a co-op session, and the bug report at its foot.
void session_window(net::Session* session, game::Coop* coop, BugReportProvider* report);

// The in-play notices handed to the game's widgets: the toasts, the banner's join requests (while the overlay is
// closed, `shown`), turn line and waits, the other players' dialogues as game subtitle lines and a skip vote. Called
// every frame: the players' comings and goings are followed with the overlay open too, so a session left and another
// joined meanwhile reads as a new session.
void join_notice(net::Session* session, game::Coop* coop, const Choices& choices, bool shown);

} // namespace e33::ui::windows
