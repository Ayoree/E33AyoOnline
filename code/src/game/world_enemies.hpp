#pragma once

#include "motion.hpp"
#include "replicator.hpp"
#include "subsystem.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <vector>

// The world enemies: which machine drives each one, a puppet's take when its machine's player draws it, its stun sent
// to the driver, the driver's dead-reckoned stream and the puppets shown from it. No UE: the game side is a
// WorldEnemyGame.
namespace e33::game
{

// What the game on a puppet's machine would have done for its own player: the call the puppet skipped, let through
// once the enemy is driven there.
enum class Reaction : std::uint8_t
{
	detection, // UpdateCharacterDetection
	vision, // an extra vision shape's SetAiState(2)
};

// E_AiStates, by value.
namespace ai_state
{
inline constexpr std::uint8_t roaming = 0;
inline constexpr std::uint8_t random_roaming = 1;
inline constexpr std::uint8_t chasing = 2;
inline constexpr std::uint8_t fleeing = 3;
inline constexpr std::uint8_t waiting = 4;
inline constexpr std::uint8_t waiting_trigger = 5;
inline constexpr std::uint8_t detect_player = 6;
inline constexpr std::uint8_t stun = 7;
inline constexpr std::uint8_t wait_for_reset = 9;
inline constexpr std::uint8_t invalid = 10;
} // namespace ai_state

// Detecting, chasing, fleeing or stunned: reacting to a player.
[[nodiscard]] bool reacting(std::uint8_t state) noexcept;
// "roaming", "chasing", ...; "?" for none of E_AiStates.
[[nodiscard]] std::string_view ai_state_name(std::uint8_t state) noexcept;

// What the enemies need from the game. Game thread.
class WorldEnemyGame
{
public:
	WorldEnemyGame() = default;
	WorldEnemyGame(const WorldEnemyGame&) = delete;
	WorldEnemyGame& operator=(const WorldEnemyGame&) = delete;
	virtual ~WorldEnemyGame() = default;

	// An enemy driven here as the game has it now; nullopt when it cannot be read.
	[[nodiscard]] virtual std::optional<motion::EnemyRead> sample(NetId enemy) = 0;
	// Every tick, a puppet with a sample: where and how to show it.
	virtual void show(NetId enemy, const motion::EnemySample& shown) = 0;
	// Whether a puppet still sees this machine's player and would react to it.
	[[nodiscard]] virtual bool draws(NetId enemy) = 0;
	// Driven elsewhere from now on: its brain stopped, its movement too.
	virtual void to_puppet(NetId enemy) = 0;
	// Driven here from now on, in this order: its movement back, its roaming point as the stream showed it, its state
	// written without a call, then the reaction it was taken for or a state entered.
	virtual void to_driver(NetId enemy) = 0;
	virtual void restore_roaming(NetId enemy, std::uint8_t index) = 0;
	virtual void set_current_state(NetId enemy, std::uint8_t state) = 0;
	virtual void react(NetId enemy, Reaction reaction) = 0;
	// SetAiState(state); nullopt: its MainState.
	virtual void enter_state(NetId enemy, std::optional<std::uint8_t> state) = 0;
	// EnterStunState(duration) on an enemy driven here.
	virtual void stun(NetId enemy, float duration) = 0;
	// Out of the world until it loads again (WaitForReset: hidden, no collision, as a flee or a won battle leaves it)
	// or back in it, through its own OnEnemyBattleStateLoaded; nothing when it already is.
	virtual void withdraw(NetId enemy, bool out) = 0;
	[[nodiscard]] virtual bool withdrawn(NetId enemy) = 0;
};

class WorldEnemies final : public Subsystem
{
public:
	static constexpr std::uint8_t subsystem_id = 13;
	static constexpr std::uint8_t enemy_stream = 8;
	static constexpr std::size_t shown_in_view = 16;

	struct Callbacks
	{
		std::function<std::uint64_t()> host_time_us;
		// The host: the clients in its game, whose loads count.
		std::function<std::vector<net::PlayerId>()> clients_in_game;
	};

	struct Counts
	{
		std::uint64_t takes_sent = 0; // asked, the host's own included
		std::uint64_t takes_granted = 0; // the host: granted; a client: its takes granted
		std::uint64_t takes_refused = 0;
		std::uint64_t stuns_sent = 0;
		std::uint64_t stuns_run = 0;
		std::uint64_t samples_written = 0; // new samples, not the same one again
		// The same by what made each one new, by motion::EnemyChange; none: an enemy's first
		std::array<std::uint64_t, motion::enemy_changes> samples_by_change{};
		std::uint64_t malformed = 0;
		friend bool operator==(const Counts&, const Counts&) = default;
	};
	struct EnemyView
	{
		NetId id;
		net::PlayerId driver = 0;
		bool driven = false; // here
		std::optional<std::uint8_t> state; // driven: the last written; a puppet: the shown one
		bool extrapolating = false;
		bool asking = false; // a take outstanding
		std::uint64_t samples = 0; // new samples written here
		motion::EnemyChange last_change = motion::EnemyChange::none; // what made the last one new
		friend bool operator==(const EnemyView&, const EnemyView&) = default;
	};
	struct View
	{
		std::size_t loaded = 0;
		std::size_t driven = 0;
		std::size_t puppets = 0;
		// Driven here first, those that wrote the most samples first, then the puppets, at most shown_in_view
		std::vector<EnemyView> enemies;
		Counts counts;
		friend bool operator==(const View&, const View&) = default;
	};

