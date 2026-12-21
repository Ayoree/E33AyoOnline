#pragma once

#include <e33/ui/overlay.hpp>

#include <mutex>

namespace e33::ui::internal
{

// The overlay's shared, process-wide state. Set once by overlay::install.
[[nodiscard]] const Config& config() noexcept;
[[nodiscard]] const Providers& providers() noexcept;

// The overlay's visibility, toggled by the menu key. Read from the render thread and the window procedure. Hiding it
// ends a key's capture: armed with the menu hidden, it would take a key pressed in play.
[[nodiscard]] bool visible() noexcept;
void set_visible(bool value) noexcept;

// The player's choices in force, set by the "Settings" header and the key's capture, read by the window procedure and
// the frame; kept by the mod once a frame sees them changed.
[[nodiscard]] Choices choices() noexcept;
void set_language(Language language) noexcept;
// The fonts and the style are rebuilt at the next frame.
void set_size(double size) noexcept;
void set_menu_key(int key) noexcept;
void set_accept_key(int key) noexcept;
void set_rich_presence(bool on) noexcept;
// Which key the window procedure's next key press is offered as (`ui_logic::capture_key`), one at a time.
enum class Capturing : std::uint8_t
{
	none,
	menu_key,
	accept_key,
};
void set_capturing(Capturing value) noexcept;
[[nodiscard]] Capturing capturing() noexcept;
// The "Co-op" window's port field, kept for ui::host_port.
void set_host_port(std::uint16_t port) noexcept;
// Whether ui::show_menu asked for the "Co-op" window in front since the last call.
[[nodiscard]] bool take_session_focus() noexcept;
// Whether the game's language (ui::set_game_language) is Russian.
[[nodiscard]] bool game_russian() noexcept;

// ImGui's context is not thread-safe: the window procedure (the game thread) holds this while it feeds ImGui, the
// renderer (the render thread) while it builds a frame. Recursive: ImGui's handler re-enters the window procedure
// (ReleaseCapture sends WM_CAPTURECHANGED at once).
[[nodiscard]] std::recursive_mutex& imgui_lock() noexcept;

// Defined in overlay.cpp, called by the renderer across the module:
// - on_first_present: after the ImGui context exists, initialize the Win32 backend and input for this window;
// - configure_fonts: (re)build the font atlas and style for the given window DPI;
// - build_ui: between ImGui::NewFrame and ImGui::Render, draw the overlay's windows.
void on_first_present(void* hwnd);
void configure_fonts(unsigned dpi);
void build_ui();

} // namespace e33::ui::internal
