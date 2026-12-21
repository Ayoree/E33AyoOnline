#pragma once

#include "flow.hpp"
#include "reflected.hpp"

#include <e33/ue/objects.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

// The flows' Game on the real game: the GameInstance, its save manager, the world controller.
// Game thread only, except the save filter.
namespace e33::game
{

inline constexpr std::size_t transform_size = 0x60;
// An FTransform's bytes as a Place, and a Place written into them.
[[nodiscard]] Place place_of(std::span<const std::byte, transform_size> transform);
void write_place(std::span<std::byte, transform_size> transform, const Place& place);

class GameAdapter final : public Game
{
public:
	[[nodiscard]] Busy busy() override;
	void set_paused(bool paused) override;
	[[nodiscard]] std::expected<std::vector<std::byte>, std::string> snapshot() override;
	[[nodiscard]] std::optional<gvas::Header> own_header() override;
	void set_isolation(bool on) override;
	[[nodiscard]] LoadResult load(
		std::span<const std::byte> gvas, const std::optional<Destination>& travel, const Kept& kept) override;
	[[nodiscard]] std::optional<Place> place() override;
	[[nodiscard]] std::optional<bool> riding() override;
	void go_to_title() override;
	[[nodiscard]] bool settled_at_title() override;
	void reload_slot_list() override;

	// True while the adapter itself calls SetGamePaused.
	[[nodiscard]] bool pausing_itself() const noexcept
	{
		return m_own_pause_call;
	}
	// The game called SetGamePaused: while the host holds its pause, a resume by the game is undone and a pause by
	// the game is left to the game.
	void game_paused_or_resumed();

	// Writes and deletes the filter kept off the disk since the start. Any thread.
	[[nodiscard]] static std::uint64_t kept_out() noexcept;
	// Installs the filter on the save-game system. Once.
	static void install_filter() noexcept;

	[[nodiscard]] ue::UObject* game_instance();
	// The host: the map change the game is about to start (GI.LevelDestinationAssetName, GI.SpawnPointTag).
	[[nodiscard]] std::optional<Destination> destination();
	[[nodiscard]] ue::UObject* player_controller();
	// The player controller when it is a world one (BP_jRPG_Controller_World_C): not at the title screen.
	[[nodiscard]] ue::UObject* world_controller();
	// The engine's pause: the Esc menu's, or the host's own while players join.
	[[nodiscard]] bool game_paused();
	// The world's effective time dilation (SetGlobalTimeDilation's, which an engage lowers for a moment, times a level
	// sequence's slow motion); 1 without a world.
	[[nodiscard]] float time_dilation();
	// The world controller's gameplay pause (IsGameplayPaused), which the rest point menu, the world map's map view
	// and a reading cube hold without the engine's pause or busy().
	[[nodiscard]] bool gameplay_paused();
	// The game menu, the pause menu, the rest point's menu or photo mode open.
	[[nodiscard]] bool menu_open();
	// The game's UI holds the input: the world controller's bShowMouseCursor, which every SetInputModeUI writes (a
	// dialogue, a merchant, a document, the world map's map, ...).
	[[nodiscard]] bool ui_input();
	// The world controller's pause menu or game menu closes, as the game closes them for itself; false when it was not
	// open or the call failed.
	bool close_pause_menu();
	bool close_game_menu();
	// The tutorial system's own "tutorials option changed" broadcast, so the conditions bound to it read the option
	// again.
	void tutorials_changed();
	// The current level's DT_LevelData row through the custom library's GetCurrentLevelData, with `world_context` in
	// its world; nullopt when the call fails or the level has no row.
	[[nodiscard]] std::optional<Level> level(ue::UObject* world_context);
	// An FText's display string in the game's language.
	[[nodiscard]] std::optional<std::string> text(const ue::TextHeader& text)
	{
		return m_reflected.text(text);
	}

private:
	[[nodiscard]] ue::UObject* save_manager();
	void pause_game(bool paused);
	// Closes the Esc menu, the game menu and the focus-loss pause, and lets the world run: a paused world never
	// finishes a map change.
	void resume_game();

	Reflected m_reflected;
	// LevelType's and DisplayName's offsets in GetCurrentLevelData's FLevelDataEntry, found once
	std::optional<std::uint32_t> m_level_type;
	std::optional<std::uint32_t> m_level_name;
	ue::Weak m_game_instance;
	std::optional<gvas::Header> m_own_header;
	bool m_holding_pause = false;
	bool m_game_holds_pause = false; // the game had paused itself (its Esc menu, a tutorial card) during our hold
	bool m_own_pause_call = false;
};

} // namespace e33::game
