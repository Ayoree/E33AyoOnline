#pragma once

#include <e33/game/coop.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// What the dev Replication window shows.
namespace e33::game
{

struct ReplicationView
{
	struct Level
	{
		std::string name;
		std::size_t entries = 0;
		std::size_t ambiguous = 0;
		std::uint64_t walk_us = 0;
		friend bool operator==(const Level&, const Level&) = default;
	};
	struct OwnerRow
	{
		std::string id;
		std::uint8_t player = 0;
		friend bool operator==(const OwnerRow&, const OwnerRow&) = default;
	};
	struct SubsystemRow
	{
		std::string name;
		std::uint64_t events_in = 0;
		std::uint64_t events_out = 0;
		std::uint64_t requests_in = 0;
		std::uint64_t requests_out = 0;
		std::uint64_t forwarded_in = 0; // another client's requests, forwarded by the host's network thread
		std::uint64_t dropped = 0;
		friend bool operator==(const SubsystemRow&, const SubsystemRow&) = default;
	};
	struct StreamRow
	{
		std::string id;
		std::uint8_t stream = 0;
		bool own = false;
		std::size_t bytes = 0;
		std::uint64_t entries = 0;
		std::uint64_t host_time_us = 0; // of the newest entry
		friend bool operator==(const StreamRow&, const StreamRow&) = default;
	};
	// Bytes the replicator handed the session (a message to every client once) and received
	struct Bytes
	{
		std::uint64_t out = 0;
		std::uint64_t in = 0;
		friend bool operator==(const Bytes&, const Bytes&) = default;
	};
	// A subsystem's events and requests, or a stream's entries of every ID
	struct TrafficRow
	{
		std::string subsystem; // the stream's owner for a stream
		std::optional<std::uint8_t> stream;
		Bytes total; // since the mod started
		Bytes rate; // per second, over the last whole second
		friend bool operator==(const TrafficRow&, const TrafficRow&) = default;
	};
	struct PointRow
	{
		std::string name;
		std::string decider;
		std::uint16_t epoch = 0;
		std::uint64_t seed = 0;
		std::uint64_t decided = 0;
		std::uint64_t hits = 0;
		std::uint64_t misses = 0;
		std::uint64_t late = 0;
		std::uint64_t draws = 0;
		std::size_t waiting = 0;
		friend bool operator==(const PointRow&, const PointRow&) = default;
	};
	struct FlagChange
	{
		std::string name;
		bool value = false;
		std::uint8_t origin = 0;
		bool applied = false;
		friend bool operator==(const FlagChange&, const FlagChange&) = default;
	};
	// A change of the shared inventory, as this machine has it.
	struct InventoryChange
	{
		std::string change; // add, add instance, remove, receive gold, spend gold, refill; stock: a merchant's
		std::string name; // the item, or the merchant
		std::string amount; // with its unit; empty for a refill
		std::uint8_t origin = 0;
		std::uint32_t number = 0; // the origin's
		std::string state; // sent, applied, echo, failed, waiting, dropped
		bool missed = false; // failed or dropped: the change is not here
		friend bool operator==(const InventoryChange&, const InventoryChange&) = default;
	};
	// A change of a shared state as one line, as this machine has it: the world's, the story's, the roster's, a
	// progression call.
	struct ChangeRow
	{
		std::string change; // "InteractedObjects Chest_12 = 1", "Maelle joined", "attributes Maelle 1 = 12", ...
		std::uint8_t origin = 0;
		std::string state; // the subsystem's to_string: sent, applied, no object, equal, held, "echo, skipped", ...
		bool missed = false; // the change is not here: failed or dropped, or a roster change held or refused
		friend bool operator==(const ChangeRow&, const ChangeRow&) = default;
	};
	struct ClaimRow
	{
		std::string chest;
		std::uint8_t player = 0;
		friend bool operator==(const ClaimRow&, const ClaimRow&) = default;
	};
	struct ZoneRow
	{
		std::string zone;
		std::uint8_t player = 0; // whose run plays
		friend bool operator==(const ZoneRow&, const ZoneRow&) = default;
	};
	// The state link to one player.
	struct LinkRow
	{
		std::uint8_t player = 0;
		std::uint32_t sent = 0;
		std::uint32_t received = 0;
		std::size_t acknowledged = 0;
		std::size_t left_out = 0;
		std::uint64_t empty = 0;
		friend bool operator==(const LinkRow&, const LinkRow&) = default;
	};
	// Another player as this machine shows it.
	struct AvatarRow
	{
		std::uint8_t player = 0;
		std::string character;
		std::string presence; // absent, walking, riding
		bool same_map = false;
		std::size_t samples = 0;
		std::uint64_t delay_us = 0;
		std::optional<std::uint64_t> newest_age_us;
		bool extrapolating = false;
		std::string state; // the avatar: loading the class, shown, riding
		std::uint64_t montage = 0;
		std::uint8_t movement_mode = 0;
		std::uint8_t custom_mode = 0;
		bool aiming = false; // its arm ring lit
		std::string stand_in; // a scene's or the camp's, shown for its character; empty: none
		friend bool operator==(const AvatarRow&, const AvatarRow&) = default;
	};
	// A world enemy loaded here.
	struct EnemyRow
	{
		std::string id;
		std::uint8_t driver = 0;
		bool driven = false; // here; else a puppet
		std::string state; // driven: the last written; a puppet: the shown one; empty: none yet
		bool extrapolating = false;
		bool asking = false; // a take outstanding
		std::uint64_t samples = 0; // driven: new samples written here
		std::string change; // driven: what made the last one new
		friend bool operator==(const EnemyRow&, const EnemyRow&) = default;
	};
	// One type of the breaks and hits.
	struct HitRow
	{
		std::string type;
		std::uint64_t sent = 0;
		std::uint64_t replayed = 0;
		std::uint64_t skipped = 0; // not loaded here, broken or playing already, failed, or this game busy
		friend bool operator==(const HitRow&, const HitRow&) = default;
	};

