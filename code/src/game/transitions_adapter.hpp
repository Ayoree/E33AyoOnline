#pragma once

#include "avatar_adapter.hpp"
#include "flow.hpp"
#include "game_adapter.hpp"
#include "reflected.hpp"
#include "transitions.hpp"

#include <e33/ue/hooks.hpp>
#include <e33/ue/reflection.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The transitions' game side: this machine's map, the GameInstance's return points read and written, the host's free
// state, and the library's map change called with the GameInstance as its world context. Game thread only.
namespace e33::game
{

class TransitionsAdapter final : public TransitionGame
{
public:
	// What a library map change asks for, as text.
	struct Asked
	{
		std::string level;
		std::string tag;
	};

	// Refused on a client: New Game Plus at the rest point menu's first confirmation, which would change
	// its game alone.
	static constexpr std::wstring_view new_game_plus_hook
		= L"/Game/UI/Widgets/HUD_Exploration/WBP_SavePointMenu.WBP_SavePointMenu_C:ConfirmStartNewGamePlus";

	// The campfire's choice "Go to sleep." starts with its sleep sound, the class's one SpawnSound2D.
	static constexpr std::wstring_view sleep_sound_hook = L"/Script/Engine.GameplayStatics:SpawnSound2D";

	TransitionsAdapter(GameAdapter& game, AvatarAdapter& avatars, const HostFlow& host);

	// The level and spawn point tag of a ChangeMapByName or ChangeMapByAssetName call; nullopt when they cannot be
	// read.
	[[nodiscard]] static std::optional<Asked> asked(const ue::Call& call, MapCall kind);
	// A sleep_sound_hook call is the campfire's sleep: the campfire's dialogue called it.
	[[nodiscard]] static bool is_sleep(const ue::Call& call);

	[[nodiscard]] std::uint64_t map() override;
	[[nodiscard]] std::optional<ReturnPoints> return_points() override;
	[[nodiscard]] TransitionWait wait() override;
	[[nodiscard]] bool in_game(net::PlayerId player) override;
	[[nodiscard]] bool traveling() override;
	bool set_return_points(const ReturnPoints& points) override;
	void change_map(MapCall call, std::string_view level, std::string_view tag) override;
	void let_go() override;
	bool show_sleep() override;
	[[nodiscard]] bool holding() override;

	// What the last wait() read of busy(), for the dev window.
	[[nodiscard]] Busy last_busy() const noexcept
	{
		return m_busy;
	}

private:
	// Where the four return points are in the GameInstance, checked by reflection once.
	struct Layout
	{
		std::uint32_t tag = 0; // ReturnSpawnPointTag: a gameplay tag, its name alone
		std::uint32_t world_map = 0; // LastWorldMapTransform
		std::uint32_t after_camp = 0; // LevelDestinationNameAfterCamp
		std::uint32_t manor_level = 0; // PreviousManorDoorInfo's door level and its spawn point tag
		std::uint32_t manor_tag = 0;
	};

	// The game flow transition system's TransitionState.IsHoldManually, checked by reflection once.
	struct HoldFlag
	{
		std::uint32_t offset = 0; // in the system
		std::uint8_t mask = 0;
	};

	[[nodiscard]] const Layout* layout(const ue::UObject* instance);
	[[nodiscard]] std::optional<HoldFlag> hold_flag(const ue::UObject* system);
	// The game mode's BP_GameFlowTransitionSystem_C, or nullptr.
	[[nodiscard]] ue::UObject* transition_system();
	[[nodiscard]] bool held(const ue::UObject* system);
	// The sleep's S_GameFlowTransitionRequest, laid out by reflection once.
	[[nodiscard]] const std::vector<std::byte>* sleep_request();
	void play_sleep_sound();

	GameAdapter& m_game;
	AvatarAdapter& m_avatars;
	const HostFlow& m_host;
	Reflected m_reflected;
	std::optional<Layout> m_layout;
	bool m_layout_failed = false;
	std::optional<HoldFlag> m_hold_flag;
	bool m_hold_flag_failed = false;
	std::optional<std::vector<std::byte>> m_sleep_request;
	bool m_sleep_request_failed = false;
	Busy m_busy = Busy::none;
};

} // namespace e33::game
