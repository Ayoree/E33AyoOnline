#pragma once

#include "game_over.hpp"
#include "reflected.hpp"

#include <e33/game/coop.hpp>
#include <e33/ue/hooks.hpp>
#include <e33/ue/memory.hpp>
#include <e33/ue/objects.hpp>

#include <functional>
#include <optional>
#include <string>
#include <string_view>

// A client's game-over screen waits for the host on the real game: the screen's prompts skipped, the leave popup made
// of the game's own modal. The battle adapter owns it, beside its other hooks on the screen. Game thread only.
namespace e33::game
{

class GameOverAdapter
{
public:
	using AddHook = std::function<void(std::wstring_view path, ue::Pre pre, ue::Post post)>;
	struct Callbacks
	{
		// A client whose replication is live: its battles are the host's
		std::function<bool()> client_in_game;
		// A client in the host's game, its link up or down
		std::function<bool()> in_host_game;
		std::function<GameOverTexts()> texts;
		std::function<void()> leave;
	};

	explicit GameOverAdapter(Callbacks callbacks);

	void add_hooks(const AddHook& add);
	void tick();
	// The client replays the host's retry, decline or reserve.
	void replaying();
	// The screen's BP_OnDeactivated.
	void deactivated(ue::UObject* screen);
	// Esc or the gamepad's pause button.
	void toggle();
	[[nodiscard]] const GameOverWait& wait() const noexcept
	{
		return m_wait;
	}

private:
	void fade_in_ended(ue::Call& call);
	void open_popup();
	void cancel_popup();
	void end(std::string_view why);
	[[nodiscard]] std::optional<ue::Text> to_text(const std::string& text);
	// Calls the object's function with `text` as its text parameter.
	bool call_text(
		ue::UObject* object, std::wstring_view function, std::wstring_view parameter, const std::string& text);
	bool call(ue::Frame* frame, ue::UObject* object);

	Callbacks m_callbacks;
	Reflected m_reflected;
	GameOverWait m_wait;
	ue::Weak m_screen;
	ue::Weak m_popup;
};

} // namespace e33::game
