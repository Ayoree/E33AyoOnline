#pragma once

#include "dialogue_views.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// A watched dialogue in the game's own overlay: what the watcher's overlay is to show of the watched talker's view, and
// the calls that take it there from what it shows. No UE: the dialogue adapter makes the calls.
namespace e33::game
{

// A text as the overlay is given it: the string shown here, and whether this machine's game built it
struct NativeText
{
	std::string text{};
	bool built = false;
	friend bool operator==(const NativeText&, const NativeText&) = default;
};

struct NativeDialogue
{
	net::PlayerId talker = 0;
	std::uint32_t number = 0; // the talker's dialogue
	NativeText speaker{};
	NativeText line{};
	std::vector<NativeText> choices{}; // none at a line step
	std::int32_t picked = -1;
	friend bool operator==(const NativeDialogue&, const NativeDialogue&) = default;
};

// The overlay's dialogue for the watched view (DialogueViews::watched()) while the watch is not suspended and the view
// is at a line or a choice step; none otherwise: a step of its own, an ended view, no watch.
[[nodiscard]] std::optional<NativeDialogue> native_dialogue(
	const std::optional<DialogueViews::Shown>& watched, bool suspended);

// One call on the overlay
enum class NativeStep : std::uint8_t
{
	show, // the overlay shown, its prompts hidden, its appearing played
	line, // the options made cleared, then the speaker and the line
	choices, // the options made from the choices, each disabled
	pick, // the picked option lit as a hovered one
	clear_choices, // the options made cleared
	hide, // the options made cleared, the overlay hidden, its prompts back
};

// The calls that take the overlay from showing `shown` to showing `wanted`.
[[nodiscard]] std::vector<NativeStep> native_steps(
	const std::optional<NativeDialogue>& shown, const std::optional<NativeDialogue>& wanted);

} // namespace e33::game
