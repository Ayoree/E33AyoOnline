#pragma once

#include <string>

namespace e33::ui::fonts
{

// Rebuilds the font atlas at the given pixel size from the font at font_path, or the default font if the file is
// missing or fails to load. The glyph ranges are kept alive until the next build.
void build(const std::wstring& font_path, float pixel_size);

// Whether the last build loaded the font file, taken to have Cyrillic; the default font has none. Render thread.
[[nodiscard]] bool cyrillic() noexcept;

} // namespace e33::ui::fonts
