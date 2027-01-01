#pragma once

#include <e33/game/story_view.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace e33::net
{
class Session;
} // namespace e33::net

// The in-game session: a client joins the host's game and leaves it.
namespace e33::game
{

struct ReplicationView;
struct BattleView;

// The theme of a game toast the mod raises for an in-play notice. `news` for a transient event (a join, a rest),
// `warning` for a refused action; the game's own EToastNotificationTheme byte for each is settled in game.
enum class ToastKind : std::uint8_t
{
	news,
	warning,
};

// Another player's dialogue as a game subtitle line shows it: the header above, the body under it, one line each;
// already localized.
struct DialogueSubtitle
{
	std::string header;
	std::string body;
	friend bool operator==(const DialogueSubtitle&, const DialogueSubtitle&) = default;
};

// What the per-domain hashes cover.
enum class Domain : std::uint8_t
{
	party,
	inventory,
	world,
	story,
};
inline constexpr std::size_t domain_count = 4;
using Hashes = std::array<std::uint64_t, domain_count>;

// The host's view of one joining client.
enum class HostState : std::uint8_t
{
	preparing, // the client turns its isolation on
	waiting_safe, // the host waits for a safe moment
	loading, // the client has the snapshot and loads it
	in_game,
	out_of_sync,
	count,
};

// A client in the host's game, its hashes matching or not.
[[nodiscard]] constexpr bool in_host_game(HostState state) noexcept
{
	return state == HostState::in_game || state == HostState::out_of_sync;
}

// What keeps the host from making a snapshot; none at a safe moment.
enum class Busy : std::uint8_t
{
	none,
	no_game, // no game loaded: the title screen or a loading screen
	battle,
	map_change,
	area_change,
	save_or_load,
	game_action,
	dialogue,
	menu,
	not_on_ground,
	count,
};

enum class LoadResult : std::uint8_t
{
	ok,
	bad_header,
	rejected, // the engine did not accept the bytes
	failed,
	content_missing, // the save needs content the client does not have
	timeout,
	count,
};

enum class ClientState : std::uint8_t
{
	idle,
	waiting, // for the host's snapshot
	loading,
	checking, // the hashes went to the host
	in_game,
	leaving, // on the way to the title screen
};

// Why the host dropped a client's map change, by the number its message carries.
enum class TransitionDrop : std::uint8_t
{
	busy = 1, // another transition is pending or under way
	not_in_game, // the requester was not in the host's game
	left, // the host's map is no longer the requester's
	destination, // the host's call took no travel
};

[[nodiscard]] std::string_view to_string(Domain domain) noexcept;
[[nodiscard]] std::string_view to_string(HostState state) noexcept;
[[nodiscard]] std::string_view to_string(Busy busy) noexcept;
[[nodiscard]] std::string_view to_string(LoadResult result) noexcept;
[[nodiscard]] std::string_view to_string(ClientState state) noexcept;
[[nodiscard]] std::string_view to_string(TransitionDrop reason) noexcept;
// "party, world": the domains of a bit mask (bit d is domain d)
[[nodiscard]] std::string describe(std::uint8_t domains);

// A client's map change the host keeps until it is free, for the dev window.
struct TravelPending
{
	std::uint8_t requester = 0;
	std::string level;
	std::string tag;
	std::string call; // the library function it takes
	std::string waits_for; // what kept the host from carrying it out at its last tick
	friend bool operator==(const TravelPending&, const TravelPending&) = default;
};

// The transitions' counts since the mod started.
struct TravelCounts
{
	std::uint64_t requests = 0; // sent by this client, or received by the host
	std::uint64_t carried_out = 0;
	std::array<std::uint64_t, 4> dropped{}; // by TransitionDrop, from busy
	std::uint64_t taken_along = 0; // pending when the host changed map itself
	std::uint64_t sleeps = 0; // other players' sleeps shown here
	std::uint64_t malformed = 0;
	friend bool operator==(const TravelCounts&, const TravelCounts&) = default;
};

// The current level as the game's own data names it: its DT_LevelData row's ELevelType, by the game's values, and its
// display name in the game's language.
enum class LevelType : std::uint8_t
{
	invalid,
	exploration,
	world_map,
	main_menu,
	camp,
};
struct Level
{
	LevelType type = LevelType::invalid;
	std::string name;
	friend bool operator==(const Level&, const Level&) = default;
};

// A client's game-over wait in the language in force: its leave popup's title and buttons.
struct GameOverTexts
{
	std::string question;
	std::string yes;
	std::string no;
	friend bool operator==(const GameOverTexts&, const GameOverTexts&) = default;
};

struct CoopView
{
	enum class Role : std::uint8_t
	{
		none,
		host,
		client,
	};
	struct Player
	{
		std::uint8_t id = 0;
		HostState state = HostState::preparing;
		std::uint8_t differing = 0;
		LoadResult failure = LoadResult::ok;
		friend bool operator==(const Player&, const Player&) = default;
	};

	bool available = false;
	std::string unavailable; // why the game layer is off
	Role role = Role::none;

	// The client
	ClientState state = ClientState::idle;
	HostState host_state = HostState::preparing;
	Busy busy = Busy::none; // what the host waits for; on the host, what it waits for itself
	LoadResult failure = LoadResult::ok;
	std::uint8_t differing = 0;
	bool out_of_sync = false;
	std::uint64_t blocked_load_us = 0; // when the game's menus last tried to load one of this game's saves

	// The host
	std::vector<Player> players;
	std::string error;

	bool paused = false; // the host's pause while players load; a client's while the host holds it

