#pragma once

#include "reflected.hpp"
#include "viewport_slot.hpp"

#include <e33/game/coop.hpp>
#include <e33/ue/objects.hpp>

#include <optional>
#include <string>
#include <vector>

namespace e33::game
{

class GameAdapter;

// The other players' dialogues at the foot of the screen: one game subtitle line (WBP_SubtitleLine_CS_C, the header
// above the body, its own blurred background) per dialogue, made by the mod, added to the viewport where the game's own
// subtitles stand and stacked upward, the first on top. Game thread only.
class DialogueSubtitles final
{
public:
	explicit DialogueSubtitles(GameAdapter& game) noexcept : m_game(game)
	{}

	// The lines to show, top to bottom; empty takes them down.
	void set(std::vector<DialogueSubtitle> subtitles);
	// Keeps the lines as set: each made again when a map change took it off the viewport, the stack placed again when a
	// line's text changed.
	void tick();

private:
	struct Shown
	{
		ue::Weak widget; // a WBP_SubtitleLine_CS_C
		DialogueSubtitle text; // what it holds
		std::optional<ViewportVector> size; // the size that text wants
	};

	[[nodiscard]] ue::UObject* make();
	[[nodiscard]] bool write(ue::UObject* widget, const DialogueSubtitle& subtitle);
	[[nodiscard]] bool set_text(ue::UObject* text_widget, const std::string& text);
	void remove(ue::UObject* widget);
	[[nodiscard]] bool call(ue::Frame* frame, ue::UObject* object);

	GameAdapter& m_game;
	Reflected m_reflected;
	std::vector<DialogueSubtitle> m_subtitles;
	std::vector<Shown> m_shown;
};

} // namespace e33::game
