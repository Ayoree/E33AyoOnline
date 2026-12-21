#include "wait_banner.hpp"

#include "game_adapter.hpp"
#include "ue_access.hpp"

#include <e33/ue/frame.hpp>

#include <e33/core/text.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <utility>

namespace e33::game
{

using ue::UObject;

namespace
{

constexpr std::wstring_view text_class
	= L"/Game/UI/Widgets/CommonElements/ScalingText/WBP_WrappingText.WBP_WrappingText_C";
constexpr std::wstring_view text_style = L"/Game/UI/Resources/Styles/Text/Body/Outline/CTS_B1_Outline.CTS_B1_Outline_C";
constexpr std::wstring_view widget_library = L"/Script/UMG.WidgetBlueprintLibrary";
constexpr std::wstring_view text_library = L"/Script/Engine.KismetTextLibrary";

// Top-centre, in the viewport's DPI-scaled units. In battle at the foot's centre instead, below the battle
// wheels and between the flee and skip prompts and the party's portraits: the battle HUD's top centre holds the boss's
// health bar.
constexpr double explore_top = 90.0;
constexpr double battle_bottom = 24.0;
constexpr double banner_max_width = 900.0; // the class default, 0, leaves its size box no width
// Above the paused cinematic controls (10), whose full-screen blur would cover it; the game's menus are at 0
constexpr std::int32_t banner_z_order = 11;
constexpr std::uint8_t justify_center = 1; // ETextJustify::Center
constexpr std::uint8_t slate_hit_test_invisible = 3; // ESlateVisibility

template<typename T> std::span<const std::byte> bytes_of(const T& value)
{
	return std::as_bytes(std::span(&value, 1));
}

} // namespace

void WaitBanner::set(std::string text)
{
	m_text = std::move(text);
}

void WaitBanner::tick(bool in_battle)
{
	UObject* widget = m_widget.get();
	if (m_text.empty())
	{
		if (widget != nullptr)
		{
			(void)call(m_reflected.frame(widget, L"RemoveFromParent"), widget);
		}
		m_widget = {};
		m_shown.clear();
		m_size.reset();
		m_in_battle.reset();
		return;
	}
	// A map change takes the game's viewport widgets off with its world
	if (widget != nullptr && !m_reflected.call_bool(widget, L"IsInViewport").value_or(false))
	{
		widget = nullptr;
	}
	if (widget == nullptr)
	{
		m_widget = {};
		m_shown.clear();
		m_size.reset();
		m_in_battle.reset();
		widget = make();
		if (widget == nullptr)
		{
			return;
		}
		m_widget = ue::Weak::from(widget);
	}
	bool moved = m_in_battle != in_battle;
	if (m_shown != m_text && write(widget))
	{
		m_shown = m_text;
		// The size the text wants rather than the whole screen AddToViewport gives it
		const auto size = desired_size(m_reflected, widget);
		if (!size)
		{
			access::warn_once("notices: the wait banner's size: " + size.error());
		}
		m_size = size ? std::optional(*size) : std::nullopt;
		moved = true;
	}
	if (moved)
	{
		const ViewportPlace place
			= in_battle ? ViewportPlace{ .pivot = { 0.5, 1.0 }, .offset = { 0.0, -battle_bottom }, .size = m_size }
						: ViewportPlace{ .pivot = { 0.5, 0.0 }, .offset = { 0.0, explore_top }, .size = m_size };
		if (const auto placed = place_in_viewport(m_reflected, widget, place); !placed)
		{
			access::warn_once("notices: the wait banner's place: " + placed.error());
		}
		m_in_battle = in_battle;
	}
}

bool WaitBanner::write(UObject* widget)
{
	ue::Frame* convert = m_reflected.static_frame(text_library, L"Conv_StringToText");
	ue::Frame* set = m_reflected.frame(widget, L"Set Text");
	if (convert == nullptr || set == nullptr)
	{
		return false;
	}
	convert->set_string(L"InString", core::text::to_wide(m_text));
	const auto converted = convert->invoke_static();
	const auto made = converted ? convert->get_text(L"ReturnValue") : std::unexpected(converted.error());
	if (!made)
	{
		access::warn_once("notices: the wait banner's text: " + made.error());
		return false;
	}
	// Released after, so the cached frames keep no reference to the text
	convert->set_text(L"ReturnValue", {});
	set->set_text(L"InText", *made);
	const bool written = call(set, widget);
	set->set_text(L"InText", {});
	return written;
}

UObject* WaitBanner::make()
{
	UObject* controller = m_game.player_controller();
	UObject* klass = reinterpret_cast<UObject*>(m_reflected.load_class(std::wstring(text_class)));
	UObject* style = reinterpret_cast<UObject*>(m_reflected.load_class(std::wstring(text_style)));
	ue::Frame* create = m_reflected.static_frame(widget_library, L"Create");
	if (controller == nullptr || klass == nullptr || style == nullptr || create == nullptr)
	{
		return nullptr;
	}
	create->set<UObject*>(L"WorldContextObject", controller)
		.set<UObject*>(L"WidgetType", klass)
		.set<UObject*>(L"OwningPlayer", controller);
	if (const auto created = create->invoke_static(); !created)
	{
		access::warn_once("notices: the wait banner: " + created.error());
		return nullptr;
	}
	UObject* widget = create->get<UObject*>(L"ReturnValue").value_or(nullptr);
	ue::Frame* set_style = widget != nullptr ? m_reflected.frame(widget, L"SetStyle") : nullptr;
	ue::Frame* justify = widget != nullptr ? m_reflected.frame(widget, L"SetJustification") : nullptr;
	ue::Frame* width = widget != nullptr ? m_reflected.frame(widget, L"SetTextMaxDesiredWidth") : nullptr;
	ue::Frame* visibility = widget != nullptr ? m_reflected.frame(widget, L"SetVisibility") : nullptr;
	ue::Frame* add = widget != nullptr ? m_reflected.frame(widget, L"AddToViewport") : nullptr;
	if (set_style == nullptr || justify == nullptr || width == nullptr || visibility == nullptr || add == nullptr
		|| !call(&set_style->set<UObject*>(L"TextStyle", style), widget)
		|| !call(&justify->set<std::uint8_t>(L"Justification", justify_center), widget)
		|| !call(&width->set<double>(L"TextMaxDesiredWidth", banner_max_width), widget)
		|| !call(&visibility->set_raw(L"InVisibility", bytes_of(slate_hit_test_invisible)), widget)
		|| !call(&add->set<std::int32_t>(L"ZOrder", banner_z_order), widget))
	{
		access::warn_once("notices: the wait banner cannot be set up");
		return nullptr;
	}
	return widget;
}

bool WaitBanner::call(ue::Frame* frame, UObject* object)
{
	if (frame == nullptr)
	{
		return false;
	}
	if (const auto called = frame->invoke(object); !called)
	{
		access::warn_once("notices: the wait banner: " + called.error());
		return false;
	}
	return true;
}

} // namespace e33::game
