#include <e33/net/address.hpp>

#include <e33/net/hash.hpp>

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <charconv>
#include <cstring>
#include <format>

namespace e33::net
{

namespace
{

constexpr std::array<std::uint8_t, 12> v4_mapped_prefix{ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF };

std::string_view trim(std::string_view text) noexcept
{
	const auto first = text.find_first_not_of(" \t\r\n");
	if (first == std::string_view::npos)
	{
		return {};
	}
	const auto last = text.find_last_not_of(" \t\r\n");
	return text.substr(first, last - first + 1);
}

std::expected<std::uint16_t, std::string> parse_port(std::string_view text)
{
	unsigned value = 0;
	const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
	if (text.empty() || error != std::errc() || end != text.data() + text.size() || value == 0 || value > 65535)
	{
		return std::unexpected(std::format("'{}' is not a port (1-65535)", text));
	}
	return static_cast<std::uint16_t>(value);
}

bool valid_host_name(std::string_view host) noexcept
{
	return !host.empty() && host.size() <= 253
		   && std::ranges::all_of(host,
			   [](char c)
			   {
				   return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-'
						  || c == '.';
			   });
}

} // namespace

Address Address::v4(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d, std::uint16_t port) noexcept
{
	Address address;
	std::ranges::copy(v4_mapped_prefix, address.ip.begin());
	address.ip[12] = a;
	address.ip[13] = b;
	address.ip[14] = c;
	address.ip[15] = d;
	address.port = port;
	return address;
}

Address Address::steam(std::uint64_t steam_id) noexcept
{
	Address address;
	address.kind = Kind::steam;
	address.steam_id = steam_id;
	return address;
}

bool Address::is_v4() const noexcept
{
	return kind == Kind::ip && std::equal(v4_mapped_prefix.begin(), v4_mapped_prefix.end(), ip.begin());
}

std::string Address::ip_string() const
{
	if (is_steam())
	{
		return to_string();
	}
	if (is_v4())
	{
		return std::format("{}.{}.{}.{}", ip[12], ip[13], ip[14], ip[15]);
	}
	in6_addr raw{};
	std::memcpy(&raw, ip.data(), ip.size());
	char text[INET6_ADDRSTRLEN] = {};
	if (inet_ntop(AF_INET6, &raw, text, sizeof(text)) == nullptr)
	{
		return "?";
	}
	return text;
}

std::string Address::to_string() const
{
	if (is_steam())
	{
		return std::format("steam:{}", steam_id);
	}
	return is_v4() ? std::format("{}:{}", ip_string(), port) : std::format("[{}]:{}", ip_string(), port);
}

std::array<std::byte, 27> Address::bytes() const noexcept
{
	std::array<std::byte, 27> out{};
	out[0] = static_cast<std::byte>(kind);
	std::memcpy(out.data() + 1, ip.data(), ip.size());
	std::memcpy(out.data() + 1 + ip.size(), &port, sizeof(port));
	std::memcpy(out.data() + 1 + ip.size() + sizeof(port), &steam_id, sizeof(steam_id));
	return out;
}

std::size_t AddressHash::operator()(const Address& address) const noexcept
{
	return static_cast<std::size_t>(xxh64(address.bytes()));
}

std::optional<Address> parse_ip(std::string_view host, std::uint16_t port)
{
	const std::string text(host);
	in_addr v4{};
	if (inet_pton(AF_INET, text.c_str(), &v4) == 1)
	{
		const auto* b = reinterpret_cast<const std::uint8_t*>(&v4);
		return Address::v4(b[0], b[1], b[2], b[3], port);
	}
	in6_addr v6{};
	if (inet_pton(AF_INET6, text.c_str(), &v6) == 1)
	{
		Address address;
		std::memcpy(address.ip.data(), &v6, address.ip.size());
		address.port = port;
		return address;
	}
	return std::nullopt;
}

std::expected<HostPort, std::string> parse_host_port(std::string_view text, std::uint16_t default_port)
{
	text = trim(text);
	if (text.empty())
	{
		return std::unexpected(std::string("the address is empty"));
	}

	std::string_view host = text;
	std::uint16_t port = default_port;
	if (text.front() == '[')
	{
		const auto close = text.find(']');
		if (close == std::string_view::npos)
		{
			return std::unexpected(std::string("a '[' without a closing ']'"));
		}
		host = text.substr(1, close - 1);
		const std::string_view after = text.substr(close + 1);
		if (!after.empty())
		{
			if (after.front() != ':')
			{
				return std::unexpected(std::format("unexpected '{}' after the address", after));
			}
			auto parsed = parse_port(after.substr(1));
			if (!parsed)
			{
				return std::unexpected(std::move(parsed.error()));
			}
			port = *parsed;
		}
		if (!parse_ip(host, port))
		{
			return std::unexpected(std::format("'{}' is not an IPv6 address", host));
		}
		return HostPort{ std::string(host), port };
	}

	const auto colons = std::ranges::count(text, ':');
	if (colons > 1)
	{
		// An IPv6 literal without brackets cannot carry a port.
		if (!parse_ip(text, port))
		{
			return std::unexpected(std::format("'{}' is not an address", text));
		}
		return HostPort{ std::string(text), port };
	}
	if (colons == 1)
	{
		const auto colon = text.find(':');
		host = text.substr(0, colon);
		auto parsed = parse_port(text.substr(colon + 1));
		if (!parsed)
		{
			return std::unexpected(std::move(parsed.error()));
		}
		port = *parsed;
	}
	if (!parse_ip(host, port) && !valid_host_name(host))
	{
		return std::unexpected(std::format("'{}' is not an address", host));
	}
	return HostPort{ std::string(host), port };
}

} // namespace e33::net
