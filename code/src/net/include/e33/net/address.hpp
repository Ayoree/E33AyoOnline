#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace e33::net
{

// A UDP endpoint or a Steam user. IPv4 is kept in its IPv4-mapped IPv6 form (::ffff:a.b.c.d), which is how a
// dual-stack socket reports it.
struct Address
{
	enum class Kind : std::uint8_t
	{
		ip,
		steam,
	};

	Kind kind = Kind::ip;
	std::array<std::uint8_t, 16> ip{};
	std::uint16_t port = 0;
	std::uint64_t steam_id = 0; // SteamID64, for Kind::steam

	friend constexpr auto operator<=>(const Address&, const Address&) = default;

	[[nodiscard]] static Address v4(
		std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d, std::uint16_t port) noexcept;
	[[nodiscard]] static Address steam(std::uint64_t steam_id) noexcept;
	[[nodiscard]] bool is_v4() const noexcept;
	[[nodiscard]] bool is_steam() const noexcept
	{
		return kind == Kind::steam;
	}
	// IPv4:port, [IPv6]:port or steam:<SteamID64>. Print IPv4-mapped addresses as IPv4.
	[[nodiscard]] std::string to_string() const;
	// The address without the port.
	[[nodiscard]] std::string ip_string() const;
	// The 27 bytes that identify the endpoint, for hashing.
	[[nodiscard]] std::array<std::byte, 27> bytes() const noexcept;
};

struct AddressHash
{
	[[nodiscard]] std::size_t operator()(const Address& address) const noexcept;
};

// The host part and the port of a join address. The host is an IP literal or a name to resolve.
struct HostPort
{
	std::string host;
	std::uint16_t port = 0;
};

// Accepts "1.2.3.4", "1.2.3.4:5", "[::1]:5", "::1" (an IPv6 literal without brackets has no port), and
// "name.example:5". A missing port is `default_port`. Surrounding whitespace is ignored.
[[nodiscard]] std::expected<HostPort, std::string> parse_host_port(std::string_view text, std::uint16_t default_port);

// An IP literal (no name resolution) and a port; nullopt if `host` is not a literal.
[[nodiscard]] std::optional<Address> parse_ip(std::string_view host, std::uint16_t port);

} // namespace e33::net
