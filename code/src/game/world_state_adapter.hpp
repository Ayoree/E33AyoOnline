#pragma once

#include "game_adapter.hpp"
#include "reflected.hpp"
#include "world_index.hpp"
#include "world_state.hpp"

#include <e33/ue/fname.hpp>
#include <e33/ue/hooks.hpp>
#include <e33/ue/maps.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The world's game side: the hooks on the writers, the readers, a platform's move, the sets, the shared calls and the
// player's press, which only read and hand what they read to the subsystem; a ride's end kept off this machine's player
// when another machine's move ended it; the GameInstance's containers read and written through the engine's map code,
// the objects loaded here indexed by their entries, an entry shown on its object through that object's own load step or
// a chest's own opening, the sets, the rest and heal calls, and a granted chest opened. Game thread only.
namespace e33::game
{

class WorldStateAdapter final : public WorldGame
{
public:
	using AddHook = std::function<void(std::wstring_view path, ue::Pre pre, ue::Post post)>;

	explicit WorldStateAdapter(GameAdapter& game);

	void attach(WorldState& world) noexcept
	{
		m_world = &world;
	}
	// `held` runs when the host's own press on a chest is skipped, another player holding it.
	void add_hooks(const AddHook& add, std::function<void()> held);
	// Whether a damageable element's break plays here: its entry is then only stored, the break finishing it.
	void set_breaking(std::function<bool(ue::UObject*)> breaking)
	{
		m_breaking = std::move(breaking);
	}
	// The characters a heal's effects play at: every other player's shown here and, with `own`, this machine's.
	void set_characters(std::function<std::vector<ue::UObject*>(bool own)> characters)
	{
		m_characters = std::move(characters);
	}
	// A map change: the index drops what is gone.
	void map_changed();
	[[nodiscard]] std::size_t indexed() const noexcept
	{
		return m_index.size();
	}

	[[nodiscard]] std::optional<std::uint8_t> entry(Container container, std::string_view key) override;
	Written write(Container container, std::string_view key, std::uint8_t value, bool on_object) override;
	Added add_spawn_point(std::string_view level, std::string_view tag) override;
	Added add_map_section(std::uint8_t section) override;
	bool rest() override;
	[[nodiscard]] bool controller() override;
	bool heal(HealKind kind, HealShow show) override;
	void healed_here(HealShow show) override;
	bool open(std::string_view chest) override;

private:
	// The GameInstance's properties the world adapter uses, checked once.
	struct Containers
	{
		ue::maps::Map interacted; // FName -> bool
		ue::maps::Map transient_interacted; // FName -> bool
		ue::maps::Map gpe_states; // FName -> bool
		ue::maps::Map moving_platforms; // FName -> E_GPE_MovingAlongSplineDestination
		ue::maps::Map spawn_points; // UnlockedSpawnPoints: FName -> S_LevelSpawnPointsData
		ue::reflection::Property level_name; // S_LevelSpawnPointsData.LevelAssetName
		ue::reflection::Property tags; // S_LevelSpawnPointsData.SpawnPointTags: TArray<FGameplayTag>, each an FName
		ue::reflection::Property sections; // UnlockedMapSections: TArray<uint8>

		[[nodiscard]] const ue::maps::Map& of(Container container) const noexcept;
	};
	// S_GPE_MovingAlongSplineParameters, as MoveToDestination takes it.
	struct MoveLayout
	{
		ue::reflection::Property parameters; // the platform's CurrentParameters
		ue::reflection::Property spline;
		ue::reflection::Property destination;
		ue::reflection::Property duration;
	};

