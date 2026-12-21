#pragma once

#include "reflected.hpp"

#include <e33/ue/objects.hpp>

#include <expected>
#include <optional>
#include <string>

// Placing a widget the mod added to the viewport through its UUserWidget *InViewport setters. Game thread only.
namespace e33::game
{

// An FVector2D: a share of the screen or of the widget, or a length in the viewport's DPI-scaled units.
struct ViewportVector
{
	double x = 0.0;
	double y = 0.0;
};

struct ViewportPlace
{
	// The widget's point at this share of its size stands at the same share of the screen, moved by `offset`.
	ViewportVector pivot;
	ViewportVector offset;
	std::optional<ViewportVector> size; // none: the size AddToViewport gave it
};

// The size the widget's content wants, after a layout pass.
[[nodiscard]] std::expected<ViewportVector, std::string> desired_size(Reflected& reflected, ue::UObject* widget);

// Writes the whole place. SetPositionInViewport and SetDesiredSizeInViewport each anchor the widget at the screen's
// top left corner, so it is anchored last.
[[nodiscard]] std::expected<void, std::string> place_in_viewport(
	Reflected& reflected, ue::UObject* widget, const ViewportPlace& place);

} // namespace e33::game