	WorldEnemies(Replicator& replicator, WorldEnemyGame& game, Callbacks callbacks);

	[[nodiscard]] std::uint8_t id() const noexcept override
	{
		return subsystem_id;
	}
	[[nodiscard]] std::string_view name() const noexcept override
	{
		return "world enemies";
	}

	// This machine is in the host's game (the host: in its own). A client out of it counts no loads at the host, which
	// it is told again in full once it is back.
	void set_in_game(bool in_game);
	// An enemy's begin play and end play here.
	void loaded(NetId enemy);
	void unloaded(NetId enemy);
	// A puppet's skipped call would have reacted to this machine's player: it asks for the enemy.
	void reacted(NetId enemy, Reaction reaction);
	// A puppet's skipped EnterStunState: its driver runs it.
	void stunned(NetId enemy, float duration);

	// Whether this machine drives the enemy: it owns its ID. Else it is a puppet here.
	[[nodiscard]] bool drives(NetId enemy) const;

	// Every tick, before the replicator's: the loads sent, the drivers given, the roles turned, the puppets shown.
	void update();

	void on_event(const wire::Event& event) override;
	void on_request(net::PlayerId from, const wire::Request& request) override;
	void on_state(NetId id, std::uint8_t stream, std::span<const std::byte> bytes, std::uint64_t host_time_us) override;
	void write_state(std::vector<wire::StateEntry>& out) override;
	// The host: an enemy's samples go only to the clients that have it loaded.
	[[nodiscard]] bool sends_to(NetId id, std::uint8_t stream, net::PlayerId player) const override;
	void reset() override;
	void player_left(net::PlayerId player) override;

	[[nodiscard]] View view() const;

private:
	enum class Type : std::uint8_t
	{
		loaded = 1, // request: count u16, NetId each
		unloaded = 2, // request: count u16, NetId each
		take = 3, // request: NetId
		refused = 4, // event to the requester: NetId
		stun = 5, // request, then an event to the driver: NetId, duration f32
	};

	// An enemy loaded here.
	struct Enemy
	{
		bool driven = false; // the role it was last turned to
		std::optional<Reaction> asking; // a take outstanding, for this reaction
		std::optional<std::uint8_t> shown_state; // a puppet's last shown
		bool extrapolating = false;
		motion::EnemyTrack track; // a driver's reads
		std::optional<motion::EnemySample> written; // a driver's last written
		std::uint64_t samples = 0;
		motion::EnemyChange last_change = motion::EnemyChange::none;
	};
	// What is known of an enemy's driver's stream: the host's, loaded here or not; a client's, while the host has it as
	// loaded here.
	struct Remote
	{
		net::PlayerId driver = 0;
		motion::EnemyBuffer buffer;
	};
	// The host: what it decides a take on.
	struct Record
	{
		std::optional<std::uint8_t> state; // its driver's last sample
		bool taken = false; // granted for a reaction, until its new driver's first sample
	};

	void send_loads();
	// The host: an enemy whose driver has it not loaded goes to the host, else to the lowest-numbered player that has
	// it.
	void assign_drivers();
	[[nodiscard]] bool has_loaded(net::PlayerId player, NetId enemy) const;
	void turn(NetId id, Enemy& enemy, bool driven);
	void show_puppets();
	// The host: a take from `requester`, granted or refused.
	void decide_take(net::PlayerId requester, NetId enemy);
	// The host: a stun to the enemy's driver.
	void relay_stun(NetId enemy, float duration);
	void take_answered(NetId enemy, bool granted);
	[[nodiscard]] bool is_host() const noexcept;
	[[nodiscard]] bool is_client() const noexcept;

	Replicator& m_replicator;
	WorldEnemyGame& m_game;
	Callbacks m_callbacks;
	bool m_in_game = false;
	std::map<NetId, Enemy> m_loaded;
	std::map<NetId, Remote> m_remotes;
	std::set<NetId> m_sent; // a client: the loads the host was told
	std::map<net::PlayerId, std::set<NetId>> m_loads; // the host: each client's
	std::map<NetId, Record> m_records; // the host
	Counts m_counts;
};

} // namespace e33::game
