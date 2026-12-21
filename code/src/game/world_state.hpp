#pragma once

#include "replicator.hpp"
#include "subsystem.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

// The world's saved state, changed by every player: each entry a writer changes in the GameInstance's four keyed
// containers, the unlocked rest points and the revealed map, rests and party heals, and a chest opened once for the
// party. No UE: the game side is a WorldGame.
namespace e33::game
{

// BP_jRPG_GI_Custom_C's keyed containers, by the number the messages carry.
enum class Container : std::uint8_t
{
	interacted, // InteractedObjects
	transient_interacted, // TransientInteractedObjects
	gpe_states, // GPE_States
	moving_platforms, // MovingPlatformsStates: an E_GPE_MovingAlongSplineDestination
};

enum class HealKind : std::uint8_t
{
	full = 1, // AC_jRPG_CharactersManager_C.FullHealAllCharacters
	party, // BP_jRPG_Controller_World_C.HealParty
};

// What a rest or a party heal plays on every machine besides the heal: the game's heal effects at
// each player's character shown there, and a sound.
enum class HealShow : std::uint8_t
{
	none, // a full heal that ends no rest: a game action's, a dialogue's
	heal, // a party heal, the elixir's
	rest, // the full heal that ends a rest
};

// The changes another machine applies.
struct EntryWrite
{
	Container container = Container::interacted;
	std::string key; // the object's own ID: a GlobalObjectID, or the old base's ObjectGlobalID
	std::uint8_t value = 0; // a bool, or a platform's destination
	friend bool operator==(const EntryWrite&, const EntryWrite&) = default;
};
struct SpawnPointAdd
{
	std::string level; // the level's asset name in UnlockedSpawnPoints
	std::string tag; // the rest point's gameplay tag
	friend bool operator==(const SpawnPointAdd&, const SpawnPointAdd&) = default;
};
struct MapSectionAdd
{
	std::uint8_t section = 0;
	friend bool operator==(const MapSectionAdd&, const MapSectionAdd&) = default;
};
struct RestCall
{
	friend bool operator==(const RestCall&, const RestCall&) = default;
};
struct HealCall
{
	HealKind kind = HealKind::full;
	friend bool operator==(const HealCall&, const HealCall&) = default;
};
using WorldChange = std::variant<EntryWrite, SpawnPointAdd, MapSectionAdd, RestCall, HealCall>;

// The calls shared whole.
enum class WorldCall : std::uint8_t
{
	rest, // BP_jRPG_GI_Custom_C.ResetStateByRestPointUsed
	heal_full,
	heal_party,
};

// What the world needs from the game. Game thread.
class WorldGame
{
public:
	enum class Written : std::uint8_t
	{
		failed,
		stored, // in the container; no object with the key is loaded here
		shown, // and shown on the loaded object through its load step
	};
	enum class Added : std::uint8_t
	{
		failed,
		present, // the game had it
		added,
	};

	WorldGame() = default;
	WorldGame(const WorldGame&) = delete;
	WorldGame& operator=(const WorldGame&) = delete;
	virtual ~WorldGame() = default;

	// The entry; nullopt when the container has none. A read of memory only.
	[[nodiscard]] virtual std::optional<std::uint8_t> entry(Container container, std::string_view key) = 0;
	// Writes the entry, then, when `on_object`, shows it on the object loaded with that key through its kind's load
	// step; a chest opened plays its own opening instead, which writes it.
	virtual Written write(Container container, std::string_view key, std::uint8_t value, bool on_object) = 0;
	// Adds the tag to the level's unlocked rest points.
	virtual Added add_spawn_point(std::string_view level, std::string_view tag) = 0;
	// AddToUnlockedMapSections.
	virtual Added add_map_section(std::uint8_t section) = 0;
	// ResetStateByRestPointUsed on the GameInstance.
	virtual bool rest() = 0;
	// A world controller exists: a heal can be applied now.
	[[nodiscard]] virtual bool controller() = 0;
	// Another machine's heal, playing `show` here.
	virtual bool heal(HealKind kind, HealShow show) = 0;
	// This machine's own rest or party heal ended and was sent: the game played its effects at this machine's player
	// and its sound; the other players' characters shown here play the effects too.
	virtual void healed_here(HealShow show) = 0;
	// The player's press on the chest (OnInteract) when it is still the interaction system's active one; false when it
	// is not.
	virtual bool open(std::string_view chest) = 0;
};

inline constexpr std::size_t world_changes_kept = 32;
inline constexpr std::size_t max_world_name = 1024; // the bytes of a key, a level's name or a tag

class WorldState final : public Subsystem
{
public:
	static constexpr std::uint8_t subsystem_id = 6;

