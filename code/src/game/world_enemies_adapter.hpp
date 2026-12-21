#pragma once

#include "montages.hpp"
#include "reflected.hpp"
#include "registry.hpp"
#include "world_enemies.hpp"

#include <e33/ue/hooks.hpp>
#include <e33/ue/objects.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>

// The world enemies on the real game: the placed enemies of the levels shown, a driven one read for its stream, a
// puppet's decisions skipped and its place and state written from the stream, the turns between the two. Game thread
// only.
namespace e33::game
{

class WorldEnemiesAdapter final : public WorldEnemyGame
{
public:
	using AddHook = std::function<void(std::wstring_view path, ue::Pre pre, ue::Post post)>;

	struct Counts
	{
		std::uint64_t skipped = 0; // a puppet's decisions and brain starts
		std::uint64_t stuns_from_flee = 0; // a puppet's flee stun, the driver's own
		friend bool operator==(const Counts&, const Counts&) = default;
	};

	explicit WorldEnemiesAdapter(Montages& montages);

	void attach(WorldEnemies& enemies);
	void add_hooks(const AddHook& add);

	// The placed actors of a level shown (its whole list) and hidden, and another world (WorldAdapter's listener).
	void level_shown(std::uint64_t level, const std::vector<Registry::Actor>& actors);
	void level_hidden(std::uint64_t level);
	void world_changed();
	// Every tick, before the subsystem's: the enemies gone since (destroyed, garbage) are unloaded.
	void tick();

	[[nodiscard]] std::optional<motion::EnemyRead> sample(NetId enemy) override;
	void show(NetId enemy, const motion::EnemySample& shown) override;
	[[nodiscard]] bool draws(NetId enemy) override;
	void to_puppet(NetId enemy) override;
	void to_driver(NetId enemy) override;
	void restore_roaming(NetId enemy, std::uint8_t index) override;
	void set_current_state(NetId enemy, std::uint8_t state) override;
	void react(NetId enemy, Reaction reaction) override;
	void enter_state(NetId enemy, std::optional<std::uint8_t> state) override;
	void stun(NetId enemy, float duration) override;
	void withdraw(NetId enemy, bool out) override;
	[[nodiscard]] bool withdrawn(NetId enemy) override;

	[[nodiscard]] Counts counts() const noexcept
	{
		return m_counts;
	}

private:
	struct Enemy
	{
		ue::Weak actor;
		std::uint64_t level = 0;
		std::optional<motion::EnemySample> shown; // as last written on it
		MontagePlayer montage;
	};
	// This adapter's own calls into an enemy: its hooks let them through.
	class Own
	{
	public:
		explicit Own(bool& flag) noexcept : m_flag(flag), m_was(flag)
		{
			m_flag = true;
		}
		~Own()
		{
			m_flag = m_was;
		}
		Own(const Own&) = delete;
		Own& operator=(const Own&) = delete;

	private:
		bool& m_flag;
		bool m_was;
	};

	[[nodiscard]] bool is_enemy(ue::UObject* actor);
	[[nodiscard]] ue::UObject* actor_of(NetId enemy) const;
	// Its placed ID, also for one whose level was not walked yet (its begin play comes first).
	[[nodiscard]] std::optional<NetId> id_of(ue::UObject* actor) const;
	// Shown here from another machine's stream, and the call not this adapter's: its decision is skipped.
	[[nodiscard]] bool puppet(ue::UObject* actor) const;
	// The game's own test of whether the enemy would react to this machine's player.
	[[nodiscard]] bool should_react(ue::UObject* actor);
	void forget(NetId enemy);
	[[nodiscard]] std::optional<std::uint8_t> encounter_index(ue::UObject* actor);
	void write_encounter(ue::UObject* actor, std::uint8_t index);
	void call(ue::UObject* actor, std::wstring_view function);
	void set_ai_state(ue::UObject* actor, std::uint8_t state);
	void movement_ticks(ue::UObject* actor, bool on);

	Montages& m_montages;
	WorldEnemies* m_enemies = nullptr;
	Reflected m_reflected;
	ue::Weak m_class;
	std::map<NetId, Enemy> m_known;
	std::unordered_map<std::uint64_t, NetId> m_by_actor; // the actor's weak reference
	std::map<std::uint64_t, std::vector<NetId>> m_levels;
	bool m_own = false;
	ue::Weak m_vision; // within this enemy's OnExtraVisionShapeBeginOverlap
	ue::Weak m_fleeing; // within this enemy's OnBattleFled
	Counts m_counts;
};

} // namespace e33::game
