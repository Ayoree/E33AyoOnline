#include "input.hpp"

#include "internal.hpp"
#include "renderer_dx12.hpp"
#include "ui_logic.hpp"

#include <e33/core/log.hpp>
#include <e33/net/session.hpp>

#include <windows.h>

#include <imgui.h>
#include <imgui_impl_win32.h>

#include <chrono>

// The backend intentionally hides this behind a '#if 0' to avoid pulling <windows.h>; forward declare it here.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

namespace e33::ui::input
{

namespace
{

WNDPROC g_original_wndproc = nullptr;
HWND g_hwnd = nullptr;

LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
	if (ImGui::GetCurrentContext() != nullptr)
	{
		// Before ImGui sees the key: a Space or Enter taken as the menu key would also press the focused button
		if (const internal::Capturing capturing = internal::capturing();
			key_pressed(msg, lparam) && capturing != internal::Capturing::none)
		{
			const int key = physical_key(wparam, lparam);
			const Choices choices = internal::choices();
			const bool menu = capturing == internal::Capturing::menu_key;
			switch (capture_key(key, menu ? choices.accept_key : choices.menu_key))
			{
				case Captured::taken:
					if (menu)
					{
						internal::set_menu_key(key);
					}
					else
					{
						internal::set_accept_key(key);
					}
					internal::set_capturing(internal::Capturing::none);
					return 0;
				case Captured::cancel:
					internal::set_capturing(internal::Capturing::none);
					return 0;
				case Captured::other:
					return 0;
				case Captured::refused:
					break;
			}
		}

		bool want_keyboard = false;
		bool typing = false;
		{
			const std::scoped_lock lock(internal::imgui_lock());
			ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam);
			want_keyboard = ImGui::GetIO().WantCaptureKeyboard;
			typing = ImGui::GetIO().WantTextInput;
		}

		if (game::Coop* coop = internal::providers().coop;
			coop != nullptr && (msg == WM_KEYDOWN || msg == WM_KEYUP) && wparam == VK_ESCAPE)
		{
			const auto view = coop->view();
			switch (
				game_over_escape(msg, wparam, lparam, view != nullptr && view->game_over_waiting, internal::visible()))
			{
				case GameOverEscape::toggle:
					coop->toggle_game_over_popup();
					return 0;
				case GameOverEscape::swallow:
					return 0;
				case GameOverEscape::pass:
					break;
			}
		}
		if (key_pressed(msg, lparam) && menu_key_toggles(internal::visible(), typing))
		{
			const int key = physical_key(wparam, lparam);
			const Choices choices = internal::choices();
			if (key == choices.menu_key)
			{
				internal::set_visible(!internal::visible());
				return 0;
			}
			if (net::Session* session = internal::providers().session;
				key == choices.accept_key && key != 0 && session != nullptr)
			{
				const auto view = session->view();
				if (const net::JoinRequestView* request = accept_key_request(*view, session->max_players()))
				{
					core::log::info("ui: the accept key accepted '{}'", request->name);
					session->accept(request->id);
					return 0;
				}
			}
		}
		if (msg == WM_DPICHANGED)
		{
			renderer::set_pending_dpi(HIWORD(wparam));
		}
		// The game is closing: say goodbye now, or the other players only notice after the 10 s timeout.
		if (msg == WM_DESTROY && internal::providers().session != nullptr)
		{
			internal::providers().session->leave_and_wait(std::chrono::milliseconds(100));
		}

		if (msg == WM_INPUT)
		{
			RAWINPUTHEADER header{};
			UINT size = sizeof(header);
			if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_HEADER, &header, &size, sizeof(header))
					== sizeof(header)
				&& should_swallow_raw(header.dwType, internal::visible()))
			{
				// Kept from the game; the system still frees the input's buffer
				return DefWindowProcW(hwnd, msg, wparam, lparam);
			}
		}
		else if (should_swallow(msg, internal::visible(), want_keyboard))
		{
			return 0;
		}
	}
	return CallWindowProcW(g_original_wndproc, hwnd, msg, wparam, lparam);
}

} // namespace

void install(void* hwnd)
{
	g_hwnd = static_cast<HWND>(hwnd);
	g_original_wndproc
		= reinterpret_cast<WNDPROC>(SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&wndproc)));
}

void new_frame()
{
	ImGuiIO& io = ImGui::GetIO();
	const bool visible = internal::visible();
	io.MouseDrawCursor = visible;
	// Closed, the system cursor is the game's: the backend would put its arrow up at every WM_SETCURSOR
	if (visible)
	{
		io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
	}
	else
	{
		io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
	}
}

void shutdown()
{
	if (g_original_wndproc != nullptr && g_hwnd != nullptr)
	{
		if (reinterpret_cast<WNDPROC>(GetWindowLongPtrW(g_hwnd, GWLP_WNDPROC)) == &wndproc)
		{
			SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_original_wndproc));
		}
		else
		{
			core::log::warn("ui: the window procedure was replaced by someone else, leaving it in place");
		}
	}
}

} // namespace e33::ui::input
