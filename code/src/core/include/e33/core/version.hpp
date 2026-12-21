#pragma once

#include <compare>
#include <cstdint>
#include <format>

namespace e33::core
{

struct Version
{
	std::uint16_t major;
	std::uint16_t minor;
	std::uint16_t patch;

	friend constexpr auto operator<=>(const Version&, const Version&) = default;
};

[[nodiscard]] Version mod_version() noexcept;

} // namespace e33::core

template<> struct std::formatter<e33::core::Version>
{
	constexpr auto parse(std::format_parse_context& context)
	{
		return context.begin();
	}

	auto format(const e33::core::Version& version, std::format_context& context) const
	{
		return std::format_to(context.out(), "{}.{}.{}", version.major, version.minor, version.patch);
	}
};
