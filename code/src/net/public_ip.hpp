#pragma once

#include <array>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace e33::net
{

// Asked in this order; the next only when the one before fails, so a working first service is the only one
// contacted. Both answer an HTTPS GET of "/" with the bare address.
inline constexpr std::array<std::string_view, 2> public_ip_services{ "api.ipify.org", "checkip.amazonaws.com" };

struct PublicIpAnswer
{
	std::string address; // IPv4
	std::string service; // the one that answered

	friend bool operator==(const PublicIpAnswer&, const PublicIpAnswer&) = default;
};

// The answer, or why no service gave one (for the log).
using PublicIpResult = std::expected<PublicIpAnswer, std::string>;

// One service, synchronously, each step of the request limited to 5 s. For lookup_public_ip and the live tests.
[[nodiscard]] PublicIpResult fetch_public_ip(std::string_view service);

// Tries the services in order on a thread of its own and calls `done` once. The caller enforces the overall
// timeout; a late answer is the caller's to ignore.
using PublicIpDone = std::function<void(PublicIpResult)>;
void lookup_public_ip(PublicIpDone done);

// A service's answer: a bare IPv4 address, whitespace around it allowed.
[[nodiscard]] std::optional<std::string> parse_public_ip(std::string_view body);

} // namespace e33::net
