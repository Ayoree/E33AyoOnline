#include "notice_toasts.hpp"

#include "game_adapter.hpp"
#include "ue_access.hpp"

#include <e33/core/text.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>

namespace e33::game
{

using ue::UObject;

namespace
{

constexpr std::wstring_view container_class = L"/Game/UI/Widgets/CommonElements/ToastNotification/"
											  L"WBP_ToastCardFullscreenContainer.WBP_ToastCardFullscreenContainer_C";
constexpr std::wstring_view widget_library = L"/Script/UMG.WidgetBlueprintLibrary";
constexpr std::wstring_view text_library = L"/Script/Engine.KismetTextLibrary";
constexpr std::wstring_view system_library = L"/Script/Engine.KismetSystemLibrary";

// The card fades in for 0.25 s and out for 0.75 s around this hold (its class default is 0.5 s, made for a word or
// two); about the 5 s a transient notice stands in ui_logic, so a repeat within it finds the first card still up
constexpr double card_hold_s = 4.0;
constexpr double card_gap = 8.0;
constexpr std::int32_t container_z_order = 0; // as the game's helper adds it

// EToastNotificationTheme: 0 Invalid (a transparent text), 1 Neutral, 2 Success, 3 Failure
[[nodiscard]] std::uint8_t theme_byte(ToastKind kind) noexcept
{
	switch (kind)
	{
		case ToastKind::warning:
			return 3;
		case ToastKind::news:
			break;
	}
	return 1;
}

struct Vector2
{
	double x = 0.0;
	double y = 0.0;
};

template<typename T> std::span<const std::byte> bytes_of(const T& value)
{
	return std::as_bytes(std::span(&value, 1));
}

} // namespace

void NoticeToasts::show(ToastKind kind, const std::string& text)
{
	UObject* const widget = m_reflected.object_field(m_game.world_controller(), L"ExplorationHUDWidget");
	if (widget == nullptr || m_game.player_controller() == nullptr)
	{
		access::warn_once("notices: no world or exploration HUD for a toast");
		return;
	}
	tick();
	UObject* const container = make(kind, text);
	UObject* const card = container != nullptr ? m_reflected.object_field(container, L"WBP_ToastCard") : nullptr;
	if (card == nullptr)
	{
		return;
	}
	// Read when its fade-in ends, so written now
	(void)m_reflected.write<double>(card, L"Duration", card_hold_s);
	ue::Frame* snap = m_reflected.frame(container, L"SnapOnWidget");
	if (snap == nullptr || !call(&snap->set<UObject*>(L"Widget", widget), container))
	{
		return;
	}
	snap->set<UObject*>(L"Widget", nullptr);

	double offset = 0.0;
	for (const Card& shown : m_cards)
	{
		offset = std::max(offset, shown.bottom + card_gap);
	}
	if (offset > 0.0)
	{
		stack(card, offset);
	}
	m_cards.push_back({ ue::Weak::from(container), ue::Weak::from(card), offset + height(card) });
}

void NoticeToasts::tick()
{
	std::erase_if(m_cards,
		[&](const Card& shown)
		{
			UObject* const container = shown.container.get();
			UObject* const card = shown.card.get();
			// The card takes itself out of its container when it has faded; a map change takes the container off
			const bool faded = card == nullptr || container == nullptr
							   || m_reflected.object_field(card, L"Slot") == nullptr
							   || !m_reflected.call_bool(container, L"IsInViewport").value_or(false);
			if (faded && container != nullptr)
			{
				(void)call(m_reflected.frame(container, L"RemoveFromParent"), container);
			}
			return faded;
		});
}

UObject* NoticeToasts::make(ToastKind kind, const std::string& text)
{
	UObject* controller = m_game.player_controller();
	UObject* klass = reinterpret_cast<UObject*>(m_reflected.load_class(std::wstring(container_class)));
	ue::Frame* create = m_reflected.static_frame(widget_library, L"Create");
	ue::Frame* convert = m_reflected.static_frame(text_library, L"Conv_StringToText");
	ue::Frame* set_text = m_reflected.static_frame(system_library, L"SetTextPropertyByName");
	const auto text_name = m_reflected.name(L"Text");
	if (controller == nullptr || klass == nullptr || create == nullptr || convert == nullptr || set_text == nullptr
		|| !text_name)
	{
		return nullptr;
	}
	create->set<UObject*>(L"WorldContextObject", controller)
		.set<UObject*>(L"WidgetType", klass)
		.set<UObject*>(L"OwningPlayer", controller);
	if (const auto created = create->invoke_static(); !created)
	{
		access::warn_once("notices: a toast: " + created.error());
		return nullptr;
	}
	UObject* const container = create->get<UObject*>(L"ReturnValue").value_or(nullptr);
	if (container == nullptr)
	{
		return nullptr;
	}

	convert->set_string(L"InString", core::text::to_wide(text));
	const auto converted = convert->invoke_static();
	auto made = converted ? convert->get_text(L"ReturnValue") : std::unexpected(converted.error());
	// Released after the call, so the cached frames keep no reference to the text
	convert->set_text(L"ReturnValue", {});
	if (!made)
	{
		access::warn_once("notices: a toast's text: " + made.error());
		return nullptr;
	}
	// The card takes both from its container's construct, which AddToViewport runs
	set_text->set<UObject*>(L"Object", container).set<ue::FName>(L"PropertyName", *text_name).set_text(L"Value", *made);
	const auto written = set_text->invoke_static();
	set_text->set<UObject*>(L"Object", nullptr).set_text(L"Value", {});
	ue::Frame* add = m_reflected.frame(container, L"AddToViewport");
	if (!written || !m_reflected.write<std::uint8_t>(container, L"Theme", theme_byte(kind)) || add == nullptr
		|| !call(&add->set<std::int32_t>(L"ZOrder", container_z_order), container))
	{
		access::warn_once("notices: a toast cannot be set up");
		return nullptr;
	}
	return container;
}

void NoticeToasts::stack(UObject* card, double offset)
{
	UObject* slot = m_reflected.object_field(card, L"Slot"); // a CanvasPanelSlot, SnapOnWidget's place in it
	ue::Frame* get = slot != nullptr ? m_reflected.frame(slot, L"GetPosition") : nullptr;
	ue::Frame* set = slot != nullptr ? m_reflected.frame(slot, L"SetPosition") : nullptr;
	if (get == nullptr || set == nullptr || !call(get, slot))
	{
		return;
	}
	const auto bytes = get->get_struct(L"ReturnValue", L"Vector2D");
	if (!bytes || bytes->size() != sizeof(Vector2))
	{
		return;
	}
	Vector2 position;
	std::memcpy(&position, bytes->data(), sizeof(position));
	position.y += offset;
	(void)call(&set->set_struct(L"InPosition", L"Vector2D", bytes_of(position)), slot);
}

double NoticeToasts::height(UObject* card)
{
	(void)call(m_reflected.frame(card, L"ForceLayoutPrepass"), card);
	ue::Frame* size = m_reflected.frame(card, L"GetDesiredSize");
	if (size == nullptr || !call(size, card))
	{
		return 0.0;
	}
	const auto bytes = size->get_struct(L"ReturnValue", L"Vector2D");
	if (!bytes || bytes->size() != sizeof(Vector2))
	{
		return 0.0;
	}
	Vector2 desired;
	std::memcpy(&desired, bytes->data(), sizeof(desired));
	return desired.y;
}

bool NoticeToasts::call(ue::Frame* frame, UObject* object)
{
	if (frame == nullptr)
	{
		return false;
	}
	if (const auto called = frame->invoke(object); !called)
	{
		access::warn_once("notices: a toast: " + called.error());
		return false;
	}
	return true;
}

} // namespace e33::game
