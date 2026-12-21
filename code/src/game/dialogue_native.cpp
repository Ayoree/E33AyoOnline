#include "dialogue_native.hpp"

namespace e33::game
{

std::optional<NativeDialogue> native_dialogue(const std::optional<DialogueViews::Shown>& watched, bool suspended)
{
	if (suspended || !watched)
	{
		return std::nullopt;
	}
	const DialogueView& view = watched->view;
	const DialogueViews::Built& built = watched->built;
	if (view.step != DialogueView::Step::line && view.step != DialogueView::Step::choice)
	{
		return std::nullopt;
	}
	NativeDialogue dialogue{ .talker = watched->talker,
		.number = view.number,
		.speaker = { view.speaker.text, built.speaker },
		.line = { view.line.text, built.line } };
	if (view.step == DialogueView::Step::choice)
	{
		for (std::size_t i = 0; i < view.choices.size(); ++i)
		{
			dialogue.choices.push_back({ view.choices[i].text, i < built.choices.size() && built.choices[i] });
		}
		dialogue.picked = view.picked;
	}
	return dialogue;
}

std::vector<NativeStep> native_steps(
	const std::optional<NativeDialogue>& shown, const std::optional<NativeDialogue>& wanted)
{
	std::vector<NativeStep> steps;
	if (!wanted)
	{
		if (shown)
		{
			steps.push_back(NativeStep::hide);
		}
		return steps;
	}
	const auto choices = [&]
	{
		if (!wanted->choices.empty())
		{
			steps.push_back(NativeStep::choices);
			if (wanted->picked >= 0)
			{
				steps.push_back(NativeStep::pick);
			}
		}
	};
	if (!shown)
	{
		steps.push_back(NativeStep::show);
	}
	if (!shown || shown->talker != wanted->talker || shown->number != wanted->number
		|| shown->speaker != wanted->speaker || shown->line != wanted->line)
	{
		steps.push_back(NativeStep::line);
		choices();
		return steps;
	}
	if (shown->choices != wanted->choices)
	{
		if (wanted->choices.empty())
		{
			steps.push_back(NativeStep::clear_choices);
		}
		choices();
		return steps;
	}
	if (shown->picked != wanted->picked)
	{
		// A pick moved or undone: the options made again
		if (shown->picked < 0)
		{
			steps.push_back(NativeStep::pick);
		}
		else
		{
			choices();
		}
	}
	return steps;
}

} // namespace e33::game
