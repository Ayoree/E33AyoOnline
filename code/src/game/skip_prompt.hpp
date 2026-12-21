#pragma once

#include "reflected.hpp"

#include <e33/ue/memory.hpp>
#include <e33/ue/objects.hpp>

#include <string>

namespace e33::game
{

class GameAdapter;

// A shared cutscene's skip vote on the game's own skip prompt: the paused cinematic controls'
// `WBP_GM_PromptGeneric_Skip` labelled with the vote's count while it stands, given its own label back after. Game
// thread only. The text is already localized (built on the overlay side from ui/text.hpp).
class SkipPrompt final
{
public:
	explicit SkipPrompt(GameAdapter& game) noexcept : m_game(game)
	{}

	// The label to show; empty gives the prompt its own.
	void set(std::string text);
	// Keeps the label of the current controls' prompt as set.
	void tick();

private:
	[[nodiscard]] ue::UObject* prompt();
	[[nodiscard]] bool label(ue::UObject* prompt, const ue::Text& text);

	GameAdapter& m_game;
	Reflected m_reflected;
	std::string m_text;
	std::string m_shown; // the label the prompt holds, empty for its own
	ue::Weak m_prompt; // the prompt that holds it
};

} // namespace e33::game
