#pragma once

#include <e33/core/pe.hpp>

#include <array>
#include <compare>
#include <cstdint>
#include <format>
#include <optional>
#include <span>

namespace e33::core
{

struct Guid
{
	std::uint32_t data1;
	std::uint16_t data2;
	std::uint16_t data3;
	std::array<std::uint8_t, 8> data4;

	friend constexpr bool operator==(const Guid&, const Guid&) = default;
};

static_assert(sizeof(Guid) == 16);

// The CodeView GUID and age of the game executable. The exe is linked with /Brepro, so the GUID is a hash of
// the contents and changes with every rebuilt binary.
struct BuildId
{
	Guid guid;
	std::uint32_t age;

	friend constexpr bool operator==(const BuildId&, const BuildId&) = default;
};

struct KnownBuild
{
	std::uint32_t steam_build_id;
	BuildId id;
};

[[nodiscard]] std::optional<BuildId> read_build_id(const pe::Image& image);
[[nodiscard]] const KnownBuild* find_known_build(std::span<const KnownBuild> known, const BuildId& id) noexcept;

} // namespace e33::core

template<> struct std::formatter<e33::core::Guid>
{
	constexpr auto parse(std::format_parse_context& context)
	{
		return context.begin();
	}

	auto format(const e33::core::Guid& guid, std::format_context& context) const
	{
		const auto& d = guid.data4;
		return std::format_to(context.out(), "{:08x}-{:04x}-{:04x}-{:02x}{:02x}-{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}",
			guid.data1, guid.data2, guid.data3, d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7]);
	}
};

template<> struct std::formatter<e33::core::BuildId>
{
	constexpr auto parse(std::format_parse_context& context)
	{
		return context.begin();
	}

	auto format(const e33::core::BuildId& id, std::format_context& context) const
	{
		return std::format_to(context.out(), "{} age {}", id.guid, id.age);
	}
};
