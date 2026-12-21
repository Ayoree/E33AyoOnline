#pragma once

#include <cstddef>
#include <filesystem>
#include <string_view>

namespace e33::core::files
{

// Deletes the oldest files named <prefix>*<extension> in `directory` until at most `keep` remain. Names are
// expected to sort chronologically. Files that cannot be deleted are skipped. Returns the number deleted.
std::size_t remove_oldest(const std::filesystem::path& directory, std::wstring_view prefix, std::wstring_view extension,
	std::size_t keep) noexcept;

} // namespace e33::core::files
