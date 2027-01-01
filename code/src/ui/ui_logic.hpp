#pragma once

#include <e33/core/perf.hpp>
#include <e33/game/battle_view.hpp>
#include <e33/game/coop.hpp>
#include <e33/game/replication_view.hpp>
#include <e33/net/session.hpp>
#include <e33/ui/overlay.hpp>

#include <windows.h>

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace e33::ui
{

// Whether our window procedure should swallow this message instead of passing it to the game. ImGui has already
// seen it. While the overlay is shown the game gets no mouse input; the keyboard only when ImGui does not want it
// this frame (want_keyboard). Raw input goes through should_swallow_raw.
[[nodiscard]] bool should_swallow(UINT msg, bool visible, bool want_keyboard) noexcept;

// The same for a WM_INPUT of this raw input type (RIM_TYPEMOUSE, ...): the game's camera reads raw mouse motion.
[[nodiscard]] bool should_swallow_raw(DWORD type, bool visible) noexcept;

// The UI scale: the player's size, a factor of the automatic scale (the window's DPI over 96).
[[nodiscard]] double resolve_scale(double size, UINT dpi) noexcept;

// A key's first press: a WM_KEYDOWN that is not a held key's repeat.
[[nodiscard]] bool key_pressed(UINT msg, LPARAM lparam) noexcept;

// The physical key of a key message (overlay.hpp's form): its lParam's scan code and extended bit; for a press that
// carries no scan code (injected by a program), the one the active layout gives its virtual key and that bit; 0 for
// none.
[[nodiscard]] int physical_key(WPARAM vk, LPARAM lparam) noexcept;

// Whether a press of the menu key toggles the menu: not while a field of the shown menu takes typing (`typing`, ImGui's
// WantTextInput), where the key may type a character ("/" in English, "." on a Russian layout).
[[nodiscard]] bool menu_key_toggles(bool visible, bool typing) noexcept;

// What a key pressed while the menu key or the accept key is being changed does: Escape cancels the change, a key the
// menu can use (`menu_key_allowed`) becomes the key, any other is not taken; the other key (`other`) is not taken and
// does nothing else, the change still waiting.
enum class Captured : std::uint8_t
{
	taken,
	cancel,
	refused,
	other,
};
[[nodiscard]] Captured capture_key(int key, int other) noexcept;

// What an Escape key message does while a client's game-over screen waits for the host (`waiting`, the coop view's
// flag): its first press with the menu closed toggles the leave popup; a repeat, a press with the menu open (ImGui has
// seen it) and its release are kept from the game; anything else passes.
enum class GameOverEscape : std::uint8_t
{
	pass,
	swallow,
	toggle,
};
[[nodiscard]] GameOverEscape game_over_escape(UINT msg, WPARAM vk, LPARAM lparam, bool waiting, bool visible) noexcept;

// Whether a language tag the game gives (IETF: "ru", "ru-RU", "en", "zh-Hans") is Russian.
[[nodiscard]] bool is_russian_tag(std::string_view tag) noexcept;

// Whether the menu speaks Russian: chosen, or automatic with the game in Russian; never with a font that has no
// Cyrillic (the built-in one), whatever the choice.
[[nodiscard]] bool resolve_russian(Language chosen, bool game_russian, bool cyrillic) noexcept;

// The "Settings" header's words for an interface size ("125%") and a language, each language named in itself
// ("Automatic (Русский)" by what automatic resolves to; "Russian" with a font that has no Cyrillic).
[[nodiscard]] std::string size_label(double size);
[[nodiscard]] std::string language_label(Language language, bool game_russian, bool cyrillic);

// Glyph ranges covering Latin (with Latin-1 punctuation) and Cyrillic, in ImGui's form: ascending pairs ended by 0.
[[nodiscard]] std::vector<std::uint16_t> latin_cyrillic_ranges();

// What the session window offers for a session state.
struct SessionControls
{
	bool host_and_join = false; // no session: "Host on Steam", "Host by IP" and "Join by IP"
	bool host_steam = false; // "Host on Steam" can be clicked
	bool cancel = false; // a join in progress
	bool waiting = false; // a join the host has not accepted yet
	bool leave = false; // a client in a session
	bool close = false; // the host of a session
	bool invite = false; // the host on Steam, the lobby ready: "Invite friends"
	bool end_reason = false; // the last session ended for a reason worth telling the player
};
[[nodiscard]] SessionControls session_controls(const net::SessionView& view) noexcept;

// The game's pause menu's entry (overlay.hpp) for a session state.
[[nodiscard]] PauseEntry pause_entry(const net::SessionView& view);

// The end of a session in words for the player; empty for an ordinary leave.
[[nodiscard]] std::string end_reason_text(net::EndReason reason, std::string_view detail);

// Why "Host on Steam" cannot be clicked; empty when it can.
[[nodiscard]] std::string steam_host_hint(const net::SteamState& steam);

// A join request as the host sees it: "Alex · on your friends list", "Alex · 203.0.113.7 · name not verified".
[[nodiscard]] std::string join_request_text(const net::JoinRequestView& request);

// A physical key's name for the player, as a US keyboard labels it whatever the layout, a key with no label named in
// words ("Space"); "key <code>" for a key with no name here; "none" for 0.
[[nodiscard]] std::string key_name(int key);

// A player's name in the session, "player <id>" when it has no row.
[[nodiscard]] std::string player_name(const net::SessionView& view, std::uint8_t player);

[[nodiscard]] bool can_teleport_to(
	const net::SessionView& session, const game::CoopView& coop, const net::PlayerView& player) noexcept;

// A line of the corner notices: its kind sets its place. A join request and a wait show on the game's banner
// (wait_banner_text), a news line as a game toast.
struct CornerNotice
{
	enum class Kind : std::uint8_t
	{
		answer, // a join request on the host
		waiting, // a status that holds while its condition does
		news,
	};
	Kind kind = Kind::news;
	std::string text;
	friend bool operator==(const CornerNotice&, const CornerNotice&) = default;
};

// The notice drawn while the overlay is closed and requests wait; empty when none do. `key` opens the menu; `accept`,
// when not empty, accepts the first request.
[[nodiscard]] std::string join_notice_text(
	const std::vector<net::JoinRequestView>& requests, std::string_view key, std::string_view accept = {});

// The join request a press of the accept key accepts: the host's first, unless the session is full, as the window's
// Accept is greyed then; null for none. Points into `view`.
[[nodiscard]] const net::JoinRequestView* accept_key_request(const net::SessionView& view, int max_players) noexcept;

// What keeps the host from sending its game, in words for the player: "in a battle".
[[nodiscard]] std::string busy_text(game::Busy busy);
[[nodiscard]] std::string load_failure_text(game::LoadResult result);
// The hashes' domains set in a mask (game::Domain's bits), in the language in force: "party, world".
[[nodiscard]] std::string domains_text(std::uint8_t domains);

// The client's game line under the session status; empty when there is nothing to say. `host` is the host's name;
// `received` is how much of the host's game has arrived, 0 to 1, or negative when unknown.
[[nodiscard]] std::string client_game_text(const game::CoopView& view, std::string_view host, double received);

// The host's "Game" column for a joining player.
[[nodiscard]] std::string host_player_game_text(const game::CoopView::Player& player, game::Busy busy);

// The wait while the game is paused for players loading: the host's names the joining players (`names`), a
// client's, held by the host, names nobody; empty otherwise.
[[nodiscard]] std::string paused_notice_text(const game::CoopView& view, const std::vector<std::string>& names);

// How long a notice of something that happened shows.
inline constexpr std::uint64_t travel_notice_us = 5'000'000;
// The corner notices of a transition: the waits, for the host and for a client's pending area change. A map change any
// player led and the refusals (the host dropped it, New Game Plus on a client) are transient events shown as toasts, in
// transient_toasts. `name` gives a player's name.
[[nodiscard]] std::vector<CornerNotice> travel_notices(
	const game::CoopView& view, const std::function<std::string(std::uint8_t)>& name);

// A player with no character free watches another's: its row's "watching <name>", empty when it does not watch.
[[nodiscard]] std::string watching_text(
	const game::CoopView& view, std::uint8_t player, const std::function<std::string(std::uint8_t)>& name);

// The waits of the shared cutscenes: whom a held start waits for, another player's cutscene waiting for this machine to
// be free, and another player's pause while it holds. A cutscene that plays for another player alone, and this
// machine's own start that plays alone (refused), are transient events shown as toasts, in transient_toasts; the skip's
// votes show on the game's skip prompt (skip_vote_text). `local` is this machine's player.
[[nodiscard]] std::vector<CornerNotice> cinematic_notices(
	const game::CoopView& view, std::uint8_t local, const std::function<std::string(std::uint8_t)>& name);
// The label of the paused cutscene's skip prompt while a skip vote stands: "Skip: 1 of 2"; empty when none does, for
// the prompt's own label.
[[nodiscard]] std::string skip_vote_text(const game::CoopView& view);
// The dialogues' corner notices: a client's story battle waiting for the host's start, and on the host each one that
// waits for its game, plus the watch's way out while this machine's watch holds the view, all on the game's banner.
// This machine's press on an NPC another player talks to, refused, and who watches this machine's dialogue are
// transient events shown as toasts, in transient_toasts.
[[nodiscard]] std::vector<CornerNotice> dialogue_notices(
	const game::CoopView& view, const game::BattleView* battle, const std::function<std::string(std::uint8_t)>& name);

// Another player's dialogue as its panel shows it.
struct DialoguePanel
{
	std::string title; // "Ayo is talking", "Ayo is asked"
	std::string speaker;
	std::string line;
	std::vector<std::string> choices;
	std::int32_t picked = -1;
	std::string step; // "choosing characters", "trading", "in a battle"; empty for a line or a choice
	bool collapsed = false; // the title alone
	friend bool operator==(const DialoguePanel&, const DialoguePanel&) = default;
};
// One panel per other player's dialogue under way, none while this machine is in a battle or has a menu of the game
// open (the view's menu_open, ui_input outside its own dialogue, its own dialogue's merchant or character selector);
// collapsed to the title while this machine shows a dialogue of its own or plays a cutscene, but for the dialogue it
// watches while the watch holds the view, whole.
[[nodiscard]] std::vector<DialoguePanel> dialogue_panels(const game::CoopView& view, bool in_battle, std::uint8_t local,
	const std::function<std::string(std::uint8_t)>& name);

// Where the panels show: a collapsed one's title among the banner's waits, while the foot of the screen is this
// machine's own dialogue's or cutscene's; a whole one as a game subtitle line, its title above, then the speaker's
// line, the choices (the pick marked) and the step one a line.
struct DialogueDisplay
{
	std::vector<std::string> banner;
	std::vector<game::DialogueSubtitle> subtitles;
	friend bool operator==(const DialogueDisplay&, const DialogueDisplay&) = default;
};
[[nodiscard]] DialogueDisplay dialogue_display(std::span<const DialoguePanel> panels);

// The turn line on the game's banner in a shared battle: whose turn it is when another player's hero acts, and whom the
// battle waits for; empty when neither, or with no battle.
[[nodiscard]] std::string turn_line_text(
	const game::BattleView& battle, const std::function<std::string(std::uint8_t)>& name);

// A player's character in the dev "Avatars" window: "Lune", "Lune, standing in as Verso" while a scene's stand-in
// holds, "-" for none.
[[nodiscard]] std::string walker_text(std::string_view character, std::string_view stand_in);

// A client reconnecting: "Connection to <host> lost. Reconnecting... 95 s left".
[[nodiscard]] std::string reconnecting_text(std::string_view host, std::uint64_t until_us, std::uint64_t now_us);
// A kept place's row: "reconnecting · 95 s left" on the host, which knows until when; "reconnecting" elsewhere.
[[nodiscard]] std::string away_text(std::uint64_t until_us, std::uint64_t now_us);

// The players coming and going, from the session views seen frame after frame: a client's "Connection to <host> lost ·
// reconnecting" while it lasts (a wait) and "Reconnected" after; "<name> lost the connection · their place is kept for
// 2 minutes" and "<name> is back" for any other player; "<name> joined" and "<name> left" as the roster changes after
// the session's first view of it, a kept place's drop and return staying the two before. All but the reconnecting line
// are news: the caller shows those as toasts (transient_toasts), the reconnecting line on the wait banner.
class ConnectionNotices
{
public:
	[[nodiscard]] std::vector<CornerNotice> update(
		const net::SessionView& view, std::string_view host, std::uint64_t now_us);

private:
	struct Shown
	{
		std::string text;
		std::uint64_t until_us = 0;
	};
	struct Known
	{
		net::PlayerId id = 0;
		std::string name;
	};
	bool m_reconnecting = false;
	std::vector<net::PlayerId> m_away;
	// The roster as last seen while current; none before the session's first view of it
	std::optional<std::vector<Known>> m_roster;
	std::vector<Shown> m_shown;
};

// Every corner notice and wait, by kind (to answer, waiting, news), each kind's lines in their sources' order: the join
// requests, the connection's lines (`connection`, from ConnectionNotices, the reconnecting line alone once its news is
// routed to toasts), the host's pause, travels, cutscenes, dialogues, a game-over screen waiting for the host
// with no leave popup. The transient events, news and refusals alike, are shown as toasts instead (transient_toasts);
// `coop` and `battle` may be null. `accept` as join_notice_text's.
[[nodiscard]] std::vector<CornerNotice> corner_notices(const net::SessionView& session, const game::CoopView* coop,
	const game::BattleView* battle, std::string_view key, std::vector<CornerNotice> connection,
	std::string_view accept = {});

// The game's wait banner: the join requests to answer among `lines` first, then a shared battle's turn line
// (turn_line_text), then the waits among `lines`, one a line in their order; empty when none stands.
[[nodiscard]] std::string wait_banner_text(std::string_view turn_line, std::span<const CornerNotice> lines);

// What this player's rich presence is built from: the views, the player's choice and when this machine's session began.
struct PresenceInput
{
	const net::SessionView* session = nullptr;
	const game::CoopView* coop = nullptr;
	const game::BattleView* battle = nullptr;
	bool enabled = true;
	std::int64_t start = 0;
};
// The presence in the language in force: the first state that holds of a battle, a cutscene, a dialogue (this player's
// own under way, or its watch of another's not suspended), the camp, the world map, an area with a name, else the
// default line; the party's line under it. None outside a session (hosting, connected or reconnecting) or with the
// choice off.
[[nodiscard]] std::optional<Presence> presence(const PresenceInput& input);

// A game toast raised for a transient in-play notice: its kind sets the game's toast theme, its text is already in the
// language in force.
struct ToastNotice
{
	game::ToastKind kind = game::ToastKind::news;
	std::string text;
	friend bool operator==(const ToastNotice&, const ToastNotice&) = default;
};

// The transient events shown as toasts rather than corner notices. The news: a map change any player led, a shared rest
// or heal, who watches this machine's conversation, another player's cutscene that plays for them alone, and the
// players' comings and goings (`connection_news`, the news lines ConnectionNotices gave this frame). The refusals
// (warning), an action of this player's that did not happen: a dropped transition, New Game Plus on a client, a lone
// cutscene's own start, a busy NPC, a held chest, a party removal, a character change, a worn picto, an abandon or a
// failed teleport. Each stands while recent, so the diff below fires it once. `coop` and `battle` may be null (with
// no coop, only the connection news stand).
[[nodiscard]] std::vector<ToastNotice> transient_toasts(const net::SessionView& session, const game::CoopView* coop,
	const game::BattleView* battle, std::span<const std::string> connection_news, std::uint64_t now_us);

// Fires each toast once: given the transient toasts standing this frame, it returns those not standing the frame
// before.
class ToastEdges
{
public:
	[[nodiscard]] std::vector<ToastNotice> appeared(std::vector<ToastNotice> current);

private:
	std::vector<ToastNotice> m_last;
};

// A row of the dev "Performance" window's time per frame
struct PerfRow
{
	std::string name;
	core::perf::Figures figures;
	bool part = false; // a breakdown of its thread's totals, never added to them
	bool over = false; // a thread's total over its budget
	friend bool operator==(const PerfRow&, const PerfRow&) = default;
};
// The game thread's, then the render thread's: its total judged against its budget (the render thread's against the
// overlay's, the menu open or closed), then its totals, then its parts, each in the order they were made.
[[nodiscard]] std::vector<PerfRow> perf_rows(std::span<const core::perf::Listed> sections,
	const core::perf::Figures& game, const core::perf::Figures& render, bool menu_open);

// A row of the dev "Performance" window's replication table: a subsystem's events and requests, or a stream's entries
struct TrafficLine
{
	std::string name; // "battle", "stream 3 (avatars)"
	std::uint64_t out = 0; // bytes a second over the last whole second
	std::uint64_t in = 0;
	friend bool operator==(const TrafficLine&, const TrafficLine&) = default;
};
// The replicator's rates, the largest (out and in together) first, equal ones in the view's order.
[[nodiscard]] std::vector<TrafficLine> traffic_lines(std::span<const game::ReplicationView::TrafficRow> rows);

// The dev "Hooks" window's callback time per second of each row, rolled at each frame it shows. By the hook's id, not
// its path: two subsystems hook one function (the full heal); a hook no longer listed is forgotten.
class HookTimes
{
public:
	// Nanoseconds a second, one per row
	[[nodiscard]] std::vector<std::uint64_t> roll(
		std::span<const HookStatsRow> rows, core::perf::Clock::time_point now);

private:
	struct Kept
	{
		core::perf::Rate rate;
		bool seen = false;
	};
	std::map<std::uint64_t, Kept> m_rates;
};

// Whether a swapchain's Present or Present1 failed: any failure but DXGI_ERROR_WAS_STILL_DRAWING, the answer to
// DXGI_PRESENT_DO_NOT_WAIT.
[[nodiscard]] bool present_failed(HRESULT result, UINT flags) noexcept;

// What the log says of a failed Present, read at once on the presenting thread.
struct PresentFailure
{
	bool present1 = false;
	HRESULT result = S_OK;
	UINT sync_interval = 0;
	UINT flags = 0; // DXGI_PRESENT_*
	DWORD thread = 0;
	std::string thread_name; // its description, empty when it has none
	std::optional<bool> fullscreen; // GetFullscreenState's, none when that call failed
	std::optional<UINT> swapchain_flags; // GetDesc().Flags, DXGI_SWAP_CHAIN_FLAG_*
	std::optional<HRESULT> removed_reason; // the device's, read for a removed or reset device only
};
[[nodiscard]] std::string present_failure_text(const PresentFailure& failure);

} // namespace e33::ui
