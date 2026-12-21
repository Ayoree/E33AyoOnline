// A client's game-over screen waits for the host.
#include "game_over.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace e33::game;
using Toggle = GameOverWait::Toggle;
using FadeIn = GameOverWait::FadeIn;

TEST_CASE("a client in the host's game waits at its screen's fade-in end, the host and a client out of it never",
	"[game][game_over]")
{
	GameOverWait wait;
	// The host's screen, or one out of the host's game: the prompts open and nothing waits
	CHECK(wait.fade_in_ended(false) == FadeIn{});
	CHECK_FALSE(wait.skips_prompt(false));
	CHECK_FALSE(wait.stands());
	CHECK_FALSE(wait.line());
	CHECK(wait.toggle() == Toggle::nothing);

	// A client's: both prompts skipped, the wait begun once
	CHECK(wait.skips_prompt(true));
	CHECK(wait.fade_in_ended(true) == FadeIn{ .skip = true, .begins = true });
	CHECK(wait.fade_in_ended(true) == FadeIn{ .skip = true, .begins = false });
	CHECK(wait.waiting());
	CHECK(wait.line());

	// A dropped link stops the replication, not the wait: its retry prompt is still skipped
	CHECK(wait.skips_prompt(false));
	CHECK(wait.fade_in_ended(false) == FadeIn{ .skip = true, .begins = false });
	CHECK(wait.waiting());
	CHECK(wait.line());

	// The screen goes: the next screen's prompts are the game's again
	wait.end();
	CHECK_FALSE(wait.stands());
	CHECK_FALSE(wait.skips_prompt(false));
	CHECK(wait.toggle() == Toggle::nothing);
}

TEST_CASE("the wait's banner line goes at the host's choice replayed, the wait standing", "[game][game_over]")
{
	GameOverWait wait;
	REQUIRE(wait.fade_in_ended(true).begins);
	CHECK(wait.line());

	// The host's retry, decline or reserve replayed here: the screen's own way out carries no line
	wait.replayed();
	CHECK_FALSE(wait.line());
	CHECK(wait.waiting());
	CHECK(wait.toggle() == Toggle::open);
	CHECK_FALSE(wait.answered(2));
	CHECK_FALSE(wait.line());

	// The next screen's wait shows it again
	wait.end();
	REQUIRE(wait.fade_in_ended(true).begins);
	CHECK(wait.line());
}

TEST_CASE("a toggle only opens the leave popup and cancels it; Yes leaves once, No waits on", "[game][game_over]")
{
	GameOverWait wait;
	REQUIRE(wait.fade_in_ended(true).begins);

	// Esc never leaves by itself: it opens the popup
	CHECK(wait.toggle() == Toggle::open);
	CHECK(wait.popup());
	CHECK(wait.waiting());
	CHECK_FALSE(wait.line());
	CHECK(wait.toggle() == Toggle::cancel);
	// Still open until its answer comes
	CHECK(wait.popup());
	CHECK_FALSE(wait.answered(2));
	CHECK_FALSE(wait.popup());
	CHECK(wait.waiting());
	CHECK(wait.line());

	// A popup that did not open, or went without an answer
	CHECK(wait.toggle() == Toggle::open);
	wait.popup_gone();
	CHECK(wait.line());

	// "No" with the mouse: the screen waits on; then "Yes"
	CHECK(wait.toggle() == Toggle::open);
	CHECK_FALSE(wait.answered(2));
	CHECK(wait.waiting());
	CHECK(wait.line());
	CHECK(wait.toggle() == Toggle::open);
	CHECK(wait.answered(1));
	CHECK_FALSE(wait.popup());
	// On its way out: no other popup, no line, no second leave, the prompts still skipped
	CHECK_FALSE(wait.waiting());
	CHECK_FALSE(wait.line());
	CHECK(wait.toggle() == Toggle::nothing);
	CHECK_FALSE(wait.answered(1));
	CHECK(wait.stands());
	CHECK(wait.skips_prompt(false));

	// A toggle after the wait's end does nothing
	wait.end();
	CHECK(wait.toggle() == Toggle::nothing);
	CHECK_FALSE(wait.popup());
}

TEST_CASE("out of the host's game the screen takes no toggle and opens no prompt until it goes", "[game][game_over]")
{
	GameOverWait wait;
	REQUIRE(wait.fade_in_ended(true).begins);
	CHECK(wait.toggle() == Toggle::open);

	// Left through the "Co-op" window, or the session ended, with the popup open
	CHECK(wait.left_host_game());
	CHECK_FALSE(wait.left_host_game());
	CHECK_FALSE(wait.waiting());
	CHECK(wait.toggle() == Toggle::nothing);
	CHECK_FALSE(wait.answered(1));
	CHECK_FALSE(wait.line());
	// The travel to the title takes a while: the retry prompt stays skipped
	CHECK(wait.stands());
	CHECK(wait.skips_prompt(false));
	CHECK(wait.fade_in_ended(false) == FadeIn{ .skip = true, .begins = false });
	wait.end();
	CHECK_FALSE(wait.skips_prompt(false));

	// After its own "Yes", once too
	REQUIRE(wait.fade_in_ended(true).begins);
	CHECK(wait.toggle() == Toggle::open);
	CHECK(wait.answered(1));
	CHECK(wait.left_host_game());
	CHECK_FALSE(wait.left_host_game());
	CHECK(wait.skips_prompt(false));
}

TEST_CASE("the wait ends with an open popup", "[game][game_over]")
{
	GameOverWait wait;
	REQUIRE(wait.fade_in_ended(true).begins);
	CHECK(wait.toggle() == Toggle::open);
	// The popup is the screen's child: it closes with it, unanswered
	wait.end();
	CHECK_FALSE(wait.popup());
	CHECK_FALSE(wait.waiting());
	CHECK_FALSE(wait.answered(1));
}
