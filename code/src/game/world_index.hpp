#pragma once

#include "world_state.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <utility>
#include <vector>

// The objects loaded here that show the world's entries, by the entry they read or write. It holds the world adapter's
// references and never looks into them: the adapter says whether one still lives. Game thread only.
namespace e33::game
{

class WorldIndex
{
public:
	using Ref = std::uint64_t; // an object as the adapter names it; 0 is none
	using Alive = std::function<bool(Ref)>;

	// Each kind shows an entry through its own load step.
	enum class Kind : std::uint8_t
	{
		old_base, // BP_jRPG_InteractionObject_Base_C: chests, documents, free aim buttons
		interaction, // BP_Interaction_SerializableComponent_C
		level_sequence, // BP_LevelSequenceExecutor_SerializableComponent_C
		gpe, // BP_GPE_SerializableComponent_C
		destructible, // BP_Destructible_SerializableComponent_C
		flip_flop, // BP_GPE_Controller_FlipFlop_C
		platform, // BP_MovingPlatform_SerializableComponent_C
		enviro, // BP_EnviroDestructible_C: breakable lamps
	};
	struct Object
	{
		Kind kind = Kind::old_base;
		Ref ref = 0;
		friend bool operator==(const Object&, const Object&) = default;
	};

	explicit WorldIndex(Alive alive);

	// The object read or wrote the entry under `key` (the adapter's number for its name): it is the one loaded with it.
	void record(Container container, std::uint64_t key, Object object);
	// The live object loaded with the key; one gone is dropped.
	[[nodiscard]] std::optional<Object> find(Container container, std::uint64_t key);
	// Drops every object gone: at a map change.
	void prune();
	[[nodiscard]] std::size_t size() const noexcept
	{
		return m_objects.size();
	}

private:
	Alive m_alive;
	std::map<std::pair<Container, std::uint64_t>, Object> m_objects;
};

[[nodiscard]] std::string_view to_string(WorldIndex::Kind kind) noexcept;

// The platforms whose latest move this machine applied for another machine's entry, and those whose ride played its
// start here. An applied move starts without the start feedback the activation plays, so its ride's end must not play
// the rider's end feedback on this machine's player either; but a start played here since the last end still waits for
// that end to undo it. Game thread only.
class AppliedMoves
{
public:
	using Ref = WorldIndex::Ref;

	explicit AppliedMoves(WorldIndex::Alive alive);

	// The platform's ride played its start here.
	void begun(Ref platform);
	// A move of the platform starts: applied for another machine, or this machine's own, which replaces it.
	void started(Ref platform, bool applied);
	// The platform's move ended: whether this machine applied it with no start played here since the last end. Each
	// end is told once.
	[[nodiscard]] bool ended(Ref platform);
	// Drops every platform gone: at a map change.
	void prune();
	[[nodiscard]] std::size_t size() const noexcept
	{
		return m_platforms.size();
	}

private:
	struct Platform
	{
		bool applied = false;
		bool begun = false;
	};

	WorldIndex::Alive m_alive;
	std::map<Ref, Platform> m_platforms;
};

} // namespace e33::game
