#pragma once

#include "reflected.hpp"
#include "viewport_slot.hpp"

#include <e33/ue/objects.hpp>

#include <optional>
#include <string>

namespace e33::game
{

class GameAdapter;

// The persistent banner for the turn line and the waits: the game's outlined wrapping text, added to the viewport
// top-centre (at the foot's centre in a shared battle) while either stands and removed when neither does. Game thread
// only. The text is already localized (built on the overlay side from ui/text.hpp), one line each.
class WaitBanner final
{
public:
	explicit WaitBanner(GameAdapter& game) noexcept : m_game(game)
	{}

	// The text to show; empty takes the banner down.
	void set(std::string text);
	// Keeps the banner as set: made again when a map change took it off the viewport, placed at the foot in a shared
	// battle.
	void tick(bool in_battle);

private:
	[[nodiscard]] ue::UObject* make();
	[[nodiscard]] bool write(ue::UObject* widget);
	[[nodiscard]] bool call(ue::Frame* frame, ue::UObject* object);

	GameAdapter& m_game;
	Reflected m_reflected;
	std::string m_text;
	std::string m_shown; // the text the widget holds
	std::optional<ViewportVector> m_size; // the size that text wants
	std::optional<bool> m_in_battle; // which of its two places the widget stands at
	ue::Weak m_widget; // a WBP_WrappingText_C
};

} // namespace e33::game
