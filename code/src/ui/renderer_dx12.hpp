#pragma once

#include <expected>
#include <string>

namespace e33::ui::renderer
{

// Reads the throwaway-object vtables and installs inline hooks on Present, the factory's swapchain makers (each
// swapchain's command queue) and ExecuteCommandLists (the first direct queue, for a swapchain they did not see made).
// ImGui starts on the first intercepted Present.
[[nodiscard]] std::expected<void, std::string> install();

// Makes the detours inert and restores the window procedure. The inline hooks stay installed but pass through.
void shutdown();

// The window procedure calls this on WM_DPICHANGED; the renderer rebuilds the font atlas on the next frame.
void set_pending_dpi(unsigned dpi);
// The fonts and the style rebuilt at the next frame for the window's DPI, as a DPI change does.
void rebuild_fonts();

} // namespace e33::ui::renderer
