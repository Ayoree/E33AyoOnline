#pragma once

#include "cinematics.hpp"
#include "game_adapter.hpp"
#include "reflected.hpp"

#include <e33/ue/hooks.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The cinematics' game side: the cinematic system's hooks, which read a TriggerCinematic call (its identity, the
// lighting game action around it, its parameters encoded) and hand it to the subsystem; a copy started from another
// machine's parameters, the start held at the barrier called, the pause, the skip and the photo mode pressed, and a
// copy's lighting step made; a copy waits for this player's grapple and takes it off a climb or a rope. Game thread
// only.
namespace e33::game
{

class CinematicsAdapter final : public CinematicGame
{
public:
	using AddHook = std::function<void(std::wstring_view path, ue::Pre pre, ue::Post post)>;

	explicit CinematicsAdapter(GameAdapter& game);

	void attach(Cinematics& cinematics) noexcept
	{
		m_cinematics = &cinematics;
	}
	// Whether another player's sleep's fade is held here (Transitions::holds_shown_fade): its gameplay pause does not
	// keep a copy from starting, as the cinematic system lets that fade go before it plays.
	void set_shown_fade(std::function<bool()> held)
	{
		m_shown_fade = std::move(held);
	}
	void add_hooks(const AddHook& add);

	[[nodiscard]] bool free() override;
	[[nodiscard]] bool start_copy(std::span<const std::byte> parameters, bool lighting) override;
	void leave_out_game_action() override;
	void release_start(CinematicStart start) override;
	void make_lighting(std::string_view scenario) override;
	[[nodiscard]] bool paused() override;
	[[nodiscard]] bool in_photo_mode() override;
	void press_pause() override;
	void press_skip() override;
	void exit_photo_mode() override;

private:
	// S_TriggerCinematicVariables as TriggerCinematic takes it, checked once.
	struct Layout
	{
		ue::reflection::Property parameters; // TriggerCinematicVariableStruct
		std::uint32_t sequence = 0; // Cinematic_LevelSequence_SequenceToPlay, a soft reference
		std::uint32_t id = 0; // Cinematic_LevelSequence_ID
		std::uint32_t media_source = 0; // Cinematic_Media_MediaSource
		std::uint32_t game_action = 0; // PostCinematicParameters.GameActionToExecute, from the struct's start
		std::uint32_t game_action_size = 0;
		// What a copy leaves out, by their full names
		std::wstring media_texture_name;
		std::wstring game_action_name;
	};

	// The layout from TriggerCinematic's UFunction; null when it does not match (warned once).
	[[nodiscard]] const Layout* layout(ue::UObject* function);
	[[nodiscard]] ue::UObject* system();
	// This machine's player on a grapple: a copy's start waits for its end.
	[[nodiscard]] bool grappling();
	// The level's main lighting actor (BP_LighingScenarioMain_DONOTTOUCH_C); null for none.
	[[nodiscard]] ue::UObject* main_lighting(ue::UObject* context);
	// The lighting scenario reference a soft path names, resolved as the game action resolves its own; null for none.
	[[nodiscard]] ue::UObject* resolve_scenario(std::string_view path);
	// A lighting game action's ScenarioReferenceOnEnd as ue::values writes a soft reference; empty when unset.
	[[nodiscard]] std::string scenario_of(ue::UObject* action);
	[[nodiscard]] CinematicPlay play_of(const Layout& at, const std::byte* parameters, bool encode);
	void triggered(ue::Call& call);
	void call(ue::UObject* object, std::wstring_view function);

	GameAdapter& m_game;
	Cinematics* m_cinematics = nullptr;
	std::function<bool()> m_shown_fade;
	Reflected m_reflected;
	std::optional<Layout> m_layout;
	bool m_layout_failed = false;
	std::vector<std::string> m_lighting; // the lighting game actions running, innermost last: their scenarios
	std::vector<bool> m_paused_before; // PauseCinematic calls in progress
	bool m_copying = false; // inside start_copy's TriggerCinematic
	ue::Weak m_kept_scenario; // a copy's lighting scenario at its start
};

} // namespace e33::game
