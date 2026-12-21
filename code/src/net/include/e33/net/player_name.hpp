#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

// Player names: what a player may call themselves. A name comes from the player and reaches every other machine, so
// each side cleans every name it gets, whoever sent it.

namespace e33::net
{

inline constexpr std::size_t max_name_chars = 20;
// Every allowed character takes at most two bytes in UTF-8.
inline constexpr std::size_t max_name_bytes = 2 * max_name_chars;

// Latin and Latin-1 letters, Cyrillic letters, digits, the space and - _ . , ( ) [ ] ! ? + = ~ `: what the
// overlay's font draws, with nothing that controls text (no control, invisible, bidi or combining characters)
// and no '#', which ImGui reads as an ID marker in labels.
[[nodiscard]] bool name_char_allowed(char32_t c) noexcept;

// Decodes strictly (invalid UTF-8 is dropped), keeps the allowed characters, turns other spaces into ' ', collapses
// and trims spaces, cuts to max_name_chars. Empty becomes "Unnamed".
[[nodiscard]] std::string clean_player_name(std::string_view text);

// `name`, or "name (2)", "name (3)", ... so that it differs from every one of `taken` (case-insensitive for
// Latin and Cyrillic), still within max_name_chars.
[[nodiscard]] std::string unique_player_name(std::string name, const std::vector<std::string>& taken);

} // namespace e33::net
