#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace e33::ue
{

// An FName value: an index into the name pool plus an instance number. Comparing two FNames is comparing the two
// integers; the string is only needed for display and lookup.
struct FName
{
	std::int32_t comparison_index = 0;
	std::int32_t number = 0;

	friend constexpr bool operator==(const FName&, const FName&) = default;
};

namespace names
{

// Points the reader at the name pool (the global the ue.name_pool signature resolves to). Called once at startup.
void init(const void* pool) noexcept;
[[nodiscard]] bool is_ready() noexcept;

// Decodes a name to its display string ("Actor", "Acquire Targets", "Foo_3"). Safe to call from any thread.
// Returns an empty string if the reader is not ready or the index is out of range.
[[nodiscard]] std::wstring to_string(FName name);

// Names compare without case, as the engine compares them: the pool keeps the spelling it met first, which another
// process may have met differently ("ObjectID", "ObjectId").
[[nodiscard]] bool equal(std::wstring_view a, std::wstring_view b) noexcept;
// The same for a name as to_string gives it, read in place in the pool: no decoding, no allocation. Any thread.
[[nodiscard]] bool equal(FName name, std::wstring_view text) noexcept;
[[nodiscard]] bool starts_with(std::wstring_view text, std::wstring_view prefix) noexcept;

} // namespace names

} // namespace e33::ue
