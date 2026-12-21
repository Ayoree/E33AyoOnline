#pragma once

#include <e33/ue/fname.hpp>
#include <e33/ue/objects.hpp>

#include <expected>
#include <string>

// Making actors and objects the way the game makes its companions: GameplayStatics' deferred spawn and SpawnObject,
// all reflected. Game thread only.
namespace e33::ue::spawn
{

// Where an actor starts: a location and a yaw, upright, unscaled.
struct Placement
{
	double x = 0;
	double y = 0;
	double z = 0;
	double yaw = 0; // degrees
};

// BeginDeferredActorSpawnFromClass: the actor exists, its construction and begin play wait for finish(). Adjusts its
// place to avoid collisions but always spawns, and takes its root's default scale.
[[nodiscard]] std::expected<UObject*, std::string> begin(
	UObject* world_context, UObject* actor_class, const Placement&);
// FinishSpawningActor: construction scripts and begin play.
[[nodiscard]] std::expected<UObject*, std::string> finish(UObject* actor, const Placement& placement);
// GameplayStatics::SpawnObject: a UObject of `object_class` inside `outer`.
[[nodiscard]] std::expected<UObject*, std::string> object(UObject* object_class, UObject* outer);
// K2_AttachToComponent, snapped to the socket in location, rotation and scale.
[[nodiscard]] std::expected<void, std::string> attach(UObject* actor, UObject* component, FName socket);
// K2_DestroyActor.
void destroy(UObject* actor);

} // namespace e33::ue::spawn
