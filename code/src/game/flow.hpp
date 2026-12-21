#pragma once

#include "domains.hpp"
#include "gvas.hpp"
#include "messages.hpp"

#include <e33/net/session.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

// Joining the host's game and leaving it, as state machines over the game and the session. They know neither UE nor the
// network thread: Coop feeds them on the game thread, tests with fakes.
namespace e33::game
{

// Where a character stands: its actor transform, as the game's save keeps it (LastTransform).
struct Place
{
	std::array<double, 4> rotation{ 0, 0, 0, 1 }; // a quaternion
	std::array<double, 3> location{};
	std::array<double, 3> scale{ 1, 1, 1 };
	friend bool operator==(const Place&, const Place&) = default;
};

// What a client keeps of its own over a load of the host's game.
struct Kept
{
	std::optional<Place> place;
	std::optional<bool> riding; // Esquie
	friend bool operator==(const Kept&, const Kept&) = default;
};

// What the flows need from the game.
class Game
{
public:
	Game() = default;
	Game(const Game&) = delete;
	Game& operator=(const Game&) = delete;
	virtual ~Game() = default;

	// The host: what keeps it from a snapshot now.
	[[nodiscard]] virtual Busy busy() = 0;
	// The engine's pause: the host's while players load, a client's while the host holds it.
	virtual void set_paused(bool paused) = 0;
	// The GVAS of the live state.
	[[nodiscard]] virtual std::expected<std::vector<std::byte>, std::string> snapshot() = 0;

	// The client: the header a GVAS of this game has, to compare the host's with.
	[[nodiscard]] virtual std::optional<gvas::Header> own_header() = 0;
	// The client: keeps every game-save write and delete off the disk while on.
	virtual void set_isolation(bool on) = 0;
	// The client: starts loading; ok means map_ready() or load_failed() follows. A travel load goes to the
	// destination, as a map change of the game's own would; what is kept goes over the save's own: a place puts the
	// character there, not where the save has it, a riding mounts it or not.
	[[nodiscard]] virtual LoadResult load(
		std::span<const std::byte> gvas, const std::optional<Destination>& travel, const Kept& kept) = 0;
	// The client: where its character stands; nullopt with none.
	[[nodiscard]] virtual std::optional<Place> place() = 0;
	// The client: whether it rides Esquie; nullopt when that cannot be read.
	[[nodiscard]] virtual std::optional<bool> riding() = 0;
	virtual void go_to_title() = 0;
	// At the title screen with no save being written.
	[[nodiscard]] virtual bool settled_at_title() = 0;
	// Reads the slot list from disk again: kept-out saves changed the one in memory.
	virtual void reload_slot_list() = 0;
};

// What the flows send. The game layer's messages go on the reliable channel.
class Link
{
public:
	Link() = default;
	Link(const Link&) = delete;
	Link& operator=(const Link&) = delete;
	virtual ~Link() = default;

	virtual void send(net::PlayerId to, const Message& message) = 0;
	virtual void send_snapshot(net::PlayerId to, std::span<const std::byte> blob) = 0;
	// The client: ends the network session.
	virtual void leave() = 0;
};

// What the flows tell the replication, at the moments only they know.
class Replication
{
public:
	Replication() = default;
	Replication(const Replication&) = delete;
	Replication& operator=(const Replication&) = delete;
	virtual ~Replication() = default;

