#include <e33/net/player_name.hpp>

#include <algorithm>
#include <format>
#include <optional>

namespace e33::net
{

namespace
{

// One code point at `i`, advancing past it; nullopt for an invalid sequence (overlong, a surrogate, past U+10FFFF,
// truncated), advancing one byte.
std::optional<char32_t> decode(std::string_view text, std::size_t& i) noexcept
{
	const auto first = static_cast<unsigned char>(text[i]);
	if (first < 0x80)
	{
		++i;
		return first;
	}
	std::size_t length = 0;
	char32_t c = 0;
	char32_t smallest = 0;
	if ((first & 0xE0) == 0xC0)
	{
		length = 2;
		c = first & 0x1F;
		smallest = 0x80;
	}
	else if ((first & 0xF0) == 0xE0)
	{
		length = 3;
		c = first & 0x0F;
		smallest = 0x800;
	}
	else if ((first & 0xF8) == 0xF0)
	{
		length = 4;
		c = first & 0x07;
		smallest = 0x10000;
	}
	else
	{
		++i;
		return std::nullopt;
	}
	if (text.size() - i < length)
	{
		++i;
		return std::nullopt;
	}
	for (std::size_t k = 1; k < length; ++k)
	{
		const auto next = static_cast<unsigned char>(text[i + k]);
		if ((next & 0xC0) != 0x80)
		{
			++i;
			return std::nullopt;
		}
		c = (c << 6) | (next & 0x3F);
	}
	if (c < smallest || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF))
	{
		++i;
		return std::nullopt;
	}
	i += length;
	return c;
}

std::u32string code_points(std::string_view text)
{
	std::u32string out;
	for (std::size_t i = 0; i < text.size();)
	{
		if (const auto c = decode(text, i))
		{
			out.push_back(*c);
		}
	}
	return out;
}

std::string utf8(std::u32string_view text)
{
	std::string out;
	for (const char32_t c : text)
	{
		if (c < 0x80)
		{
			out.push_back(static_cast<char>(c));
		}
		else if (c < 0x800)
		{
			out.push_back(static_cast<char>(0xC0 | (c >> 6)));
			out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
		}
		else if (c < 0x10000)
		{
			out.push_back(static_cast<char>(0xE0 | (c >> 12)));
			out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
		}
		else
		{
			out.push_back(static_cast<char>(0xF0 | (c >> 18)));
			out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
			out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
		}
	}
	return out;
}

bool is_space(char32_t c) noexcept
{
	return c == 0x20 || c == 0x09 || c == 0xA0 || (c >= 0x2000 && c <= 0x200A) || c == 0x202F || c == 0x205F
		   || c == 0x3000;
}

// Lower case for the letters names may hold, enough to tell "Host" from "host".
char32_t fold(char32_t c) noexcept
{
	if ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x410 && c <= 0x42F))
	{
		return c + 0x20;
	}
	if (c >= 0x400 && c <= 0x40F)
	{
		return c + 0x50;
	}
	return c;
}

std::u32string folded(std::string_view text)
{
	std::u32string out = code_points(text);
	std::ranges::transform(out, out.begin(), fold);
	return out;
}

} // namespace

bool name_char_allowed(char32_t c) noexcept
{
	if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ')
	{
		return true;
	}
	switch (c)
	{
		case '-':
		case '_':
		case '.':
		case ',':
		case '(':
		case ')':
		case '[':
		case ']':
		case '!':
		case '?':
		case '+':
		case '=':
		case '~':
		case '`':
			return true;
		default:
			break;
	}
	if (c >= 0xC0 && c <= 0xFF)
	{
		return c != 0xD7 && c != 0xF7; // the multiplication and division signs
	}
	// Cyrillic and Cyrillic Supplement letters, without the thousands sign and the combining marks U+0482-U+0489
	return (c >= 0x400 && c <= 0x481) || (c >= 0x48A && c <= 0x52F);
}

std::string clean_player_name(std::string_view text)
{
	std::u32string kept;
	bool space = false;
	for (std::size_t i = 0; i < text.size() && kept.size() < max_name_chars;)
	{
		const auto c = decode(text, i);
		if (!c)
		{
			continue;
		}
		if (is_space(*c))
		{
			space = !kept.empty();
			continue;
		}
		if (!name_char_allowed(*c))
		{
			continue;
		}
		if (space)
		{
			if (kept.size() + 2 > max_name_chars)
			{
				break; // no room for the space and a character after it
			}
			kept.push_back(U' ');
			space = false;
		}
		kept.push_back(*c);
	}
	return kept.empty() ? std::string("Unnamed") : utf8(kept);
}

std::string unique_player_name(std::string name, const std::vector<std::string>& taken)
{
	const auto is_taken = [&](std::string_view candidate)
	{
		const std::u32string key = folded(candidate);
		return std::ranges::any_of(taken,
			[&](const std::string& other)
			{
				return folded(other) == key;
			});
	};
	if (!is_taken(name))
	{
		return name;
	}
	const std::u32string base = code_points(name);
	for (std::size_t n = 2;; ++n)
	{
		const std::string suffix = std::format(" ({})", n);
		std::u32string cut = base.substr(0, max_name_chars - std::min(suffix.size(), max_name_chars));
		while (!cut.empty() && cut.back() == U' ')
		{
			cut.pop_back();
		}
		std::string candidate = utf8(cut) + suffix;
		if (!is_taken(candidate))
		{
			return candidate;
		}
	}
}

} // namespace e33::net
