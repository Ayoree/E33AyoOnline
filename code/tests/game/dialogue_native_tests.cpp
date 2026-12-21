// A watched dialogue in the game's own overlay: what it shows and the calls that take it there.
#include "dialogue_native.hpp"

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <vector>

using namespace e33::game;

namespace
{

using Step = DialogueView::Step;

DialogueViews::Shown watched_view(
	Step step, std::string line, std::vector<std::string> choices = {}, std::int32_t picked = -1)
{
	DialogueViews::Shown shown;
	shown.talker = 2;
	shown.view.number = 4;
	shown.view.step = step;
	shown.view.speaker.text = "Sophie";
	shown.view.line.text = std::move(line);
	for (std::string& choice : choices)
	{
		shown.view.choices.push_back({ .text = std::move(choice) });
	}
	shown.view.picked = picked;
	shown.built.speaker = true;
	shown.built.line = true;
	shown.built.choices.assign(shown.view.choices.size(), true);
	return shown;
}

std::optional<NativeDialogue> native(const DialogueViews::Shown& shown, bool suspended = false)
{
	return native_dialogue(shown, suspended);
}

} // namespace

TEST_CASE("the overlay shows a watched line or choice step, none while suspended, at a step of its own, an ended view "
		  "or with no watch",
	"[game][dialogue]")
{
	const auto line = native(watched_view(Step::line, "Gustave!"));
	REQUIRE(line);
	CHECK(*line
		  == NativeDialogue{ .talker = 2,
			  .number = 4,
			  .speaker = { "Sophie", true },
			  .line = { "Gustave!", true },
			  .choices = {},
			  .picked = -1 });

	DialogueViews::Shown asked = watched_view(Step::choice, "Gustave!", { "Yes", "No" }, 1);
	asked.built.line = false;
	asked.built.choices = { true };
	const auto choice = native(asked);
	REQUIRE(choice);
	CHECK(choice->line == NativeText{ "Gustave!", false });
	CHECK(choice->choices == std::vector<NativeText>{ { "Yes", true }, { "No", false } });
	CHECK(choice->picked == 1);

	CHECK_FALSE(native(watched_view(Step::line, "Gustave!"), true));
	for (const Step own : { Step::characters, Step::trading, Step::battle, Step::ended })
	{
		CHECK_FALSE(native(watched_view(own, "Gustave!")));
	}
	CHECK_FALSE(native_dialogue(std::nullopt, false));
}

TEST_CASE("the overlay's calls follow the watched dialogue from its first line to its pick and the next line",
	"[game][dialogue]")
{
	using enum NativeStep;
	const auto first = native(watched_view(Step::line, "Gustave!"));
	CHECK(native_steps(std::nullopt, first) == std::vector{ show, line });
	CHECK(native_steps(first, first).empty());

	// Its choices under it, then the pick lit
	const auto asked = native(watched_view(Step::choice, "Gustave!", { "Yes", "No" }));
	CHECK(native_steps(first, asked) == std::vector{ choices });
	const auto picked = native(watched_view(Step::choice, "Gustave!", { "Yes", "No" }, 1));
	CHECK(native_steps(asked, picked) == std::vector{ pick });

	// The next line clears them, as the talker's pick did
	const auto next = native(watched_view(Step::line, "Then go."));
	CHECK(native_steps(picked, next) == std::vector{ line });

	// A choice step with fewer choices, a pick moved and one undone make the options again
	const auto fewer = native(watched_view(Step::choice, "Gustave!", { "Yes" }));
	CHECK(native_steps(picked, fewer) == std::vector{ choices });
	const auto moved = native(watched_view(Step::choice, "Gustave!", { "Yes", "No" }, 0));
	CHECK(native_steps(picked, moved) == std::vector{ choices, pick });
	CHECK(native_steps(picked, asked) == std::vector{ choices });

	// The choices gone with the line kept
	CHECK(native_steps(asked, first) == std::vector{ clear_choices });

	// A text built here or not is another text
	DialogueViews::Shown unbuilt = watched_view(Step::line, "Gustave!");
	unbuilt.built.line = false;
	CHECK(native_steps(first, native(unbuilt)) == std::vector{ line });
	DialogueViews::Shown choice_unbuilt = watched_view(Step::choice, "Gustave!", { "Yes", "No" });
	choice_unbuilt.built.choices[1] = false;
	CHECK(native_steps(asked, native(choice_unbuilt)) == std::vector{ choices });
}

TEST_CASE(
	"a step of its own or a suspension hides the overlay, and the return draws the view whole", "[game][dialogue]")
{
	using enum NativeStep;
	const auto picked = native(watched_view(Step::choice, "Gustave!", { "Yes", "No" }, 1));
	const auto trading = native(watched_view(Step::trading, "Gustave!"));
	CHECK(native_steps(picked, trading) == std::vector{ hide });
	CHECK(native_steps(trading, trading).empty());
	CHECK(native_steps(trading, picked) == std::vector{ show, line, choices, pick });

	const auto suspended = native(watched_view(Step::choice, "Gustave!", { "Yes", "No" }, 1), true);
	CHECK(native_steps(picked, suspended) == std::vector{ hide });
	CHECK(native_steps(suspended, picked) == std::vector{ show, line, choices, pick });

	// Another talker's dialogue, or the next one of the same talker, is drawn as new
	DialogueViews::Shown other = watched_view(Step::line, "Gustave!");
	other.talker = 3;
	CHECK(native_steps(native(watched_view(Step::line, "Gustave!")), native(other)) == std::vector{ line });
	DialogueViews::Shown later = watched_view(Step::line, "Gustave!");
	later.view.number = 5;
	CHECK(native_steps(native(watched_view(Step::line, "Gustave!")), native(later)) == std::vector{ line });
}
