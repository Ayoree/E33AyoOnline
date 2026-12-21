#pragma once

#include "reflected.hpp"
#include "world_hits.hpp"

#include <e33/ue/hooks.hpp>
#include <e33/ue/objects.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <vector>

// The breaks and hits on the real game: the targets' own functions hooked, each call handed to the subsystem, another
// machine's hit called on the target loaded here, and the targets breaking here kept for the world load step; a
// character animation's game action run again through the world controller's executor, and an in-world dialogue started
// again through the dialogue system. Game thread only.
namespace e33::game
{

class WorldHitsAdapter final : public WorldHitGame
{
public:
	using AddHook = std::function<void(std::wstring_view path, ue::Pre pre, ue::Post post)>;
	// The live actor with this placed ID here; null when there is none.
	using Placed = std::function<ue::UObject*(NetId)>;
	// The world controller; null outside exploration.
	using Controller = std::function<ue::UObject*()>;
	// This machine's player watches another player's dialogue.
	using Watching = std::function<bool()>;

	WorldHitsAdapter(Placed placed, Controller controller, Watching watching);

	void attach(WorldHits& hits) noexcept
	{
		m_hits = &hits;
	}
	void add_hooks(const AddHook& add);

	// A damageable element whose break plays here, from its OnDamageReceived to its destruction: the world load step
	// leaves it to that break.
	[[nodiscard]] bool breaking(ue::UObject* element) const;

	Replayed replay(const WorldHit& hit) override;

private:
	// Its placed ID; nullopt for an actor no level placed.
	[[nodiscard]] static std::optional<NetId> id_of(ue::UObject* actor);
	void started(ue::Call& call, WorldHit::Kind kind);
	void animation_started(ue::Call& call);
	Replayed replay_animation(const WorldHit& hit);
	void bark_ended(ue::Call& call);
	Replayed replay_bark(const WorldHit& hit);
	void mark_breaking(ue::UObject* target);
	[[nodiscard]] bool is_breaking(ue::UObject* target) const;
	[[nodiscard]] ue::UObject* world_character(ue::UObject* context);

	Placed m_placed;
	Controller m_controller;
	Watching m_watching;
	WorldHits* m_hits = nullptr;
	Reflected m_reflected;
	std::unordered_set<std::uint64_t> m_breaking; // the targets' weak references
	std::vector<bool> m_obstacles_whole; // the obstacles' overlaps running here: not dissolving at their start
	std::vector<const ue::UObject*> m_bark_widgets; // the bark starts running here: the widget at their start
};

} // namespace e33::game
