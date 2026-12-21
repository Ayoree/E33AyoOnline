#pragma once

#include <e33/ue/objects.hpp>

#include <e33/core/pe.hpp>
#include <e33/core/sig.hpp>

#include <expected>
#include <functional>
#include <span>
#include <string>

// Levels coming into a world and leaving it: streamed levels and World Partition cells pass through
// UWorld::AddToWorld and UWorld::RemoveFromWorld. The persistent level of a map does not.
namespace e33::ue::levels
{

using core::sig::make;
using core::sig::Need;

// void UWorld::AddToWorld(ULevel*, const FTransform&, bool bConsiderTimeLimit, FNetLevelVisibilityTransactionId,
// ULevelStreaming*): time-sliced, called each tick until the level is visible
inline constexpr core::sig::Signature add_to_world
	= make("ue.world_add_to_world", "48 8B C4 48 89 58 18 44 88 48 20", Need::optional);
// void UWorld::RemoveFromWorld(ULevel*, bool bAllowIncrementalRemoval, FNetLevelVisibilityTransactionId,
// ULevelStreaming*)
inline constexpr core::sig::Signature remove_from_world
	= make("ue.world_remove_from_world", "40 55 53 57 41 54 41 55 41 56 48 8D 6C 24 E8", Need::optional);

// Called on the game thread right after a level became visible in its world, and right after it stopped being.
struct Listener
{
	std::function<void(UObject* level)> shown;
	std::function<void(UObject* level)> hidden;
};

[[nodiscard]] std::expected<void, std::string> install(const core::sig::Report& report, const core::pe::Image& image);
[[nodiscard]] bool is_ready() noexcept;
// Game thread only.
void set_listener(Listener listener);

// ULevel::Actors, empty entries included, as long as the level does not change it. Game thread only.
[[nodiscard]] std::span<UObject* const> actors(const UObject* level) noexcept;
// ULevel::bIsVisible.
[[nodiscard]] bool is_visible(const UObject* level);

} // namespace e33::ue::levels
