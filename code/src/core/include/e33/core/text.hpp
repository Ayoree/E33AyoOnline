#pragma once

#include <concepts>
#include <filesystem>
#include <string>
#include <string_view>

namespace e33::core::text
{

// The log, the config and the messages of the mod are UTF-8. Paths and Win32 strings are UTF-16, and
// std::filesystem::path::string() would use the system code page and throw on characters it lacks.
[[nodiscard]] std::string to_utf8(std::wstring_view text);
// A template so that a wide string literal converts to the string_view overload and never to a path
template<std::same_as<std::filesystem::path> Path> [[nodiscard]] std::string to_utf8(const Path& path)
{
	return to_utf8(std::wstring_view(path.native()));
}

[[nodiscard]] std::wstring to_wide(std::string_view text);

} // namespace e33::core::text
