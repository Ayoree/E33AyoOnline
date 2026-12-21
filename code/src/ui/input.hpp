#pragma once

namespace e33::ui::input
{

// Subclasses the window. Called on the first present, when the HWND is known.
void install(void* hwnd);

// Keeps the software cursor shown while the overlay is open, and leaves the system cursor to the game while it is
// closed. Called each frame between the Win32 backend's NewFrame and ImGui::NewFrame.
void new_frame();

// Restores the window procedure.
void shutdown();

} // namespace e33::ui::input
