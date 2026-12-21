#pragma once

#include <cstdint>
#include <cstring>

// Private helpers for reading engine memory at byte offsets. The engine's own pointers are valid in our process,
// so this is plain memory access; the offsets come from layout.hpp.
namespace e33::ue::mem
{

template<typename T> [[nodiscard]] T read(const void* base, std::uint32_t offset) noexcept
{
	T value;
	std::memcpy(&value, static_cast<const std::byte*>(base) + offset, sizeof(T));
	return value;
}

template<typename T> void write(void* base, std::uint32_t offset, const T& value) noexcept
{
	std::memcpy(static_cast<std::byte*>(base) + offset, &value, sizeof(T));
}

[[nodiscard]] inline void* ptr(const void* base, std::uint32_t offset) noexcept
{
	return read<void*>(base, offset);
}

[[nodiscard]] inline std::byte* at(const void* base, std::uint32_t offset) noexcept
{
	return const_cast<std::byte*>(static_cast<const std::byte*>(base)) + offset;
}

} // namespace e33::ue::mem