	// The host: what goes with a snapshot made now.
	[[nodiscard]] virtual SnapshotCut cut() = 0;
	// The host: its last event; a client: the last of the host's events it applied.
	[[nodiscard]] virtual std::uint32_t events_through() const = 0;
	// The client: from preparing until it is in the host's game, the host's events wait.
	virtual void hold() = 0;
	// The client: a snapshot arrived; the waiting events it already holds are dropped.
	virtual void cut_received(const SnapshotCut& cut) = 0;
	// The client: in the host's game; the events that waited are applied.
	virtual void in_game() = 0;
	// The client: out of the host's game.
	virtual void out_of_game() = 0;
};

inline constexpr std::uint64_t client_load_timeout_us = 120'000'000;
inline constexpr std::uint64_t host_wait_timeout_us = 180'000'000;
inline constexpr std::uint64_t snapshot_retry_us = 1'000'000; // after a snapshot failed

class HostFlow
{
public:
	struct Player
	{
		net::PlayerId id = 0;
		HostState state = HostState::preparing;
		std::uint8_t differing = 0;
		LoadResult failure = LoadResult::ok;
		friend bool operator==(const Player&, const Player&) = default;
	};
	struct View
	{
		std::vector<Player> players;
		bool paused = false;
		Busy busy = Busy::none;
		std::uint32_t snapshot = 0;
		std::size_t snapshot_size = 0;
		Hashes hashes{};
		std::string error;
		friend bool operator==(const View&, const View&) = default;
	};

	// `watches`: whether a player has no character to walk as; the host's game waits for no such player's load.
	HostFlow(Game& game, Link& link, Replication& replication, std::function<bool(net::PlayerId)> watches = {});
	~HostFlow();
	HostFlow(const HostFlow&) = delete;
	HostFlow& operator=(const HostFlow&) = delete;

	void player_joined(net::PlayerId id);
	void player_left(net::PlayerId id);
	void message(net::PlayerId from, const Message& message);
	// Every client in game gets a fresh snapshot: the host loaded another save, or the dev window asked.
	void resync_all();
	// One client in game gets a fresh snapshot, as when it asks; false when it is not in game.
	bool resync(net::PlayerId id);
	// Whether a client in the host's game would follow a map change.
	[[nodiscard]] bool has_travellers() const;
	// The host's map change starts, followed or not, and its battle starts: a snapshot kept only for watchers' loads
	// goes, its watchers getting the host's game again after.
	void map_changing();
	void battle_starting();
	// The host's map change is about to start: every client in game gets the snapshot of now with the destination
	// and loads it at once, while the host loads.
	void travel(const Destination& to, std::uint64_t now_us);
	// The host's own map change finished; the clients that travelled are checked against its game once it is at a
	// safe moment.
	void arrived();
	[[nodiscard]] bool traveling() const noexcept
	{
		return m_traveling;
	}
	// No snapshot held, no check after a battle due or under way, no client waiting for a snapshot or loading one: a
	// client's map change may be carried out.
	[[nodiscard]] bool settled() const;
	// After a battle: every client in game is checked against the host's game, each at its next safe moment.
	// `held_for`: the client whose story event asked for the battle and goes on after it; the check waits for its
	// release_check(), or for that client to be out of the host's game. A check holds for every such client of the
	// battles before it too.
	void check(std::optional<net::PlayerId> held_for = std::nullopt);
	// The clients the check after a battle waits for, while it does.
	[[nodiscard]] const std::set<net::PlayerId>& check_held_for() const noexcept
	{
		return m_check_held_for;
	}
	// That client's story event ended (its story_over).
	void release_check(net::PlayerId id);
	void tick(std::uint64_t now_us);
	// The session ended: the pause goes, the players go.
	void stop();

	[[nodiscard]] View view() const;
	// The last snapshot's GVAS, for the dev window.
	[[nodiscard]] const std::vector<std::byte>& last_gvas() const noexcept
	{
		return m_last_gvas;
	}

private:
	struct Client
	{
		HostState state = HostState::preparing;
		std::uint8_t resyncs = 0;
		std::uint64_t deadline_us = 0;
		std::uint8_t differing = 0;
		LoadResult failure = LoadResult::ok;
		std::optional<Status> sent;
		std::uint32_t snapshot = 0; // the one it was sent last
		bool travel = false; // loading the travel snapshot
		std::optional<Hashes> loaded; // a travelling client's, until the host has arrived
		std::uint32_t checking = 0; // the check it was asked for
		Hashes check_hashes{}; // the host's game at that check
		std::uint32_t check_through = 0;
		bool check_again = false; // asked again, or after a travel, at the next safe moment
		bool check_whole = false; // a travel's check: the whole game hashed, nothing a battle's check leaves out
	};
	struct Snapshot
	{
		std::uint32_t id = 0;
		std::vector<std::byte> blob;
		Hashes hashes{};
		std::size_t gvas_size = 0;
		bool travel = false;
		std::uint32_t events_through = 0; // the host's last event in it
	};

