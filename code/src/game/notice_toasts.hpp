#pragma once

#include "reflected.hpp"

#include <e33/game/coop.hpp>
#include <e33/ue/objects.hpp>

#include <string>
#include <vector>

namespace e33::game
{

class GameAdapter;

// Raises the game's own toast for a transient in-play notice: the overlay no longer draws joins, rests and the like in
// ImGui; this shows them through the game's toast card, the steps of
// `FL_ToastNotificationHelpers_C:ShowToastNotificationOnWidget` taken here so the card can be held for reading and
// stacked under one still showing. Game thread only. The text is already localized (built on the overlay side from
// ui/text.hpp).
class NoticeToasts final
{
public:
	explicit NoticeToasts(GameAdapter& game) noexcept : m_game(game)
	{}

	// Shows one toast now, on the game thread. A missing world or HUD widget drops it (warned once).
	void show(ToastKind kind, const std::string& text);
	// Takes down the containers of the cards that have faded, so the next card stands at the top again.
	void tick();

private:
	struct Card
	{
		ue::Weak container; // a WBP_ToastCardFullscreenContainer_C of the mod's
		ue::Weak card; // its WBP_ToastCard_C
		double bottom = 0.0; // its foot below the point the cards snap to, in the container's units
	};

	[[nodiscard]] ue::UObject* make(ToastKind kind, const std::string& text);
	void stack(ue::UObject* card, double offset);
	[[nodiscard]] double height(ue::UObject* card);
	[[nodiscard]] bool call(ue::Frame* frame, ue::UObject* object);

	GameAdapter& m_game;
	Reflected m_reflected;
	std::vector<Card> m_cards;
};

} // namespace e33::game
