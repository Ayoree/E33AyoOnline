#include <e33/ue/fname.hpp>

#include <e33/ue/layout.hpp>

#include "mem.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cwctype>
#include <format>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace e33::ue::names
{

namespace
{

std::atomic<const void*> g_pool = nullptr;

// Names never change once created, so a decoded string is cached forever, keyed by comparison index.
std::mutex g_cache_mutex;
std::unordered_map<std::int32_t, std::wstring> g_cache;

// A pool entry's characters (without the instance number), where they lie in the pool.
struct Entry
{
	const std::byte* data = nullptr;
	std::uint32_t length = 0;
	bool wide = false;
};

std::optional<Entry> entry_at(const void* pool, std::int32_t comparison_index) noexcept
{
	const std::uint32_t block_index = static_cast<std::uint32_t>(comparison_index) >> 16;
	const std::uint32_t within = (static_cast<std::uint32_t>(comparison_index) & 0xFFFF) * 2;
	if (block_index >= layout::name_pool::max_blocks)
	{
		return std::nullopt;
	}

	// The pool holds an array of block pointers at layout::name_pool::blocks
	const void* block = mem::read<void*>(pool, layout::name_pool::blocks + 8 * block_index);
	if (block == nullptr)
	{
		return std::nullopt;
	}
	const std::byte* entry = static_cast<const std::byte*>(block) + within;
	const std::uint16_t header = mem::read<std::uint16_t>(entry, 0);
	return Entry{ entry + 2, static_cast<std::uint32_t>(header >> 6), (header & 1) != 0 };
}

wchar_t char_at(const Entry& entry, std::uint32_t i) noexcept
{
	return entry.wide ? static_cast<wchar_t>(mem::read<std::uint16_t>(entry.data, i * 2))
					  : static_cast<wchar_t>(mem::read<std::uint8_t>(entry.data, i));
}

std::wstring read_entry(const void* pool, std::int32_t comparison_index)
{
	const auto entry = entry_at(pool, comparison_index);
	if (!entry)
	{
		return {};
	}
	std::wstring result(entry->length, L'\0');
	for (std::uint32_t i = 0; i < entry->length; ++i)
	{
		result[i] = char_at(*entry, i);
	}
	return result;
}

} // namespace

void init(const void* pool) noexcept
{
	{
		std::scoped_lock lock(g_cache_mutex);
		g_cache.clear();
	}
	g_pool.store(pool, std::memory_order_release);
}

bool is_ready() noexcept
{
	return g_pool.load(std::memory_order_acquire) != nullptr;
}

std::wstring to_string(FName name)
{
	const void* pool = g_pool.load(std::memory_order_acquire);
	if (pool == nullptr)
	{
		return {};
	}

	std::wstring base;
	{
		std::scoped_lock lock(g_cache_mutex);
		const auto found = g_cache.find(name.comparison_index);
		if (found != g_cache.end())
		{
			base = found->second;
		}
	}
	if (base.empty())
	{
		base = read_entry(pool, name.comparison_index);
		std::scoped_lock lock(g_cache_mutex);
		g_cache.emplace(name.comparison_index, base);
	}

	if (name.number != 0)
	{
		return std::format(L"{}_{}", base, std::int64_t{ name.number } - 1);
	}
	return base;
}

bool equal(std::wstring_view a, std::wstring_view b) noexcept
{
	return std::ranges::equal(a, b,
		[](wchar_t x, wchar_t y)
		{
			return std::towlower(x) == std::towlower(y);
		});
}

bool equal(FName name, std::wstring_view text) noexcept
{
	const void* pool = g_pool.load(std::memory_order_acquire);
	const auto entry = pool != nullptr ? entry_at(pool, name.comparison_index) : std::nullopt;
	if (!entry)
	{
		return false;
	}
	std::array<char, 24> suffix{};
	std::size_t suffix_size = 0;
	if (name.number != 0)
	{
		suffix[0] = '_';
		const auto written
			= std::to_chars(suffix.data() + 1, suffix.data() + suffix.size(), std::int64_t{ name.number } - 1);
		suffix_size = static_cast<std::size_t>(written.ptr - suffix.data());
	}
	if (text.size() != entry->length + suffix_size)
	{
		return false;
	}
	for (std::uint32_t i = 0; i < entry->length; ++i)
	{
		if (std::towlower(char_at(*entry, i)) != std::towlower(text[i]))
		{
			return false;
		}
	}
	for (std::size_t i = 0; i < suffix_size; ++i)
	{
		if (text[entry->length + i] != static_cast<wchar_t>(suffix[i]))
		{
			return false;
		}
	}
	return true;
}

bool starts_with(std::wstring_view text, std::wstring_view prefix) noexcept
{
	return text.size() >= prefix.size() && equal(text.substr(0, prefix.size()), prefix);
}

} // namespace e33::ue::names
