#pragma once

#include <e33/net/address.hpp>
#include <e33/net/transport.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>

namespace e33::net
{

// Winsock datagrams on one dual-stack socket.
// port 0 binds an ephemeral port (a client); any other port is taken exclusively (a host).
[[nodiscard]] std::expected<std::unique_ptr<Transport>, std::string> open_udp(std::uint16_t port);

// Resolves a host name without blocking: the result arrives through wait_handle() and poll().
class Resolver
{
public:
	Resolver() = default;
	Resolver(const Resolver&) = delete;
	Resolver& operator=(const Resolver&) = delete;
	virtual ~Resolver() = default;

	// Replaces any request still running.
	virtual void start(const std::string& host, std::uint16_t port) = 0;
	virtual void cancel() = 0;
	// The result once it is ready, then nullopt again until the next start().
	[[nodiscard]] virtual std::optional<std::expected<Address, std::string>> poll() = 0;
	[[nodiscard]] virtual void* wait_handle() const noexcept = 0;
};

// GetAddrInfoExW with an overlapped completion event.
[[nodiscard]] std::unique_ptr<Resolver> make_dns_resolver();

} // namespace e33::net