	bool available = false;
	CoopView::Role role = CoopView::Role::none;
	std::string mode; // a client's: off, holding, live
	std::uint32_t seq = 0;
	std::uint32_t cut = 0;
	std::size_t held = 0;
	std::uint64_t cut_dropped = 0;
	std::uint64_t overflows = 0;
	std::uint64_t malformed = 0;
	std::uint64_t refused = 0;
	std::size_t state_bytes = 0;

	std::size_t placed = 0;
	std::size_t bound = 0;
	std::size_t ambiguous = 0;
	std::string ids_off;
	std::vector<Level> levels;
	std::vector<OwnerRow> owners;
	std::vector<SubsystemRow> subsystems;
	std::vector<StreamRow> streams;
	std::vector<PointRow> points;
	std::vector<TrafficRow> traffic; // the subsystems' (core first), then the streams'
	Bytes state_total; // the state messages whole: entries, headers, acknowledgements
	Bytes state_rate;

	std::vector<FlagChange> flags;
	std::uint64_t flags_sent = 0;
	std::uint64_t flags_applied = 0;
	std::uint64_t flags_equal = 0;
	std::uint64_t flags_unknown = 0;
	std::vector<InventoryChange> inventory; // the newest first
	std::uint64_t inventory_sent = 0;
	std::uint64_t inventory_applied = 0;
	std::uint64_t inventory_echoes = 0;
	std::uint64_t inventory_failed = 0;
	std::size_t inventory_waiting = 0;
	std::uint64_t inventory_dropped = 0;
	std::uint64_t inventory_malformed = 0;
	std::uint64_t inventory_skipped = 0; // the game's own writers skipped in a cinematic's copy
	std::vector<ChangeRow> world; // the newest first
	std::vector<ClaimRow> claims; // the host's
	std::vector<ZoneRow> zones; // trigger zones in play on other machines
	std::uint64_t zones_held = 0; // this machine's runs of them refused
	std::uint64_t world_sent = 0;
	std::uint64_t world_applied = 0;
	std::uint64_t world_stored = 0;
	std::uint64_t world_equal = 0;
	std::uint64_t world_failed = 0;
	std::uint64_t world_echoes = 0;
	std::uint64_t world_unloads = 0; // writers inside this machine's unload, skipped
	std::size_t world_waiting = 0;
	std::uint64_t world_malformed = 0;
	std::uint64_t claims_granted = 0;
	std::uint64_t claims_refused = 0;
	std::size_t world_indexed = 0; // the objects loaded here with an entry
	std::vector<ChangeRow> story; // the newest first
	std::uint64_t story_sent = 0;
	std::uint64_t story_applied = 0;
	std::uint64_t story_equal = 0;
	std::uint64_t story_failed = 0;
	std::uint64_t story_malformed = 0;
	std::uint64_t story_skipped = 0; // the game actions after a battle skipped here
	std::vector<ChangeRow> roster; // the newest first
	std::uint64_t roster_sent = 0;
	std::uint64_t roster_applied = 0;
	std::uint64_t roster_equal = 0;
	std::uint64_t roster_failed = 0;
	std::size_t roster_held = 0; // now
	std::uint64_t roster_dropped = 0;
	std::uint64_t roster_refused = 0; // the host: a client's team page took a member out
	std::uint64_t roster_malformed = 0;
	std::vector<ChangeRow> progression; // the newest first
	std::uint64_t progression_sent = 0;
	std::uint64_t progression_applied = 0;
	std::uint64_t progression_echoes_run = 0;
	std::uint64_t progression_echoes_skipped = 0;
	std::size_t progression_waiting = 0; // now
	std::uint64_t progression_failed = 0;
	std::uint64_t progression_dropped = 0;
	std::uint64_t progression_refused = 0; // the host: a client's call on a character it does not control
	std::uint64_t progression_malformed = 0;
	std::size_t enemies_loaded = 0;
	std::size_t enemies_driven = 0;
	std::size_t enemies_puppets = 0;
	std::vector<EnemyRow> enemies; // driven here first, at most 16
	std::uint64_t takes_sent = 0;
	std::uint64_t takes_granted = 0;
	std::uint64_t takes_refused = 0;
	std::uint64_t stuns_sent = 0;
	std::uint64_t stuns_run = 0;
	std::uint64_t enemy_samples = 0; // new samples written
	// The same by what made each one new: an enemy's first, a discrete field, moved, turned, the montage's position
	std::array<std::uint64_t, 5> enemy_samples_by_change{};
	std::uint64_t enemies_malformed = 0;
	std::uint64_t puppet_calls_skipped = 0; // the puppets' decisions and brain starts
	std::uint64_t flee_stuns_left = 0; // a puppet's flee stun, its driver's own run instead
	std::uint64_t hostless_engages = 0; // the host: battles started from a client's enemy's parameters
	std::array<HitRow, 7> hits; // break, prop hit, crush, aim hit, obstacle, animation, bark
	std::uint64_t hits_malformed = 0;
	std::vector<LinkRow> links;
	std::string presence; // this player's
	std::string character; // the one it walks as
	std::string stand_in; // a scene's or the camp's, walked as meanwhile; empty: none
	std::vector<AvatarRow> avatars;
	std::uint64_t switches = 0;
	std::size_t watchers = 0; // players with no character free, watching another's
	bool companions = true;
	// The calls skipped on another player's Esquie since the mod started, by function
	std::vector<std::pair<std::string, std::uint64_t>> puppet_skips;
	// The other players' free aim shots shown here since the mod started, and those not shown
	std::uint64_t shots_shown = 0;
	std::uint64_t shots_missed = 0;
	friend bool operator==(const ReplicationView&, const ReplicationView&) = default;
};

} // namespace e33::game
