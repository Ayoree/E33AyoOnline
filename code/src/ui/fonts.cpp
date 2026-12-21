#include "fonts.hpp"

#include "ui_logic.hpp"

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <imgui.h>

#include <cstdint>
#include <filesystem>
#include <vector>

namespace e33::ui::fonts
{

namespace
{
// AddFontFromFileTTF only stores the pointer; the ranges must outlive the atlas build at the next NewFrame.
std::vector<std::uint16_t> g_ranges;
bool g_cyrillic = false;
} // namespace

void build(const std::wstring& font_path, float pixel_size)
{
	ImGuiIO& io = ImGui::GetIO();
	io.Fonts->Clear();
	g_ranges = latin_cyrillic_ranges();
	const auto* ranges = reinterpret_cast<const ImWchar*>(g_ranges.data());

	bool loaded = false;
	std::error_code error;
	if (!font_path.empty() && std::filesystem::exists(font_path, error))
	{
		const std::string utf8 = core::text::to_utf8(font_path);
		loaded = io.Fonts->AddFontFromFileTTF(utf8.c_str(), pixel_size, nullptr, ranges) != nullptr;
		if (!loaded)
		{
			core::log::warn("ui: cannot load font {}, using the default", utf8);
		}
	}
	if (!loaded)
	{
		io.Fonts->AddFontDefault();
	}
	io.Fonts->Build();
	g_cyrillic = loaded;
}

bool cyrillic() noexcept
{
	return g_cyrillic;
}

} // namespace e33::ui::fonts
