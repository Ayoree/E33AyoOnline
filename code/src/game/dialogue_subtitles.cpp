#include "dialogue_subtitles.hpp"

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

constexpr std::wstring_view line_class = L"/Game/UI/Widgets/Subtitles/WBP_SubtitleLine_CS.WBP_SubtitleLine_CS_C";
constexpr std::wstring_view widget_library = L"/Script/UMG.WidgetBlueprintLibrary";
constexpr std::wstring_view text_library = L"/Script/Engine.KismetTextLibrary";

// In the viewport's DPI-scaled units: the game's own subtitles stand 90 above the screen's foot (WBP_Subtitles)
constexpr double foot_offset = 90.0;
constexpr double line_gap = 8.0;
// The line's rich text wraps nowhere by default, so a long line would cross the screen
constexpr float wrap_at = 900.0f;
constexpr std::int32_t line_z_order = 10;
constexpr std::uint8_t justify_center = 1; // ETextJustify::Center
constexpr std::uint8_t slate_hit_test_invisible = 3; // ESlateVisibility

template<typename T> std::span<const std::byte> bytes_of(const T& value)
{
	return std::as_bytes(std::span(&value, 1));
}

} // namespace

void DialogueSubtitles::set(std::vector<DialogueSubtitle> subtitles)
{
	m_subtitles = std::move(subtitles);
}

void DialogueSubtitles::tick()
{
	bool moved = false;
	while (m_shown.size() > m_subtitles.size())
	{
		remove(m_shown.back().widget.get());
		m_shown.pop_back();
		moved = true;
	}
	m_shown.resize(m_subtitles.size());
	for (std::size_t i = 0; i < m_subtitles.size(); ++i)
	{
		Shown& shown = m_shown[i];
		UObject* widget = shown.widget.get();
		// A map change takes the game's viewport widgets off with its world
		if (widget != nullptr && !m_reflected.call_bool(widget, L"IsInViewport").value_or(false))
		{
			widget = nullptr;
		}
		if (widget == nullptr)
		{
			shown = {};
			widget = make();
			if (widget == nullptr)
			{
				return;
			}
			shown.widget = ue::Weak::from(widget);
			moved = true;
		}
		if (shown.text == m_subtitles[i])
		{
			continue;
		}
		if (!write(widget, m_subtitles[i]))
		{
			return;
		}
		shown.text = m_subtitles[i];
		// The size the text wants rather than the whole screen AddToViewport gives it
		const auto size = desired_size(m_reflected, widget);
		if (!size)
		{
			access::warn_once("notices: a dialogue subtitle's size: " + size.error());
		}
		shown.size = size ? std::optional(*size) : std::nullopt;
		moved = true;
	}
	if (!moved)
	{
		return;
	}
	double bottom = foot_offset;
	for (auto shown = m_shown.rbegin(); shown != m_shown.rend(); ++shown)
	{
		if (UObject* widget = shown->widget.get())
		{
			const ViewportPlace place{ .pivot = { 0.5, 1.0 }, .offset = { 0.0, -bottom }, .size = shown->size };
			if (const auto placed = place_in_viewport(m_reflected, widget, place); !placed)
			{
				access::warn_once("notices: a dialogue subtitle's place: " + placed.error());
			}
			bottom += (shown->size ? shown->size->y : 0.0) + line_gap;
		}
	}
}

UObject* DialogueSubtitles::make()
{
	UObject* controller = m_game.player_controller();
	UObject* klass = reinterpret_cast<UObject*>(m_reflected.load_class(std::wstring(line_class)));
	ue::Frame* create = m_reflected.static_frame(widget_library, L"Create");
	if (controller == nullptr || klass == nullptr || create == nullptr)
	{
		return nullptr;
	}
	create->set<UObject*>(L"WorldContextObject", controller)
		.set<UObject*>(L"WidgetType", klass)
		.set<UObject*>(L"OwningPlayer", controller);
	if (const auto created = create->invoke_static(); !created)
	{
		access::warn_once("notices: a dialogue subtitle: " + created.error());
		return nullptr;
	}
	UObject* widget = create->get<UObject*>(L"ReturnValue").value_or(nullptr);
	UObject* main = widget != nullptr ? m_reflected.object_field(widget, L"MainSubtitleText") : nullptr;
	ue::Frame* justify = main != nullptr ? m_reflected.frame(main, L"SetJustification") : nullptr;
	ue::Frame* visibility = widget != nullptr ? m_reflected.frame(widget, L"SetVisibility") : nullptr;
	ue::Frame* add = widget != nullptr ? m_reflected.frame(widget, L"AddToViewport") : nullptr;
	// The wrap width has no setter; written before AddToViewport builds the text, which reads it then
	if (main == nullptr || justify == nullptr || visibility == nullptr || add == nullptr
		|| !m_reflected.write<float>(main, L"WrapTextAt", wrap_at)
		|| !call(&justify->set<std::uint8_t>(L"InJustification", justify_center), main)
		|| !call(&visibility->set_raw(L"InVisibility", bytes_of(slate_hit_test_invisible)), widget)
		|| !call(&add->set<std::int32_t>(L"ZOrder", line_z_order), widget))
	{
		access::warn_once("notices: a dialogue subtitle cannot be set up");
		return nullptr;
	}
	return widget;
}

bool DialogueSubtitles::write(UObject* widget, const DialogueSubtitle& subtitle)
{
	UObject* speaker = m_reflected.object_field(widget, L"SpeakerSubtitleText");
	UObject* main = m_reflected.object_field(widget, L"MainSubtitleText");
	return speaker != nullptr && main != nullptr && set_text(speaker, subtitle.header) && set_text(main, subtitle.body);
}

bool DialogueSubtitles::set_text(UObject* text_widget, const std::string& text)
{
	ue::Frame* convert = m_reflected.static_frame(text_library, L"Conv_StringToText");
	ue::Frame* set = m_reflected.frame(text_widget, L"SetText");
	if (convert == nullptr || set == nullptr)
	{
		return false;
	}
	convert->set_string(L"InString", core::text::to_wide(text));
	const auto converted = convert->invoke_static();
	const auto made = converted ? convert->get_text(L"ReturnValue") : std::unexpected(converted.error());
	if (!made)
	{
		access::warn_once("notices: a dialogue subtitle's text: " + made.error());
		return false;
	}
	// Released after, so the cached frames keep no reference to the text
	convert->set_text(L"ReturnValue", {});
	set->set_text(L"InText", *made);
	const bool written = call(set, text_widget);
	set->set_text(L"InText", {});
	return written;
}

void DialogueSubtitles::remove(UObject* widget)
{
	if (widget != nullptr)
	{
		(void)call(m_reflected.frame(widget, L"RemoveFromParent"), widget);
	}
}

bool DialogueSubtitles::call(ue::Frame* frame, UObject* object)
{
	if (frame == nullptr)
	{
		return false;
	}
	if (const auto called = frame->invoke(object); !called)
	{
		access::warn_once("notices: a dialogue subtitle: " + called.error());
		return false;
	}
	return true;
}

} // namespace e33::game
