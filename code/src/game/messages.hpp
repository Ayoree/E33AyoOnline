#pragma once

#include "authority.hpp"
#include "domains.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

// Game messages use the reliable channel or snapshot blob. Replication messages live in wire.hpp.
// The handshake already checks the mod version.
namespace e33::game
{

struct Prepared
{};
struct Status
{
	HostState state = HostState::preparing;
	Busy busy = Busy::none;
	// The host pauses for players loading, or loads its own map change: a client in its game waits paused with it
	bool held = false;
};
struct Loaded
{
	std::uint32_t snapshot = 0;
	LoadResult result = LoadResult::ok;
	Hashes hashes{};
};
struct Verdict
{
	std::uint32_t snapshot = 0;
	std::uint8_t differing = 0;
	bool out_of_sync = false;
};
struct Resync
{};
// The host started a map change: a travel snapshot follows, and the host's events wait for it.
struct Travel
{
	std::uint32_t snapshot = 0;
};
// After a battle, or after a travel whose arrival the host's events passed: the host asks for the client's hashes at
// its next safe moment. Each side says the last of the host's events its hashes include.
struct Check
{
	std::uint32_t id = 0;
	std::uint32_t events_through = 0;
	bool whole = false; // a travel's: nothing left out of the hashes that a battle's check leaves out
};
struct Checked
{
	std::uint32_t id = 0;
	Hashes hashes{};
	std::uint32_t events_through = 0;
};
using Message = std::variant<Prepared, Status, Loaded, Verdict, Resync, Travel, Check, Checked>;

[[nodiscard]] std::vector<std::byte> encode(const Message& message);
// Nullopt for anything malformed: an unknown type, a value out of range, bytes left over.
[[nodiscard]] std::optional<Message> decode(std::span<const std::byte> data);

inline constexpr std::uint32_t snapshot_tag = 1;
inline constexpr std::size_t max_snapshot_bytes = 16u << 20;
inline constexpr std::size_t max_map_name = 128;
inline constexpr std::size_t max_snapshot_owners = 4096;
inline constexpr std::size_t max_subsystem_cut = 16 * 1024;

// A subsystem's own state at the cut (the avatars' roster).
struct SubsystemCut
{
	std::uint8_t subsystem = 0;
	std::vector<std::byte> bytes;
	friend bool operator==(const SubsystemCut&, const SubsystemCut&) = default;
};

// What the replication carries with a snapshot: the host's last event in it, the session seed, the ownership table, the
// subsystems' state, all as they were when the snapshot was made.
struct SnapshotCut
{
	std::uint32_t events_through = 0;
	std::uint64_t seed = 0;
	std::vector<Owner> owners;
	std::vector<SubsystemCut> subsystems;
	friend bool operator==(const SnapshotCut&, const SnapshotCut&) = default;
};

// Where a travel snapshot goes: the level the host is changing map to and its spawn point.
struct Destination
{
	std::string level;
	std::string spawn_point; // the GameplayTag's name
	bool load = false; // the map change ends the host's load of a save (GI.IsLoadingMapFromLoadGame)
	friend bool operator==(const Destination&, const Destination&) = default;
};

struct SnapshotHeader
{
	std::uint32_t id = 0;
	Hashes hashes{};
	std::string map;
	SnapshotCut cut;
	std::optional<Destination> travel;
};

[[nodiscard]] std::vector<std::byte> encode_snapshot(const SnapshotHeader& header, std::span<const std::byte> gvas);

struct SnapshotView
{
	SnapshotHeader header;
	std::span<const std::byte> gvas;
};
[[nodiscard]] std::optional<SnapshotView> decode_snapshot(std::span<const std::byte> blob);

} // namespace e33::game