	enum class State : std::uint8_t
	{
		sent, // made here
		applied, // shown on its loaded object, added, or called
		stored, // an entry with no object loaded here: in the container only
		equal, // this machine had it
		failed,
		waiting, // a heal, for a world controller
		dropped, // a heal waiting when this machine started over from a snapshot
		echo, // a rest or a heal made here, come back from the host and skipped
	};
	struct Record
	{
		net::PlayerId origin = net::host_player;
		WorldChange change;
		State state = State::sent;
		friend bool operator==(const Record&, const Record&) = default;
	};
	struct Claim
	{
		std::string chest;
		net::PlayerId player = 0;
		friend bool operator==(const Claim&, const Claim&) = default;
	};
	struct Zone
	{
		std::string zone;
		net::PlayerId player = 0; // whose run plays
		friend bool operator==(const Zone&, const Zone&) = default;
	};
	struct View
	{
		std::vector<Record> changes; // the newest first
		std::vector<Claim> claims; // the host's
		std::vector<Zone> zones; // in play on other machines
		std::uint64_t zones_held = 0; // this machine's runs refused
		std::uint64_t sent = 0; // this machine's own: events from the host, requests from a client
		std::uint64_t applied = 0;
		std::uint64_t stored = 0;
		std::uint64_t equal = 0;
		std::uint64_t failed = 0;
		std::uint64_t echoes = 0;
		std::uint64_t unloads = 0; // writers inside this machine's unload, skipped
		std::size_t waiting = 0;
		std::uint64_t granted = 0; // the host's claims
		std::uint64_t refused = 0;
		std::uint64_t malformed = 0;
		friend bool operator==(const View&, const View&) = default;
	};
	// What the corner notices say once.
	struct Notice
	{
		enum class Kind : std::uint8_t
		{
			rest, // `player` rested at a rest point: its rest applied here
			heal, // `player` healed the party (HealParty): its heal applied here
		};
		Kind kind = Kind::rest;
		net::PlayerId player = 0;
		friend bool operator==(const Notice&, const Notice&) = default;
	};
	// What becomes of a press on a chest.
	enum class Press : std::uint8_t
	{
		go, // it runs
		claimed, // a client in the host's game: skipped, the chest claimed from the host
		held, // the host: skipped, another player holds the chest
	};

	// `in_copy`: this machine plays another machine's cinematic, whose origin sends what it writes.
	WorldState(Replicator& replicator, WorldGame& game, std::function<bool()> in_copy);

	[[nodiscard]] std::uint8_t id() const noexcept override
	{
		return subsystem_id;
	}
	[[nodiscard]] std::string_view name() const noexcept override
	{
		return "world";
	}

	// The hooks. They read entries through WorldGame and call nothing else in the game.
	// A writer's call starts, with the entry it writes (nullopt: its key could not be read). The entry is read now and
	// when the call ends; a change is sent, unless this subsystem's own apply of an entry or a set made it or a
	// cinematic's copy plays here (as for every hook below). False: the call is skipped, being this machine's unload in
	// a session (unload_started); writer_ended still follows.
	[[nodiscard]] bool writer_started(std::optional<std::pair<Container, std::string>> entry);
	void writer_ended();
	// An object's own end play that saves its state starts or ends: a rope's removes its default
	// activation, which the next load gives again. In a session its write would part this machine's entry from the
	// others', where the object stays loaded, and sent it would switch their loaded object off.
	void unload_started();
	void unload_ended();
	// A platform's MoveToDestination starts. A move that is not instant sends its destination at the next tick, after
	// the changes caught before it, when it differs from the entry then.
	void move_started(std::string key, std::uint8_t destination, bool instant);
	// UnlockSpawnPointForCurrentLevel added a tag to a level; AddToUnlockedMapSections added a section.
	void spawn_point_added(std::string level, std::string tag);
	void map_section_added(std::uint8_t section);
	// A shared call starts or ends: only an outermost one is sent, unless an apply of this subsystem made it.
	void call_started(WorldCall call);
	void call_ended();
	// The player pressed on a chest (OnInteract's pre hook): whether the press runs.
	[[nodiscard]] Press pressed(const std::string& chest);
	// A trigger zone's game action still plays after the call that started it.
	void zone_started(const std::string& zone);
	// That game action ended, or the zone ended its play.
	void zone_ended(const std::string& zone);
	// Another player's run of the zone plays, or this machine is a client loading the host's game: this machine's run
	// is refused (counted).
	[[nodiscard]] bool zone_held(const std::string& zone);
	// This machine's player starts reading a document (its InteractedObjects key), until its outermost put away ends:
	// meanwhile another player's entry for it is written but not shown, as its load step would take the document from
	// under the open reading.
	void reading_started(std::string key);
	// Another player's true entry for the document came during the reading: its reader's put away gave the journal item
	// and ran the game action after reading already, on every machine.
	[[nodiscard]] bool read_elsewhere() const noexcept;
	void reading_ended();