	// The live state as a snapshot; nullopt, with the error kept, if it cannot be made.
	[[nodiscard]] std::optional<Snapshot> make_snapshot(const std::optional<Destination>& travel);
	void take_snapshot(std::uint64_t now_us);
	[[nodiscard]] bool watches(net::PlayerId id) const;
	// A client that is not a watcher is in that state.
	[[nodiscard]] bool any_player(HostState state) const;
	// A client that is not a watcher loads the kept snapshot.
	[[nodiscard]] bool player_loads() const;
	// The kept snapshot holds the host: its own map change, or a player loading it.
	[[nodiscard]] bool snapshot_holds() const;
	// The kept snapshot goes before its watchers' loads end; each gets a fresh one once its answer comes or, when it
	// came already, at once.
	void drop_snapshot(std::string_view why);
	void judge(net::PlayerId id, Client& client, const Hashes& theirs, const Hashes& reference);
	// A travelling client against the host's arrival, or let in and checked later when the host's events passed its
	// travel snapshot before the arrival.
	void judge_arrival(net::PlayerId id, Client& client, const Hashes& theirs);
	void set_paused(bool paused);
	void send_status(net::PlayerId id, Client& client);
	void loaded(net::PlayerId id, Client& client, const Loaded& message);
	void checked(net::PlayerId id, Client& client, const Checked& message);
	void start_check();

	Game& m_game;
	Link& m_link;
	Replication& m_replication;
	std::function<bool(net::PlayerId)> m_watches;
	std::map<net::PlayerId, Client> m_clients;
	std::optional<Snapshot> m_snapshot; // held while its loads go on, or until the travelling clients are checked
	bool m_paused = false;
	bool m_traveling = false; // the host's own map change, after a travel snapshot
	bool m_arrived = false;
	std::optional<Hashes> m_arrival; // the host's game once it arrived, which the travelling clients must match
	std::uint32_t m_arrival_through = 0; // the host's last event in m_arrival
	bool m_check_due = false;
	bool m_check_all = false; // a battle's check, not only the clients asked again
	std::set<net::PlayerId> m_check_held_for;
	Busy m_busy = Busy::none;
	std::uint32_t m_next_id = 1;
	std::uint64_t m_retry_at_us = 0;
	std::uint32_t m_last_id = 0;
	std::size_t m_last_size = 0;
	Hashes m_last_hashes{};
	std::vector<std::byte> m_last_gvas;
	std::string m_error;
};

class ClientFlow
{
public:
	using State = ClientState;
	struct View
	{
		State state = State::idle;
		HostState host_state = HostState::preparing;
		Busy busy = Busy::none;
		LoadResult failure = LoadResult::ok;
		std::uint8_t differing = 0;
		bool out_of_sync = false;
		bool isolated = false;
		bool paused = false; // held by the host while players load
		std::uint32_t snapshot = 0;
		std::size_t snapshot_size = 0;
		Hashes local{};
		Hashes remote{};
		std::uint32_t mismatches = 0; // verdicts that found a difference
		std::uint32_t desyncs = 0; // differences whose two games are kept for the debug folder
		friend bool operator==(const View&, const View&) = default;
	};

	ClientFlow(Game& game, Link& link, Replication& replication);
	ClientFlow(const ClientFlow&) = delete;
	ClientFlow& operator=(const ClientFlow&) = delete;

