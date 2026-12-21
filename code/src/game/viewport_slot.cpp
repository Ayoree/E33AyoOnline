#include "viewport_slot.hpp"

#include <e33/ue/frame.hpp>

#include <e33/core/text.hpp>

#include <cstddef>
#include <cstring>
#include <span>
#include <string_view>

namespace e33::game
{

using ue::UObject;

namespace
{

struct Anchors
{
	ViewportVector minimum;
	ViewportVector maximum;
};

template<typename T> std::span<const std::byte> bytes_of(const T& value)
{
	return std::as_bytes(std::span(&value, 1));
}

std::expected<void, std::string> call(
	Reflected& reflected, UObject* widget, std::wstring_view function, const auto& set)
{
	ue::Frame* frame = reflected.frame(widget, function);
	if (frame == nullptr)
	{
		return std::unexpected("no " + core::text::to_utf8(function));
	}
	set(*frame);
	return frame->invoke(widget);
}

} // namespace

std::expected<ViewportVector, std::string> desired_size(Reflected& reflected, UObject* widget)
{
	if (const auto laid = call(reflected, widget, L"ForceLayoutPrepass", [](ue::Frame&) {}); !laid)
	{
		return std::unexpected(laid.error());
	}
	ue::Frame* size = reflected.frame(widget, L"GetDesiredSize");
	if (size == nullptr)
	{
		return std::unexpected("no GetDesiredSize");
	}
	if (const auto called = size->invoke(widget); !called)
	{
		return std::unexpected(called.error());
	}
	const auto bytes = size->get_struct(L"ReturnValue", L"Vector2D");
	if (!bytes)
	{
		return std::unexpected(bytes.error());
	}
	if (bytes->size() != sizeof(ViewportVector))
	{
		return std::unexpected("GetDesiredSize returns no FVector2D of doubles");
	}
	ViewportVector out;
	std::memcpy(&out, bytes->data(), sizeof(out));
	return out;
}

std::expected<void, std::string> place_in_viewport(Reflected& reflected, UObject* widget, const ViewportPlace& place)
{
	auto placed = call(reflected, widget, L"SetAlignmentInViewport",
		[&](ue::Frame& frame)
		{
			frame.set_struct(L"Alignment", L"Vector2D", bytes_of(place.pivot));
		});
	if (placed)
	{
		placed = call(reflected, widget, L"SetPositionInViewport",
			[&](ue::Frame& frame)
			{
				frame.set_struct(L"Position", L"Vector2D", bytes_of(place.offset)).set<bool>(L"bRemoveDPIScale", false);
			});
	}
	if (placed && place.size)
	{
		placed = call(reflected, widget, L"SetDesiredSizeInViewport",
			[&](ue::Frame& frame)
			{
				frame.set_struct(L"Size", L"Vector2D", bytes_of(*place.size));
			});
	}
	if (placed)
	{
		placed = call(reflected, widget, L"SetAnchorsInViewport",
			[&](ue::Frame& frame)
			{
				frame.set_struct(L"Anchors", L"Anchors", bytes_of(Anchors{ place.pivot, place.pivot }));
			});
	}
	return placed;
}

} // namespace e33::game
