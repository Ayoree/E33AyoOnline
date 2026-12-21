#pragma once

#include "net_id.hpp"
#include "replicator.hpp"
#include "subsystem.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The breaks and hits: a target this machine's player broke or hit, sent by its placed ID and replayed through the
// target's own function on every machine that has it loaded; a placed character's animation a game action started here
// and an in-world dialogue that started here, sent by their object's path and started again elsewhere. No UE: the game
// side is a WorldHitGame.
namespace e33::game
{

struct WorldHit
{
	// The message types
	enum class Kind : std::uint8_t
	{
		damage = 1, // `break`: a damageable element's OnDamageReceived; point the impact point
		prop = 2, // `prop_hit`: a prop's OnHitReceived; point the location, rotation pitch yaw roll
		crush = 3, // the crushing floor's TriggerDestruction
		aim = 4, // `aim_hit`: a free aim NPC target's FreeAimHit; point the hit location
		obstacle = 5, // `obstacle`: an Esquie obstacle (a world map rock or coral) its overlap broke
		animation = 6, // `animation`: a PlayCharacterAnimation game action, by `path`; no target
		bark = 7, // `bark`: an in-world dialogue's data, by `path`; no target
	};
	static constexpr std::size_t kinds = 7;
	static constexpr std::size_t max_path_bytes = 512;

	Kind kind = Kind::damage;
	NetId target{};
	std::array<float, 3> point{};
	std::array<float, 3> rotation{};
	bool disabled = false; // aim
	std::string path{}; // animation: the game action's object path; bark: the in-world dialogue's

	[[nodiscard]] bool by_path() const noexcept
	{
		return kind == Kind::animation || kind == Kind::bark;
	}
	friend bool operator==(const WorldHit&, const WorldHit&) = default;
};

[[nodiscard]] std::string_view to_string(WorldHit::Kind kind) noexcept;
[[nodiscard]] std::vector<std::byte> encode(const WorldHit& hit);
// Malformed: another size, a target that is no placed ID, `disabled` above 1, an empty or overlong path.
[[nodiscard]] std::optional<WorldHit> decode_hit(std::uint8_t type, std::span<const std::byte> payload);

// What the hits need from the game. Game thread.
class WorldHitGame
{
public:
	enum class Replayed : std::uint8_t
	{
		done,
		not_loaded,
		broken, // or breaking already
		failed,
		busy, // this machine cannot show it now
		loading, // the game loads it first, then starts it through the function its hooks tell
	};

	WorldHitGame() = default;
	WorldHitGame(const WorldHitGame&) = delete;
	WorldHitGame& operator=(const WorldHitGame&) = delete;
	virtual ~WorldHitGame() = default;

	// Another machine's hit, through the target's own function.
	virtual Replayed replay(const WorldHit& hit) = 0;
};

class WorldHits final : public Subsystem
{
public:
	static constexpr std::uint8_t subsystem_id = 14;

	struct Callbacks
	{
		// The host: the clients in its game, whose hits count.
		std::function<std::vector<net::PlayerId>()> clients_in_game;
	};

	struct KindCounts
	{
		std::uint64_t sent = 0;
		std::uint64_t replayed = 0;
		std::uint64_t not_loaded = 0;
		std::uint64_t broken = 0; // broken or breaking here already
		std::uint64_t failed = 0;
		std::uint64_t busy = 0;
		friend bool operator==(const KindCounts&, const KindCounts&) = default;
	};
	struct View
	{
		std::array<KindCounts, WorldHit::kinds> kinds; // by Kind, from damage
		std::uint64_t malformed = 0;
		friend bool operator==(const View&, const View&) = default;
	};

	WorldHits(Replicator& replicator, WorldHitGame& game, Callbacks callbacks);

	[[nodiscard]] std::uint8_t id() const noexcept override
	{
		return subsystem_id;
	}
	[[nodiscard]] std::string_view name() const noexcept override
	{
		return "world hits";
	}

	// This machine is in the host's game (the host: in its own).
	void set_in_game(bool in_game);
	// A target's function starts and ends here (its pre and post hooks; nullopt: a call that is no hit to send). The
	// outermost one, outside a replay, is this machine's own hit and is sent: at its start, or at its end for a hit
	// that only the call's own outcome tells (an obstacle's break, a bark's start). The start of one a replay left
	// loading is that replay's, not sent.
	void started(const std::optional<WorldHit>& hit);
	void ended(const std::optional<WorldHit>& hit = std::nullopt);

	void on_event(const wire::Event& event) override;
	void on_request(net::PlayerId from, const wire::Request& request) override;

	[[nodiscard]] View view() const noexcept
	{
		return m_view;
	}

private:
	static constexpr std::size_t max_loading = 8;

	void send(const WorldHit& hit);
	void replay(const WorldHit& hit);
	// A start the game makes once a replay's load ends: the replay's own, taken off the loading ones.
	[[nodiscard]] bool loaded_replay(const WorldHit& hit);
	[[nodiscard]] KindCounts& counts(WorldHit::Kind kind) noexcept;

	Replicator& m_replicator;
	WorldHitGame& m_game;
	Callbacks m_callbacks;
	bool m_in_game = false;
	int m_depth = 0; // targets' functions running here
	bool m_replaying = false;
	std::vector<WorldHit> m_loading; // replays the game loads first, the oldest first
	View m_view;
};

} // namespace e33::game
