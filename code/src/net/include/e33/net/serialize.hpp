#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

// Binary serialization for the wire. One function per message serves both directions:
//
//     template<typename Stream> bool serialize(Stream& s, Message& m)
//     {
//         return s.u64(m.nonce) && s.string(m.name, 32);
//     }
//
// Fixed-width integers are little-endian, varints are LEB128 (signed ones zigzag), floats are their bit pattern,
// strings and byte arrays are a varint length and the bytes. A Reader never reads past its input and never throws:
// the first failure sets a sticky error and every later read fails too.

namespace e33::net
{

inline constexpr std::size_t max_varint_bytes = 10;

class Writer
{
public:
	static constexpr bool reading = false;

	explicit Writer(std::vector<std::byte>& out) noexcept : m_out(out)
	{}

	bool u8(const std::uint8_t& v)
	{
		m_out.push_back(static_cast<std::byte>(v));
		return true;
	}
	bool u16(const std::uint16_t& v)
	{
		return fixed(v);
	}
	bool u32(const std::uint32_t& v)
	{
		return fixed(v);
	}
	bool u64(const std::uint64_t& v)
	{
		return fixed(v);
	}
	bool f32(const float& v)
	{
		return fixed(std::bit_cast<std::uint32_t>(v));
	}
	bool f64(const double& v)
	{
		return fixed(std::bit_cast<std::uint64_t>(v));
	}

	bool varint(const std::uint64_t& v)
	{
		std::uint64_t rest = v;
		while (rest >= 0x80)
		{
			m_out.push_back(static_cast<std::byte>((rest & 0x7F) | 0x80));
			rest >>= 7;
		}
		m_out.push_back(static_cast<std::byte>(rest));
		return true;
	}
	bool svarint(const std::int64_t& v)
	{
		const auto zigzag = (static_cast<std::uint64_t>(v) << 1) ^ static_cast<std::uint64_t>(v >> 63);
		return varint(zigzag);
	}

	// Refuses a value longer than `max`: the reader would reject it anyway.
	bool string(const std::string& v, std::size_t max)
	{
		if (v.size() > max)
		{
			return false;
		}
		varint(v.size());
		raw(std::as_bytes(std::span(v.data(), v.size())));
		return true;
	}
	bool bytes(const std::vector<std::byte>& v, std::size_t max)
	{
		if (v.size() > max)
		{
			return false;
		}
		varint(v.size());
		raw(v);
		return true;
	}

	// The bytes as they are, with no length: the reader must know where they end.
	bool raw(std::span<const std::byte> data)
	{
		m_out.insert(m_out.end(), data.begin(), data.end());
		return true;
	}

	template<typename E>
		requires std::is_enum_v<E>
	bool enumeration(const E& v)
	{
		return u8(static_cast<std::uint8_t>(v));
	}

	[[nodiscard]] std::size_t size() const noexcept
	{
		return m_out.size();
	}

private:
	template<typename T> bool fixed(T v)
	{
		const auto at = m_out.size();
		m_out.resize(at + sizeof(T));
		std::memcpy(m_out.data() + at, &v, sizeof(T));
		return true;
	}

	std::vector<std::byte>& m_out;
};

class Reader
{
public:
	static constexpr bool reading = true;

	explicit Reader(std::span<const std::byte> in) noexcept : m_in(in)
	{}

	bool u8(std::uint8_t& v) noexcept
	{
		if (!need(1))
		{
			return false;
		}
		v = std::to_integer<std::uint8_t>(m_in[m_at++]);
		return true;
	}
	bool u16(std::uint16_t& v) noexcept
	{
		return fixed(v);
	}
	bool u32(std::uint32_t& v) noexcept
	{
		return fixed(v);
	}
	bool u64(std::uint64_t& v) noexcept
	{
		return fixed(v);
	}
	bool f32(float& v) noexcept
	{
		std::uint32_t bits = 0;
		if (!fixed(bits))
		{
			return false;
		}
		v = std::bit_cast<float>(bits);
		return true;
	}
	bool f64(double& v) noexcept
	{
		std::uint64_t bits = 0;
		if (!fixed(bits))
		{
			return false;
		}
		v = std::bit_cast<double>(bits);
		return true;
	}

	// Rejects an encoding longer than 10 bytes and one whose last byte overflows 64 bits.
	bool varint(std::uint64_t& v) noexcept
	{
		std::uint64_t result = 0;
		for (std::size_t i = 0; i < max_varint_bytes; ++i)
		{
			std::uint8_t byte = 0;
			if (!u8(byte))
			{
				return false;
			}
			if (i == max_varint_bytes - 1 && byte > 1)
			{
				return fail();
			}
			result |= static_cast<std::uint64_t>(byte & 0x7F) << (7 * i);
			if ((byte & 0x80) == 0)
			{
				v = result;
				return true;
			}
		}
		return fail();
	}
	bool svarint(std::int64_t& v) noexcept
	{
		std::uint64_t zigzag = 0;
		if (!varint(zigzag))
		{
			return false;
		}
		v = static_cast<std::int64_t>(zigzag >> 1) ^ -static_cast<std::int64_t>(zigzag & 1);
		return true;
	}

	bool string(std::string& v, std::size_t max)
	{
		std::span<const std::byte> view;
		if (!sized(view, max))
		{
			return false;
		}
		v.assign(reinterpret_cast<const char*>(view.data()), view.size());
		return true;
	}
	bool bytes(std::vector<std::byte>& v, std::size_t max)
	{
		std::span<const std::byte> view;
		if (!sized(view, max))
		{
			return false;
		}
		v.assign(view.begin(), view.end());
		return true;
	}

	// A view of the next `count` bytes, without copying.
	bool raw(std::span<const std::byte>& view, std::size_t count) noexcept
	{
		if (!need(count))
		{
			return false;
		}
		view = m_in.subspan(m_at, count);
		m_at += count;
		return true;
	}

	template<typename E>
		requires std::is_enum_v<E>
	bool enumeration(E& v) noexcept
	{
		std::uint8_t raw_value = 0;
		if (!u8(raw_value))
		{
			return false;
		}
		v = static_cast<E>(raw_value);
		return true;
	}

	[[nodiscard]] bool ok() const noexcept
	{
		return !m_failed;
	}
	[[nodiscard]] std::size_t remaining() const noexcept
	{
		return m_failed ? 0 : m_in.size() - m_at;
	}
	[[nodiscard]] bool at_end() const noexcept
	{
		return remaining() == 0;
	}
	// The unread rest of the input.
	[[nodiscard]] std::span<const std::byte> rest() const noexcept
	{
		return m_failed ? std::span<const std::byte>() : m_in.subspan(m_at);
	}

	bool fail() noexcept
	{
		m_failed = true;
		return false;
	}

private:
	bool need(std::size_t count) noexcept
	{
		if (m_failed || m_in.size() - m_at < count)
		{
			return fail();
		}
		return true;
	}

	bool sized(std::span<const std::byte>& view, std::size_t max) noexcept
	{
		std::uint64_t size = 0;
		if (!varint(size))
		{
			return false;
		}
		if (size > max)
		{
			return fail();
		}
		return raw(view, static_cast<std::size_t>(size));
	}

	template<typename T> bool fixed(T& v) noexcept
	{
		if (!need(sizeof(T)))
		{
			return false;
		}
		std::memcpy(&v, m_in.data() + m_at, sizeof(T));
		m_at += sizeof(T);
		return true;
	}

	std::span<const std::byte> m_in;
	std::size_t m_at = 0;
	bool m_failed = false;
};

} // namespace e33::net
