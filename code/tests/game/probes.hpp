#pragma once

#include "registry.hpp"
#include "replicator.hpp"
#include "subsystem.hpp"

#include <e33/game/coop.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <vector>

// Test subsystem for replication over an in-memory session.
namespace e33::game
{

using Position = std::array<double, 3>;

// What the probes need from the game.
class ProbeGame
{
public:
	struct Level
	{
		Registry::LevelDigest digest;
		std::string name;
	};
	struct HashesNow
	{
		Busy busy = Busy::none;
		std::optional<Hashes> hashes;
		std::string error;
	};

	ProbeGame() = default;
	ProbeGame(const ProbeGame&) = delete;
	ProbeGame& operator=(const ProbeGame&) = delete;
	virtual ~ProbeGame() = default;

	// The local character's location; nullopt with no character.
	[[nodiscard]] virtual std::optional<Position> position() = 0;
	// The per-domain hashes of a snapshot made now, or what keeps this game from one.
	[[nodiscard]] virtual HashesNow hashes() = 0;
	[[nodiscard]] virtual std::vector<Level> levels() = 0;
	[[nodiscard]] virtual std::uint64_t now_us() = 0;
	[[nodiscard]] virtual std::uint32_t random() = 0;
};

inline constexpr std::uint8_t position_stream = 1;
inline constexpr std::size_t rolls_kept = 8;
inline constexpr std::size_t values_per_roll = 3;

class Probes final : public Subsystem
{
public:
	static constexpr std::uint8_t subsystem_id = 2;

	struct PlayerPosition
	{
		net::PlayerId player = 0;
		Position position{};
		std::uint64_t host_time_us = 0;
		friend bool operator==(const PlayerPosition&, const PlayerPosition&) = default;
	};
	struct Roll
	{
		bool seeded = false;
		std::vector<std::uint64_t> host;
		std::vector<std::uint64_t> here;
		friend bool operator==(const Roll&, const Roll&) = default;
	};
	struct LevelCompare
	{
		std::string name;
		bool equal = false;
		std::uint32_t here = 0;
		std::uint32_t host = 0;
		friend bool operator==(const LevelCompare&, const LevelCompare&) = default;
	};
	struct HashesCompare
	{
		bool done = false;
		std::string reason; // why nothing was compared
		std::uint8_t differing = 0;
		friend bool operator==(const HashesCompare&, const HashesCompare&) = default;
	};
	struct View
	{
		std::optional<Position> local;
		std::vector<PlayerPosition> positions;
		std::optional<std::uint64_t> ping_us;
		std::uint64_t pings_seen = 0;
		net::PlayerId token_owner = net::host_player;
		std::vector<Roll> rolls; // the newest first
		std::vector<LevelCompare> levels;
		bool levels_compared = false;
		HashesCompare hashes;
		friend bool operator==(const View&, const View&) = default;
	};

	Probes(Replicator& replicator, ProbeGame& game);

	[[nodiscard]] std::uint8_t id() const noexcept override
	{
		return subsystem_id;
	}
	[[nodiscard]] std::string_view name() const noexcept override
	{
		return "probes";
	}

	// Clients request pings and comparisons. The host rolls.
	void ping();
	void take_token();
	void roll();
	void seeded_roll();
	void compare_placed();
	void hashes_now();

	void on_event(const wire::Event& event) override;
	void on_request(net::PlayerId from, const wire::Request& request) override;
	void on_state(NetId id, std::uint8_t stream, std::span<const std::byte> bytes, std::uint64_t host_time_us) override;
	void write_state(std::vector<wire::StateEntry>& out) override;
	void reset() override;
	void player_left(net::PlayerId player) override;

	[[nodiscard]] View view() const;

private:
	enum class Type : std::uint8_t
	{
		ping = 1, // request: number u32; event: the same, from its client
		roll, // event: the host's values
		seeded_roll, // event: the host's values
		placed_ids, // request and targeted event: the levels' digests
		hashes, // request; targeted event: busy u8, hashes
	};

	void add_roll(Roll roll);

	Replicator& m_replicator;
	ProbeGame& m_game;
	Point m_roll;
	Point m_seeded_roll;
	NetId m_token;
	std::map<net::PlayerId, PlayerPosition> m_positions;
	std::optional<Position> m_local;
	std::uint32_t m_next_ping = 1;
	std::map<std::uint32_t, std::uint64_t> m_pings; // sent, by number
	std::optional<std::uint64_t> m_ping_us;
	std::uint64_t m_pings_seen = 0;
	std::deque<Roll> m_rolls;
	std::vector<ProbeGame::Level> m_sent_levels;
	std::vector<LevelCompare> m_levels;
	bool m_levels_compared = false;
	ProbeGame::HashesNow m_own_hashes;
	HashesCompare m_hashes;
};

} // namespace e33::game