	// The network session connected.
	void start();
	// The link to the host timed out and the session reconnects: the game stays in the host's world, isolated, on its
	// map.
	void link_lost();
	// The session is back: the host's game comes again, loaded where this player stands on its map.
	void link_back();
	void message(const Message& message);
	void snapshot(std::span<const std::byte> blob, std::uint64_t now_us);
	// A map change finished.
	void map_ready();
	// The save manager reported a failed load.
	void load_failed(LoadResult result);
	// The game reached the title screen on its own (its menus): the player left the host's game.
	void quit_to_title();
	// Any end of the network session.
	void session_ended();
	void request_resync();
	// The host sends its game unasked (a retry this game cannot follow): it waits for it as for a resync.
	void await_game();
	void tick(std::uint64_t now_us);

	// From the moment it prepares until it is back at the title screen.
	[[nodiscard]] bool isolated() const noexcept
	{
		return m_isolated;
	}
	[[nodiscard]] bool in_host_game() const noexcept
	{
		return m_state != State::idle && m_state != State::leaving;
	}
	// In the host's game but for the load of a snapshot, whose own map change it is: the game changes no map of its
	// own.
	[[nodiscard]] bool follows_host() const noexcept
	{
		return in_host_game() && m_state != State::loading;
	}
	[[nodiscard]] View view() const;
	[[nodiscard]] const std::vector<std::byte>& last_gvas() const noexcept
	{
		return m_last_gvas;
	}
	// The last difference found: the host's game and this one as they were compared.
	[[nodiscard]] const std::vector<std::byte>& desync_host() const noexcept
	{
		return m_desync_host;
	}
	[[nodiscard]] const std::vector<std::byte>& desync_here() const noexcept
	{
		return m_desync_here;
	}

private:
	void report(LoadResult result);
	// The properties of the host's game that differ from this game's, for the log.
	static void log_differences(std::span<const std::byte> host, std::span<const std::byte> here, std::string_view when,
		std::span<const std::string_view> left_out = {});
	// The two games of a difference, for the debug folder.
	void keep_desync(std::span<const std::byte> host, std::vector<std::byte> here);
	void fail(LoadResult result);
	void begin_leaving(bool title_requested);
	void set_isolation(bool on);
	// The game pauses while the host holds it and this game is loaded in the host's; called at every change of either,
	// before any load
	void update_hold();

	Game& m_game;
	Link& m_link;
	Replication& m_replication;
	State m_state = State::idle;
	bool m_isolated = false;
	bool m_held = false;
	bool m_start_pending = false;
	bool m_load_in_progress = false;
	bool m_prepare_after_load = false; // back from a drop while loading: ask for the host's game at the load's end
	bool m_title_requested = false;
	std::uint64_t m_deadline_us = 0;
	Status m_status;
	LoadResult m_failure = LoadResult::ok;
	std::uint8_t m_differing = 0;
	bool m_out_of_sync = false;
	std::uint32_t m_snapshot = 0;
	Hashes m_local{};
	Hashes m_remote{};
	std::uint32_t m_mismatches = 0;
	std::vector<std::byte> m_last_gvas;
	std::vector<std::byte> m_loaded_gvas; // this game right after loading the host's, the one its hashes came from
	bool m_travel_loaded = false; // the snapshot loaded last was a travel's
	std::optional<Check> m_check; // the host's check after a battle, answered at a safe moment
	// This game as a check hashed it, compared with the host's game when that comes again: after a battle, or after a
	// travel, whose snapshot was the host's before its map change
	std::vector<std::byte> m_checked_gvas;
	bool m_checked_travel = false;
	std::uint32_t m_desyncs = 0;
	std::vector<std::byte> m_desync_host;
	std::vector<std::byte> m_desync_here;
	std::string m_map; // of the host's game loaded last
};

} // namespace e33::game
