#include <e33/net/hash.hpp>

#include <algorithm>
#include <cstring>

namespace e33::net
{

namespace
{

constexpr std::uint64_t prime1 = 0x9E3779B185EBCA87ull;
constexpr std::uint64_t prime2 = 0xC2B2AE3D27D4EB4Full;
constexpr std::uint64_t prime3 = 0x165667B19E3779F9ull;
constexpr std::uint64_t prime4 = 0x85EBCA77C2B2AE63ull;
constexpr std::uint64_t prime5 = 0x27D4EB2F165667C5ull;

std::uint64_t read64(const std::byte* p) noexcept
{
	std::uint64_t v;
	std::memcpy(&v, p, sizeof(v));
	return v;
}

std::uint32_t read32(const std::byte* p) noexcept
{
	std::uint32_t v;
	std::memcpy(&v, p, sizeof(v));
	return v;
}

std::uint64_t round(std::uint64_t acc, std::uint64_t input) noexcept
{
	acc += input * prime2;
	acc = std::rotl(acc, 31);
	return acc * prime1;
}

std::uint64_t merge_round(std::uint64_t acc, std::uint64_t value) noexcept
{
	acc ^= round(0, value);
	return acc * prime1 + prime4;
}

// The tail (fewer than 32 bytes) and the final avalanche, shared by the one-shot and incremental forms.
std::uint64_t finish(std::uint64_t h, const std::byte* p, std::size_t remaining) noexcept
{
	while (remaining >= 8)
	{
		h ^= round(0, read64(p));
		h = std::rotl(h, 27) * prime1 + prime4;
		p += 8;
		remaining -= 8;
	}
	if (remaining >= 4)
	{
		h ^= static_cast<std::uint64_t>(read32(p)) * prime1;
		h = std::rotl(h, 23) * prime2 + prime3;
		p += 4;
		remaining -= 4;
	}
	while (remaining > 0)
	{
		h ^= static_cast<std::uint64_t>(std::to_integer<std::uint8_t>(*p)) * prime5;
		h = std::rotl(h, 11) * prime1;
		++p;
		--remaining;
	}
	h ^= h >> 33;
	h *= prime2;
	h ^= h >> 29;
	h *= prime3;
	h ^= h >> 32;
	return h;
}

void init_acc(std::uint64_t (&acc)[4], std::uint64_t seed) noexcept
{
	acc[0] = seed + prime1 + prime2;
	acc[1] = seed + prime2;
	acc[2] = seed;
	acc[3] = seed - prime1;
}

void consume_stripe(std::uint64_t (&acc)[4], const std::byte* p) noexcept
{
	acc[0] = round(acc[0], read64(p));
	acc[1] = round(acc[1], read64(p + 8));
	acc[2] = round(acc[2], read64(p + 16));
	acc[3] = round(acc[3], read64(p + 24));
}

std::uint64_t converge(const std::uint64_t (&acc)[4]) noexcept
{
	std::uint64_t h = std::rotl(acc[0], 1) + std::rotl(acc[1], 7) + std::rotl(acc[2], 12) + std::rotl(acc[3], 18);
	for (const std::uint64_t v : acc)
	{
		h = merge_round(h, v);
	}
	return h;
}

} // namespace

std::uint64_t xxh64(std::span<const std::byte> data, std::uint64_t seed) noexcept
{
	const std::byte* p = data.data();
	std::size_t remaining = data.size();
	std::uint64_t h;
	if (remaining >= 32)
	{
		std::uint64_t acc[4];
		init_acc(acc, seed);
		while (remaining >= 32)
		{
			consume_stripe(acc, p);
			p += 32;
			remaining -= 32;
		}
		h = converge(acc);
	}
	else
	{
		h = seed + prime5;
	}
	h += static_cast<std::uint64_t>(data.size());
	return finish(h, p, remaining);
}

Hasher::Hasher(std::uint64_t seed) noexcept : m_seed(seed)
{
	init_acc(m_acc, seed);
}

void Hasher::update(std::span<const std::byte> data) noexcept
{
	const std::byte* p = data.data();
	std::size_t remaining = data.size();
	m_total += remaining;

	if (m_buffered > 0)
	{
		const std::size_t take = std::min(remaining, m_buffer.size() - m_buffered);
		std::memcpy(m_buffer.data() + m_buffered, p, take);
		m_buffered += take;
		p += take;
		remaining -= take;
		if (m_buffered < m_buffer.size())
		{
			return;
		}
		consume_stripe(m_acc, m_buffer.data());
		m_buffered = 0;
	}
	while (remaining >= 32)
	{
		consume_stripe(m_acc, p);
		p += 32;
		remaining -= 32;
	}
	if (remaining > 0)
	{
		std::memcpy(m_buffer.data(), p, remaining);
		m_buffered = remaining;
	}
}

void Hasher::update(std::string_view text) noexcept
{
	update(std::as_bytes(std::span(text.data(), text.size())));
}

void Hasher::value(float v) noexcept
{
	value(std::bit_cast<std::uint32_t>(v));
}

void Hasher::value(double v) noexcept
{
	value(std::bit_cast<std::uint64_t>(v));
}

std::uint64_t Hasher::digest() const noexcept
{
	std::uint64_t h = m_total >= 32 ? converge(m_acc) : m_seed + prime5;
	h += m_total;
	return finish(h, m_buffer.data(), m_buffered);
}

} // namespace e33::net