	// The container and key an object of this kind keeps its entry under; nullopt when it cannot be read.
	[[nodiscard]] std::optional<std::pair<Container, ue::FName>> key_of(WorldIndex::Kind kind, ue::UObject* object);
	// The object read or wrote its entry: it is the one loaded with that key.
	std::optional<std::pair<Container, ue::FName>> loaded(WorldIndex::Kind kind, ue::UObject* object);
	// The same, as a writer's hook hands it to the subsystem.
	[[nodiscard]] std::optional<std::pair<Container, std::string>> written(WorldIndex::Kind kind, ue::UObject* object);
	// The interaction system's active interaction when it is a chest; null otherwise.
	[[nodiscard]] ue::UObject* chest_of(ue::UObject* system);
	// A trigger zone's key: its interaction component's ID, the key of its entry.
	[[nodiscard]] std::optional<std::string> zone_key(ue::UObject* zone);
	// Each level's count of unlocked rest points.
	[[nodiscard]] std::vector<std::pair<ue::FName, std::int32_t>> spawn_counts();
	[[nodiscard]] std::int32_t sections_count();
	[[nodiscard]] const Containers* containers();
	[[nodiscard]] const MoveLayout* move_layout(const ue::UObject* platform);
	// A chest another machine opened plays its own opening here, but for its loot and the opener's rumble, which skip
	// themselves while it runs; the opening writes the entry. False when it did not.
	bool play_opening(ue::UObject* chest, std::string_view key);
	// Runs the kind's load step on the object loaded with the entry; false when it could not.
	bool show(WorldIndex::Kind kind, ue::UObject* object, std::uint8_t value);
	// The game's screens on show here that a heal changes
	struct HealScreens
	{
		ue::UObject* rest_menu = nullptr; // a rest point's menu in the viewport
		std::vector<ue::UObject*> team_statuses; // the party's health, its heal cartridge active
		std::vector<ue::UObject*> team_pages; // the game menu's team page, active
	};
	[[nodiscard]] HealScreens heal_screens();
	// After another machine's heal: what those screens play and reload after their own heal. True when a party heal's
	// count played its sound.
	bool show_heal(HealKind kind, const HealScreens& screens);
	// The heal's two effects as the game spawns them at its player, at each character `m_characters(own)` gives, and,
	// with `sound`, the heal's or the rest's sound.
	void play_heal(HealShow show, bool own, bool sound);
	// An asset by its object path, loaded when it is not in memory; null when it cannot be.
	[[nodiscard]] ue::UObject* asset(std::wstring_view path);
	// An interface event the object may not implement, as the game's own interface message: absent, nothing runs.
	bool state_loaded(ue::UObject* owner, std::wstring_view function, std::wstring_view parameter, bool value);
	// A toggle's load step acts on true alone, as one loaded starts off: one still on turns back through its own
	// interaction with Instant (a lever still plays its lever back, then saves the same false).
	bool untoggle(ue::UObject* owner);
	bool activate(ue::UObject* owner, bool value);
	bool flip_flop(ue::UObject* controller, bool value);
	bool move(ue::UObject* platform, std::uint8_t destination);
	// A ride's end (its pre hook): a move this machine applied, with no start played here since the last end and its
	// player not locked on the ride, skips the end and runs the base's own (`base`) in its place.
	void ride_ended(ue::Call& end, bool base);
	[[nodiscard]] ue::UObject* owner_of(ue::UObject* component);
	[[nodiscard]] ue::UObject* interaction_system();
	bool call(ue::Frame* frame, ue::UObject* object);
	[[nodiscard]] std::optional<ue::FName> name(std::string_view text);
	// The name as text, kept for name() to give back without a call into the game.
	[[nodiscard]] std::string text_of(ue::FName name);

	GameAdapter& m_game;
	WorldState* m_world = nullptr;
	Reflected m_reflected;
	WorldIndex m_index;
	AppliedMoves m_applied_moves;
	const ue::UObject* m_moving = nullptr; // the platform move() is moving, until its MoveToDestination's pre hook
	const ue::UObject* m_opening = nullptr; // the chest play_opening() is opening
	std::uint32_t m_put_aways = 0; // a document's put away calls in progress, the base's inside a subclass's
	// The reading cube whose put away runs after another player read it: its journal item and game action after
	// reading skip themselves
	const ue::UObject* m_read_elsewhere = nullptr;
	std::function<bool(ue::UObject*)> m_breaking;
	std::function<std::vector<ue::UObject*>(bool own)> m_characters;
	std::optional<Containers> m_containers;
	std::optional<MoveLayout> m_move;
	// Read by the sets' pre hooks
	std::vector<std::pair<ue::FName, std::int32_t>> m_spawn_counts;
	std::int32_t m_sections = 0;
};

} // namespace e33::game
