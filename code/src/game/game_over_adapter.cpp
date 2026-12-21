#include "game_over_adapter.hpp"

#include "ue_access.hpp"

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>
#include <e33/ue/frame.hpp>

#include <cstdint>
#include <utility>

namespace e33::game
{

namespace
{

using access::warn_once;
using ue::UObject;

constexpr std::wstring_view screen_functions
	= L"/Game/UI/Widgets/HUD_Battle/SubWidget/WBP_jRPG_GameOverScreen.WBP_jRPG_GameOverScreen_C:";
constexpr std::wstring_view popup_functions = L"/Game/UI/Widgets/InGame_Menu/Modal/WBP_ModalPopup.WBP_ModalPopup_C:";
constexpr std::wstring_view popup_cancel_click = L"BndEvt__WBP_ModalPopup_CancelButton_K2Node_ComponentBoundEvent_3_"
												 L"CommonButtonBaseClicked__DelegateSignature";
constexpr std::wstring_view controller_functions
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_Controller_World.BP_jRPG_Controller_World_C:";
constexpr std::wstring_view pause_input = L"InpActEvt_IA_UI_Menu_Pause_K2Node_EnhancedInputActionEvent_7";
constexpr std::wstring_view ui_helpers = L"/Game/UI/FL_UIHelpers.FL_UIHelpers_C";
constexpr std::wstring_view text_library = L"/Script/Engine.KismetTextLibrary";
constexpr std::uint8_t confirm_and_cancel = 2; // E_ModalStandardButton

std::wstring path(std::wstring_view functions, std::wstring_view function)
{
	return std::wstring(functions) + std::wstring(function);
}

} // namespace

GameOverAdapter::GameOverAdapter(Callbacks callbacks) : m_callbacks(std::move(callbacks))
{}

void GameOverAdapter::add_hooks(const AddHook& add)
{
	add(path(screen_functions, L"OnFadeInFinished"),
		[this](ue::Call& call)
		{
			fade_in_ended(call);
		},
		{});
	add(path(screen_functions, L"PromptBattleRetry"),
		[this](ue::Call& call)
		{
			if (m_wait.skips_prompt(m_callbacks.client_in_game()))
			{
				call.skip();
			}
		},
		{});
	add(path(popup_functions, L"NotifyUserResponse"),
		[this](ue::Call& call)
		{
			UObject* popup = m_popup.get();
			if (popup == nullptr || call.object() != popup)
			{
				return;
			}
			const std::uint8_t* response = call.param<std::uint8_t>(L"InUserResponse");
			m_popup = {};
			if (m_wait.answered(response != nullptr ? *response : 0))
			{
				core::log::info("game over: this client leaves the session from its screen");
				m_callbacks.leave();
			}
		},
		{});
	// A gamepad's pause button: Escape never reaches the game while the wait stands (the overlay takes it)
	add(path(controller_functions, pause_input),
		[this](ue::Call& call)
		{
			if (m_wait.waiting())
			{
				call.skip();
				core::log::info("game over: the pause input");
				toggle();
			}
		},
		{});
}

void GameOverAdapter::tick()
{
	if (!m_wait.stands())
	{
		return;
	}
	if (m_screen.get() == nullptr)
	{
		end("its screen is gone");
		return;
	}
	if (!m_callbacks.in_host_game() && m_wait.left_host_game())
	{
		core::log::info("game over: this game left the host's; its screen keeps no prompt until it goes");
	}
	if (m_wait.popup())
	{
		UObject* popup = m_popup.get();
		if (popup == nullptr || !m_reflected.read_bool(popup, L"bIsActive").value_or(false))
		{
			m_popup = {};
			m_wait.popup_gone();
		}
	}
}

void GameOverAdapter::replaying()
{
	m_wait.replayed();
}

void GameOverAdapter::deactivated(UObject* screen)
{
	if (m_wait.stands() && screen == m_screen.get())
	{
		end("its screen closed");
	}
}

void GameOverAdapter::toggle()
{
	switch (m_wait.toggle())
	{
		case GameOverWait::Toggle::nothing:
			return;
		case GameOverWait::Toggle::open:
			open_popup();
			return;
		case GameOverWait::Toggle::cancel:
			cancel_popup();
			return;
	}
}

void GameOverAdapter::fade_in_ended(ue::Call& call)
{
	UObject* screen = call.object();
	if (m_wait.stands() && screen != m_screen.get())
	{
		end("another game-over screen shows");
	}
	const GameOverWait::FadeIn fade = m_wait.fade_in_ended(m_callbacks.client_in_game());
	if (fade.skip)
	{
		call.skip();
	}
	if (fade.begins)
	{
		m_screen = ue::Weak::from(screen);
		core::log::info("game over: this client's screen waits for the host");
	}
}

void GameOverAdapter::open_popup()
{
	UObject* screen = m_screen.get();
	const GameOverTexts texts = m_callbacks.texts();
	ue::Frame* create = screen != nullptr && m_reflected.load_class(std::wstring(ui_helpers)) != nullptr
							? m_reflected.static_frame(ui_helpers, L"CreateModalWindow")
							: nullptr;
	std::optional<ue::Text> title = create != nullptr ? to_text(texts.question) : std::nullopt;
	if (!title)
	{
		m_wait.popup_gone();
		return;
	}
	// The popup's own parent: it closes with the screen
	create->set_text(L"PromptTitle", *title)
		.set_text(L"PromptMessage", {})
		.set<std::uint8_t>(L"ResponseButtonType", confirm_and_cancel)
		.set<bool>(L"IsHoldConfirm", false)
		.set<UObject*>(L"ParentActivatableWidget", screen)
		.set<UObject*>(L"__WorldContext", screen);
	const auto created = create->invoke_static();
	create->set_text(L"PromptTitle", {});
	UObject* popup = created ? create->get<UObject*>(L"OutputPin").value_or(nullptr) : nullptr;
	if (popup == nullptr)
	{
		warn_once("game over: the leave popup: " + (created ? std::string("none made") : created.error()));
		m_wait.popup_gone();
		return;
	}
	m_popup = ue::Weak::from(popup);
	// Its buttons got the game's own words as it was added; the cancel's text block has no setter of the popup's
	(void)call_text(popup, L"SetCustomConfirmText", L"InConfirmText", texts.yes);
	(void)call_text(m_reflected.object_field(popup, L"CancelTextBlock"), L"Set Text", L"InText", texts.no);
	core::log::info("game over: the leave popup opens");
}

void GameOverAdapter::cancel_popup()
{
	UObject* popup = m_popup.get();
	UObject* button = m_reflected.object_field(popup, L"CancelButton");
	ue::Frame* click = button != nullptr ? m_reflected.frame(popup, popup_cancel_click) : nullptr;
	// Its cancel sound, its answer 2 and its deactivation, as a click on it
	if (click == nullptr || !call(&click->set<UObject*>(L"Button", button), popup))
	{
		m_popup = {};
		m_wait.popup_gone();
	}
}

void GameOverAdapter::end(std::string_view why)
{
	core::log::info("game over: the wait ends: {}", why);
	m_wait.end();
	m_screen = {};
	m_popup = {};
}

std::optional<ue::Text> GameOverAdapter::to_text(const std::string& text)
{
	ue::Frame* convert = m_reflected.static_frame(text_library, L"Conv_StringToText");
	if (convert == nullptr)
	{
		return std::nullopt;
	}
	convert->set_string(L"InString", core::text::to_wide(text));
	const auto converted = convert->invoke_static();
	auto made = converted ? convert->get_text(L"ReturnValue") : std::unexpected(converted.error());
	// Released, so the cached frame keeps no reference to the text
	convert->set_text(L"ReturnValue", {});
	if (!made)
	{
		warn_once("game over: a text: " + made.error());
		return std::nullopt;
	}
	return std::move(*made);
}

bool GameOverAdapter::call_text(
	UObject* object, std::wstring_view function, std::wstring_view parameter, const std::string& text)
{
	ue::Frame* frame = object != nullptr ? m_reflected.frame(object, function) : nullptr;
	std::optional<ue::Text> made = frame != nullptr ? to_text(text) : std::nullopt;
	if (!made)
	{
		return false;
	}
	frame->set_text(parameter, *made);
	const bool called = call(frame, object);
	frame->set_text(parameter, {});
	return called;
}

bool GameOverAdapter::call(ue::Frame* frame, UObject* object)
{
	if (frame == nullptr || object == nullptr)
	{
		return false;
	}
	if (const auto called = frame->invoke(object); !called)
	{
		warn_once("game over: " + called.error());
		return false;
	}
	return true;
}

} // namespace e33::game
