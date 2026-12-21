#pragma once

#include <cstdint>

// A client's game-over screen waits for the host: the rule, game-free; GameOverAdapter makes its calls on the game.
// Game thread only.
namespace e33::game
{

class GameOverWait
{
public:
	// What the screen's skipped OnFadeInFinished does
	struct FadeIn
	{
		bool skip = false; // the reserve prompt does not open
		bool begins = false;
		friend bool operator==(const FadeIn&, const FadeIn&) = default;
	};
	// What Esc or the gamepad's pause button does
	enum class Toggle : std::uint8_t
	{
		nothing,
		open, // the leave popup
		cancel, // the open popup, through its cancel button
	};

	// The screen's fade-in ended. `client_in_game`: a client whose replication is live, so its battle is the host's.
	[[nodiscard]] FadeIn fade_in_ended(bool client_in_game) noexcept;
	// Whether the screen's retry prompt is skipped: as the reserve prompt, also while a wait stands over a dropped
	// link.
	[[nodiscard]] bool skips_prompt(bool client_in_game) const noexcept;
	// The client replays the host's retry, decline or reserve: the banner's line goes for the screen's own way out. The
	// wait stands until the screen goes.
	void replayed() noexcept;
	Toggle toggle() noexcept;
	// The leave popup did not open, or went without an answer.
	void popup_gone() noexcept;
	// The leave popup's answer (EModalUIResponse: 1 accepted, 2 cancelled): true when this machine leaves the
	// session, once.
	bool answered(std::uint8_t response) noexcept;
	// This machine is no longer a client in the host's game (its "Yes", another leave, the session's end): no toggle or
	// line from then, the prompts still skipped until the screen goes with the travel to the title. True the first
	// time.
	bool left_host_game() noexcept;
	// The screen's deactivation, or its object gone; not a dropped link.
	void end() noexcept;

	// From the fade-in's end to the wait's end, a leave asked included
	[[nodiscard]] bool stands() const noexcept
	{
		return m_begun;
	}
	// A wait Esc acts on: standing, with no leave asked
	[[nodiscard]] bool waiting() const noexcept
	{
		return m_begun && !m_left;
	}
	[[nodiscard]] bool popup() const noexcept
	{
		return m_popup;
	}
	// "Waiting for the host..." on the wait banner: the coop view's flag
	[[nodiscard]] bool line() const noexcept
	{
		return waiting() && !m_popup && !m_replayed;
	}

private:
	bool m_begun = false;
	bool m_left = false;
	bool m_out = false; // out of the host's game
	bool m_replayed = false;
	bool m_popup = false;
};

} // namespace e33::game
