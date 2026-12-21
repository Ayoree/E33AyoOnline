#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

namespace e33::net
{

// XXH64, written from the public algorithm description. The same input gives the same value on every machine.
[[nodiscard]] std::uint64_t xxh64(std::span<const std::byte> data, std::uint64_t seed = 0) noexcept;

// Incremental XXH64: feeding the input in pieces gives the same value as xxh64() over the whole of it.
class Hasher
{
public:
	explicit Hasher(std::uint64_t seed = 0) noexcept;

	void update(std::span<const std::byte> data) noexcept;
	void update(std::string_view text) noexcept;

	template<typename T>
		requires std::is_integral_v<T> || std::is_enum_v<T>
	void value(T v) noexcept
	{
		const auto bytes = std::bit_cast<std::array<std::byte, sizeof(T)>>(v);
		update(bytes);
	}

	// Floats are hashed by their bit pattern: -0.0 and 0.0 differ, and so do NaNs with different payloads.
	void value(float v) noexcept;
	void value(double v) noexcept;

	[[nodiscard]] std::uint64_t digest() const noexcept;

private:
	std::uint64_t m_seed;
	std::uint64_t m_acc[4];
	std::array<std::byte, 32> m_buffer{};
	std::size_t m_buffered = 0;
	std::uint64_t m_total = 0;
};

} // namespace e33::net