	// Every tick: the moves started since the last one, then the heals waiting for a world controller.
	void tick();
	// The notices since the last call.
	[[nodiscard]] std::vector<Notice> take_notices();

	void on_event(const wire::Event& event) override;
	void on_request(net::PlayerId from, const wire::Request& request) override;
	void reset() override;
	void player_left(net::PlayerId player) override;
	// The claims held, so that a client whose grant the snapshot overtook releases its own, and the zones in play.
	void write_cut(std::vector<std::byte>& out) const override;
	void read_cut(std::span<const std::byte> bytes) override;

	[[nodiscard]] View view() const;

private:
	struct Writer
	{
		std::optional<std::pair<Container, std::string>> entry;
		std::optional<std::uint8_t> before;
		bool own = false; // an apply of this subsystem made it
	};

	// False when it could not go.
	bool send(const WorldChange& change);
	// Applies another machine's change here.
	State apply(const WorldChange& change, net::PlayerId origin);
	// What a rest or a heal from `origin` shows, run or dropped here: a rest marks its full heal to come.
	HealShow show_of(const WorldChange& change, net::PlayerId origin);
	void apply_heal(HealKind kind);
	void claim(net::PlayerId from, const std::string& chest);
	void answered(const std::string& chest, bool granted);
	void request_release(const std::string& chest);
	// A zone's start or end from this machine; false when it could not go.
	bool send_zone(std::uint8_t type, const std::string& zone);
	void zone_message(std::uint8_t type, const std::string& zone, net::PlayerId origin);
	void record(net::PlayerId origin, const WorldChange& change, State state);
	void count(State state);

	Replicator& m_replicator;
	WorldGame& m_game;
	std::function<bool()> m_in_copy;
	bool m_applying_state = false; // an entry or a set
	bool m_applying_call = false;
	std::vector<Writer> m_writers; // calls in progress, innermost last
	std::uint32_t m_calls = 0; // shared calls in progress
	std::uint32_t m_unloads = 0; // ends of play in progress
	std::optional<WorldCall> m_outermost_call; // to be sent when it ends
	std::vector<std::pair<std::string, std::uint8_t>> m_moves; // started since the last tick, the last per platform
	// Per heal kind: waiting for a world controller, and the origin the host sends it on with
	std::array<std::optional<net::PlayerId>, 2> m_heals{};
	std::vector<net::PlayerId> m_resting; // the players whose rest's full heal is still to come
	std::map<std::string, net::PlayerId> m_claims; // the host: the chests clients hold
	std::set<std::string> m_pending; // a client: its claims not yet answered
	std::optional<std::string> m_opening; // a client: the chest of the grant it runs
	std::set<std::pair<std::string, net::PlayerId>> m_zones; // other players' zones in play, by origin
	// Sent as playing from here; a client's end that could not go waits for its next snapshot
	std::set<std::string> m_own_zones;
	struct Reading
	{
		std::string key;
		bool elsewhere = false;
	};
	std::optional<Reading> m_reading;
	std::deque<Record> m_records;
	View m_counts;
	std::vector<Notice> m_notices;
};

[[nodiscard]] std::string_view to_string(Container container) noexcept;
[[nodiscard]] std::string_view to_string(WorldState::State state) noexcept;
// A change as the logs and the dev window show it: "InteractedObjects Chest_12 = 1", "spawn point SpawnPoint.A in
// Lumiere", "map section 12", "rest", "heal full".
[[nodiscard]] std::string describe(const WorldChange& change);

} // namespace e33::game
