#include "pause_menu_adapter.hpp"

#include "ue_access.hpp"

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>
#include <e33/ue/frame.hpp>
#include <e33/ue/memory.hpp>
#include <e33/ue/reflection.hpp>
#include <e33/ue/runtime.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <utility>

namespace e33::game
{

namespace
{

using access::warn_once;
using ue::UObject;

constexpr std::wstring_view menu_class = L"/Game/UI/Widgets/InGame_Menu/PauseMenu/WBP_PauseMenu.WBP_PauseMenu_C";
constexpr std::wstring_view button_class = L"/Game/UI/Widgets/CommonElements/Buttons/WBP_BaseButton.WBP_BaseButton_C";
constexpr std::wstring_view text_class
	= L"/Game/UI/Widgets/CommonElements/ScalingText/WBP_WrappingText.WBP_WrappingText_C";
// The style each opening gives the menu's own texts (CTS_B2_SmallLine) in the game's cream title colour, so the entry
// stands out; the button's hover and press change only its background
constexpr std::wstring_view entry_style
	= L"/Game/UI/Resources/Styles/Text/Body/Titles/CTS_B2_Title_SmallLine.CTS_B2_Title_SmallLine_C";
// The hidden teleport button's click: the entry's click is bound to it and taken by its pre hook
constexpr std::wstring_view click_event = L"BndEvt__WBP_PauseMenu_TeleportPlayerButton_K2Node_ComponentBoundEvent_8_"
										  L"CommonButtonBaseClicked__DelegateSignature";
constexpr std::wstring_view overlay_class = L"/Script/UMG.Overlay";
constexpr std::wstring_view widget_library = L"/Script/UMG.WidgetBlueprintLibrary";
constexpr std::wstring_view text_library = L"/Script/Engine.KismetTextLibrary";
constexpr std::wstring_view statics_library = L"/Script/Engine.GameplayStatics";

// Just above "Return to Title Screen", the rows from it moving down one
constexpr std::int32_t entry_row = 7;
constexpr std::int32_t button_width = 360;
constexpr std::int32_t button_height = 58;
constexpr double text_max_width = 285.0;
constexpr std::uint8_t justify_center = 1; // ETextJustify::Center
constexpr std::uint8_t align_center = 2; // EHorizontalAlignment and EVerticalAlignment
constexpr double wrapping_font_size = 0.9;
constexpr double mobile_font_size = 1.1;
constexpr std::uint8_t visible = 0; // ESlateVisibility
constexpr std::uint8_t collapsed = 1;

struct Margin
{
	float left = 0.0f;
	float top = 0.0f;
	float right = 0.0f;
	float bottom = 0.0f;
};
constexpr Margin content_padding{ 40.0f, 0.0f, 30.0f, 0.0f };
constexpr Margin slot_padding{ 10.0f, 10.0f, 10.0f, 10.0f };

template<typename T> std::span<const std::byte> bytes_of(const T& value)
{
	return std::as_bytes(std::span(&value, 1));
}

std::wstring hook_path(std::wstring_view function)
{
	return std::wstring(menu_class) + L":" + std::wstring(function);
}

} // namespace

PauseMenuAdapter::PauseMenuAdapter(pause_menu::Options options) : m_options(std::move(options))
{}

void PauseMenuAdapter::add_hooks()
{
	const auto add = [this](std::wstring_view function, ue::Pre pre, ue::Post post)
	{
		if (auto handle = ue::hooks::add(hook_path(function), std::move(pre), std::move(post)))
		{
			m_hooks.push_back(std::move(*handle));
		}
		else
		{
			core::log::warn("pause menu: hook {}: {}", core::text::to_utf8(function), handle.error());
		}
	};
	add(L"Construct", {},
		[this](ue::Call& call)
		{
			build(call.object());
		});
	add(L"BP_OnActivated", {},
		[this](ue::Call& call)
		{
			activated(call.object());
		});
	add(click_event,
		[this](ue::Call& call)
		{
			UObject* const* button = call.param<UObject*>(L"Button");
			UObject* entry = m_button.get();
			if (button == nullptr || entry == nullptr || *button != entry)
			{
				return;
			}
			call.skip();
			m_options.pressed();
		},
		{});
}

void PauseMenuAdapter::tick()
{
	UObject* menu = m_menu.get();
	if (menu != nullptr && m_reflected.read_bool(menu, L"bIsActive").value_or(false))
	{
		apply(m_options.entry());
	}
}

void PauseMenuAdapter::build(UObject* menu)
{
	m_menu = {};
	m_button = {};
	m_text = {};
	m_applied.reset();
	// A delegate naming a function the menu lacks stops the engine at the click
	const UObject* event = ue::reflection::find_function(ue::objects::class_of(menu), click_event);
	if (event == nullptr)
	{
		warn_once("pause menu: no " + core::text::to_utf8(click_event) + "; no entry");
		return;
	}
	UObject* neighbour = m_reflected.object_field(menu, L"ReturnToTitleScreenButton");
	UObject* grid = m_reflected.object_field(m_reflected.object_field(neighbour, L"Slot"), L"Parent");
	UObject* button = create(menu, button_class);
	UObject* text = create(menu, text_class);
	UObject* overlay = spawn(m_reflected.object_field(menu, L"WidgetTree"), overlay_class);
	UObject* content = m_reflected.object_field(button, L"ButtonContent");
	const ue::reflection::Property* clicked
		= button != nullptr ? m_reflected.field(button, L"OnButtonBaseClicked") : nullptr;
	if (grid == nullptr || !access::is_a(grid, L"GridPanel") || text == nullptr || overlay == nullptr
		|| content == nullptr || clicked == nullptr)
	{
		warn_once("pause menu: the menu's grid or the entry's widgets are missing; no entry");
		return;
	}

	// The menu's own buttons' size and look, set before the grid constructs them, as their PreConstruct reads them
	const bool styled = m_reflected.write(button, L"ContentPadding", content_padding)
						&& m_reflected.write(text, L"TextMaxDesiredWidth", text_max_width)
						&& m_reflected.write(text, L"Justification", justify_center)
						&& m_reflected.write_bool(text, L"ReduceTextSizeWhenWrapping", true)
						&& m_reflected.write(text, L"WrappingFontSizePercentage", wrapping_font_size)
						&& m_reflected.write(text, L"MobileFontSizeMultiplier", mobile_font_size)
						&& set_style(text, entry_style);
	ue::Frame* dimensions = m_reflected.frame(button, L"SetMinDimensions");
	ue::Frame* set_content = m_reflected.frame(content, L"SetContent");
	ue::Frame* add_text = m_reflected.frame(overlay, L"AddChildToOverlay");
	if (!styled || dimensions == nullptr || set_content == nullptr || add_text == nullptr)
	{
		warn_once("pause menu: the entry's widgets cannot be set; no entry");
		return;
	}
	dimensions->set<std::int32_t>(L"InMinWidth", button_width).set<std::int32_t>(L"InMinHeight", button_height);
	set_content->set<UObject*>(L"Content", overlay);
	add_text->set<UObject*>(L"Content", text);
	if (!call(dimensions, button) || !call(set_content, content) || !call(add_text, overlay))
	{
		return;
	}
	// A named slot stretches its content; the menu's own texts sit centred in an overlay's slot
	UObject* text_slot = add_text->get<UObject*>(L"ReturnValue").value_or(nullptr);
	ue::Frame* horizontal = text_slot != nullptr ? m_reflected.frame(text_slot, L"SetHorizontalAlignment") : nullptr;
	ue::Frame* vertical = text_slot != nullptr ? m_reflected.frame(text_slot, L"SetVerticalAlignment") : nullptr;
	if (horizontal == nullptr || vertical == nullptr)
	{
		warn_once("pause menu: the entry's text cannot be centred; no entry");
		return;
	}
	horizontal->set_raw(L"InHorizontalAlignment", bytes_of(align_center));
	vertical->set_raw(L"InVerticalAlignment", bytes_of(align_center));
	if (!call(horizontal, text_slot) || !call(vertical, text_slot))
	{
		return;
	}

	for (UObject* slot : m_reflected.objects_field(grid, L"Slots"))
	{
		const std::optional<std::int32_t> row = m_reflected.read<std::int32_t>(slot, L"Row");
		ue::Frame* move = row && *row >= entry_row ? m_reflected.frame(slot, L"SetRow") : nullptr;
		if (move != nullptr)
		{
			move->set<std::int32_t>(L"InRow", *row + 1);
			(void)call(move, slot);
		}
	}
	ue::Frame* add = m_reflected.frame(grid, L"AddChildToGrid");
	if (add == nullptr)
	{
		return;
	}
	add->set<UObject*>(L"Content", button).set<std::int32_t>(L"InRow", entry_row).set<std::int32_t>(L"InColumn", 0);
	if (!call(add, grid))
	{
		return;
	}
	if (UObject* slot = add->get<UObject*>(L"ReturnValue").value_or(nullptr))
	{
		if (ue::Frame* padding = m_reflected.frame(slot, L"SetPadding"))
		{
			padding->set_struct(L"InPadding", L"Margin", bytes_of(slot_padding));
			(void)call(padding, slot);
		}
	}
	if (const auto bound = ue::reflection::bind(button, *clicked, menu, event); !bound)
	{
		warn_once("pause menu: the entry's click: " + bound.error());
		if (ue::Frame* hide = m_reflected.frame(button, L"SetVisibility"))
		{
			hide->set_raw(L"InVisibility", bytes_of(collapsed));
			(void)call(hide, button);
		}
		return;
	}
	m_menu = ue::Weak::from(menu);
	m_button = ue::Weak::from(button);
	m_text = ue::Weak::from(text);
	apply(m_options.entry());
	core::log::info("pause menu: the entry is built");
}

void PauseMenuAdapter::activated(UObject* menu)
{
	UObject* button = m_button.get();
	UObject* text = m_text.get();
	if (menu == nullptr || menu != m_menu.get() || button == nullptr || text == nullptr)
	{
		return;
	}
	// As the menu does for its own buttons at each opening
	(void)set_style(text, entry_style);
	(void)call(m_reflected.frame(button, L"InstantReset"), button);
	m_applied.reset();
	apply(m_options.entry());
}

void PauseMenuAdapter::apply(const pause_menu::Entry& entry)
{
	UObject* button = m_button.get();
	UObject* text = m_text.get();
	if (button == nullptr || text == nullptr || m_applied == entry)
	{
		return;
	}
	if (!m_applied || m_applied->text != entry.text)
	{
		ue::Frame* convert = m_reflected.static_frame(text_library, L"Conv_StringToText");
		ue::Frame* set = m_reflected.frame(text, L"Set Text");
		if (convert == nullptr || set == nullptr)
		{
			return;
		}
		convert->set_string(L"InString", core::text::to_wide(entry.text));
		const auto converted = convert->invoke_static();
		const auto made = converted ? convert->get_text(L"ReturnValue") : std::unexpected(converted.error());
		if (!made)
		{
			warn_once("pause menu: the entry's text: " + made.error());
			return;
		}
		// Released after, so the cached frames keep no reference to the text
		convert->set_text(L"ReturnValue", {});
		set->set_text(L"InText", *made);
		const bool written = call(set, text);
		set->set_text(L"InText", {});
		if (!written)
		{
			return;
		}
	}
	if (!m_applied || m_applied->shown != entry.shown)
	{
		ue::Frame* show = m_reflected.frame(button, L"SetVisibility");
		if (show == nullptr)
		{
			return;
		}
		show->set_raw(L"InVisibility", bytes_of(entry.shown ? visible : collapsed));
		if (!call(show, button))
		{
			return;
		}
	}
	if (!m_applied || m_applied->enabled != entry.enabled)
	{
		ue::Frame* enable = m_reflected.frame(button, L"SetIsEnabled");
		if (enable == nullptr)
		{
			return;
		}
		enable->set<bool>(L"bInIsEnabled", entry.enabled);
		if (!call(enable, button))
		{
			return;
		}
	}
	m_applied = entry;
}

UObject* PauseMenuAdapter::create(UObject* menu, std::wstring_view klass)
{
	UObject* type = reinterpret_cast<UObject*>(m_reflected.load_class(std::wstring(klass)));
	ue::Frame* create = m_reflected.static_frame(widget_library, L"Create");
	if (type == nullptr || create == nullptr)
	{
		return nullptr;
	}
	// The menu's world, with no owning player, as the world controller makes the menu
	create->set<UObject*>(L"WorldContextObject", menu)
		.set<UObject*>(L"WidgetType", type)
		.set<UObject*>(L"OwningPlayer", nullptr);
	if (const auto created = create->invoke_static(); !created)
	{
		warn_once("pause menu: " + created.error());
		return nullptr;
	}
	return create->get<UObject*>(L"ReturnValue").value_or(nullptr);
}

UObject* PauseMenuAdapter::spawn(UObject* outer, std::wstring_view klass)
{
	UObject* type = reinterpret_cast<UObject*>(m_reflected.load_class(std::wstring(klass)));
	ue::Frame* spawn = m_reflected.static_frame(statics_library, L"SpawnObject");
	if (outer == nullptr || type == nullptr || spawn == nullptr)
	{
		return nullptr;
	}
	spawn->set<UObject*>(L"ObjectClass", type).set<UObject*>(L"Outer", outer);
	if (const auto spawned = spawn->invoke_static(); !spawned)
	{
		warn_once("pause menu: " + spawned.error());
		return nullptr;
	}
	return spawn->get<UObject*>(L"ReturnValue").value_or(nullptr);
}

bool PauseMenuAdapter::set_style(UObject* text, std::wstring_view style)
{
	UObject* klass = reinterpret_cast<UObject*>(m_reflected.load_class(std::wstring(style)));
	ue::Frame* frame = klass != nullptr ? m_reflected.frame(text, L"SetStyle") : nullptr;
	if (frame == nullptr)
	{
		return false;
	}
	frame->set<UObject*>(L"TextStyle", klass);
	return call(frame, text);
}

bool PauseMenuAdapter::call(ue::Frame* frame, UObject* object)
{
	if (frame == nullptr || object == nullptr)
	{
		return false;
	}
	if (const auto called = frame->invoke(object); !called)
	{
		warn_once("pause menu: " + called.error());
		return false;
	}
	return true;
}

namespace pause_menu
{

void install(Options options)
{
	ue::runtime::post_to_game_thread(
		[options = std::move(options)]() mutable
		{
			// Lives as long as the process: its hooks and tick are never taken away
			auto* adapter = new PauseMenuAdapter(std::move(options));
			adapter->add_hooks();
			ue::runtime::add_tick(
				[adapter]
				{
					adapter->tick();
				});
		});
}

} // namespace pause_menu

} // namespace e33::game
