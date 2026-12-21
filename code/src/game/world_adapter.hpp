#pragma once

#include "game_adapter.hpp"
#include "registry.hpp"
#include "story_flags.hpp"

#include <e33/ue/objects.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// Level registration and story flags. Game thread only.
namespace e33::game
{

class WorldAdapter final : public FlagGame
{
public:
	WorldAdapter(GameAdapter& game, Registry& registry);

	// Starts following the levels; the world already loaded is entered now.
	void start();
	// A map change finished: a world without streamed levels is entered here.
	void map_ready();

	// The placed actors as their levels come and go, for an adapter that follows some of them: a level shown again
	// gives its whole list anew.
	struct PlacedListener
	{
		std::function<void(std::uint64_t level, const std::vector<Registry::Actor>& actors)> shown;
		std::function<void(std::uint64_t level)> hidden;
		std::function<void()> world_changed;
	};
	void set_placed_listener(PlacedListener listener);

	// The GUID of a UNamedID; nullopt for something else.
	[[nodiscard]] static std::optional<Guid> guid_of(const ue::UObject* named_id);
	// The GameInstance's ShouldDispatchModifications: false while a save's flags are loaded.
	[[nodiscard]] std::optional<bool> dispatching();

	[[nodiscard]] std::optional<bool> value(const Guid& flag) override;
	bool write(const Guid& flag, bool value) override;
	// The flag asset's name, or the GUID in hex.
	[[nodiscard]] std::string name(const Guid& flag);

private:
	void shown(ue::UObject* level);
	void hidden(ue::UObject* level);
	// A level of another world than the one known: every level goes, the new world's persistent level comes.
	void enter_world_of(ue::UObject* level);
	void walk(ue::UObject* level);
	[[nodiscard]] ue::UObject* named_id(const Guid& flag);

	GameAdapter& m_game;
	Registry& m_registry;
	ue::Weak m_world;
	bool m_off = false;
	PlacedListener m_listener;
};

} // namespace e33::game