	bool isolated = false;
	std::uint64_t kept_out = 0; // writes and deletes kept off the disk since the mod started
	std::wstring save_folder;
	std::uint32_t snapshot = 0;
	std::size_t snapshot_size = 0;
	Hashes local{};
	Hashes remote{};
	// Who walks as whom, by player
	std::vector<std::pair<std::uint8_t, std::string>> characters;
	std::vector<std::pair<std::uint8_t, std::vector<std::string>>> owned_characters; // each player's party members
	// A player with no character free, to the player whose character it watches
	std::vector<std::pair<std::uint8_t, std::uint8_t>> watching;
	// Friends with a usable position on this map.
	std::vector<std::uint8_t> teleport_targets;
	std::uint64_t teleport_failed_us = 0;
	std::vector<std::string> party_characters; // the host: the party's members, which it gives
	std::uint64_t held_chest_us = 0; // the host: when its press on a chest another player held was last skipped
	// When another player's rest or party heal last ran here, and whose
	std::uint64_t healed_us = 0;
	std::uint8_t healed_by = 0;
	bool healed_rest = false;
	// A map change any player leads
	bool travel_requested = false; // a client: its map change waits for the host
	std::optional<TravelPending> travel_pending; // the host: the map change that waits for it
	std::uint64_t travel_started_us = 0; // when a player last led the party to another area
	std::uint8_t travel_leader = 0;
	std::uint64_t travel_dropped_us = 0; // a client: when the host last dropped its map change
	TransitionDrop travel_dropped = TransitionDrop::busy;
	std::uint64_t refused_new_game_plus_us = 0; // a client: when its New Game Plus was last refused
	// A client: when its team page last tried to take a member out of the party
	std::uint64_t party_removal_refused_us = 0;
	// When a menu last tried to change another player's character, and whether that character had no player (a client's
	// refusal of one outside the party)
	std::uint64_t character_change_refused_us = 0;
	bool character_change_unowned = false;
	// When the pictos panel last tried to take a picto another player's character wears (the same section)
	std::uint64_t picto_take_refused_us = 0;
	TravelCounts travel_counts;
	std::vector<std::uint8_t> travel_sleeping; // the players whose sleep this machine shows now
	bool travel_faded = false; // with its fade held
	// The shared cinematics and the dialogues
	CinematicsView cinematics;
	DialoguesView dialogues;
	std::uint64_t cinematic_refused_us = 0; // when a cutscene last played for its origin alone
	std::uint8_t cinematic_refused_origin = 0;
	std::uint64_t npc_busy_us = 0; // when this machine's press on an NPC another player talks to was last refused
	std::uint8_t npc_busy_talker = 0;
	// A client's game-over screen waits for the host, and its line shows on the wait banner
	bool game_over_waiting = false;
	bool game_over_line = false;
	// This machine's game menus: the game menu, the pause menu, the rest point's menu or photo mode open; the game's UI
	// holding the input (a dialogue, a merchant, a document, the world map's map)
	bool menu_open = false;
	bool ui_input = false;
	Level level; // read at each map's arrival; invalid for a level with no row
	friend bool operator==(const CoopView&, const CoopView&) = default;
};

// The game layer over a net::Session. It works on the game thread, from the next tick on; the methods are
// thread-safe. Lives as long as the process, like the session.
class Coop
{
public:
	[[nodiscard]] static std::unique_ptr<Coop> create(net::Session& session, std::filesystem::path mod_directory);
	~Coop();
	Coop(const Coop&) = delete;
	Coop& operator=(const Coop&) = delete;

	[[nodiscard]] std::shared_ptr<const CoopView> view() const;
	// The host: every client in game gets a fresh snapshot. A client asks the host for one.
	void request_resync();
	// Writes the last snapshot to <mod directory>\debug\ for inspection.
	void save_last_snapshot();

	// Off the game thread, request a refresh and return the latest snapshot.
	[[nodiscard]] std::shared_ptr<const ReplicationView> replication_view() const;
	// The shared battle, for the turn line and the dev Battle window (e33/game/battle_view.hpp).
	[[nodiscard]] std::shared_ptr<const BattleView> battle_view() const;
	// The host gives a player a party member.
	void assign_character(std::uint8_t player, std::string character);
	// Move this player's pawn on the game thread.
	void teleport_to(std::uint8_t player);
	// The dev Battle window on a client: its first alive hero loses 10 HP here only, for the barrier to repair.
	void take_hp_here();
	// A client's game-over wait: Esc opens the leave popup, or cancels the one open; nothing when no wait stands then.
	void toggle_game_over_popup();
	// Where the wait's texts come from, read on the game thread while a wait stands. Set once at start.
	void set_game_over_texts(std::function<GameOverTexts()> texts);
	// Raises a game toast for a transient in-play notice: the already-localized text, shown through the game's own
	// toast widget on the game thread. Safe to call from the overlay thread.
	void show_toast(ToastKind kind, std::string text);
	// Sets the game banner's turn line and waits: the already-localized lines, shown on the game thread until changed;
	// empty takes the banner down. Safe to call from the overlay thread.
	void show_wait_banner(std::string text);
	// Sets the other players' dialogues shown as game subtitle lines at the foot of the screen, top to bottom; empty
	// takes them down. Safe to call from the overlay thread.
	void show_dialogue_subtitles(std::vector<DialogueSubtitle> subtitles);
	// Sets the label of the paused cutscene's skip prompt for a skip vote under way; empty gives the prompt its own
	// label back. Safe to call from the overlay thread.
	void show_skip_votes(std::string text);

private:
	struct Impl;
	explicit Coop(std::unique_ptr<Impl> impl);
	std::unique_ptr<Impl> m_impl;
};

} // namespace e33::game
