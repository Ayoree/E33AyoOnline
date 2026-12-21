#pragma once

#include <e33/net/address.hpp>
#include <e33/net/function_ref.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace e33::net
{

// The largest datagram any transport carries: it fits the internet's common MTU with headers, and Steam's
// unreliable message limit.
inline constexpr std::size_t max_datagram = 1200;

// The sender, the bytes, and when the datagram arrived (steady clock, microseconds; at most the `now` of receive()).
using DatagramSink = FunctionRef<void(const Address& from, std::span<const std::byte> data, std::uint64_t arrival)>;

// How a transport reaches a peer, where it knows more than our own measurements.
struct Path
{
	bool relayed = false;
	std::uint32_t ping_ms = 0;
};

// Carries datagrams and nothing more: no ordering, no delivery guarantee. Reliability is built above it.
class Transport
{
public:
	Transport() = default;
	Transport(const Transport&) = delete;
	Transport& operator=(const Transport&) = delete;
	virtual ~Transport() = default;

	// Non-blocking. Errors are counted, not reported: a lost datagram is the normal case for the layer above.
	virtual void send(const Address& to, std::span<const std::byte> data) = 0;

	// Non-blocking; calls `sink` for every datagram that has arrived. A transport that cannot tell when a datagram
	// arrived reports `now`.
	virtual void receive(std::uint64_t now, DatagramSink sink) = 0;

	// The path to a peer; nullopt where the transport has nothing to add (UDP).
	[[nodiscard]] virtual std::optional<Path> path(const Address& peer)
	{
		static_cast<void>(peer);
		return std::nullopt;
	}

	// The transport may drop what it keeps for a peer the session is done with.
	virtual void forget(const Address& peer)
	{
		static_cast<void>(peer);
	}

	// The next time the transport needs polling, if any.
	[[nodiscard]] virtual std::optional<std::uint64_t> next_deadline() const
	{
		return std::nullopt;
	}

	// An event handle that is signaled when datagrams arrive; null for a transport that is only polled.
	[[nodiscard]] virtual void* wait_handle() const noexcept
	{
		return nullptr;
	}

	// The local port the transport is bound to; 0 if it has none.
	[[nodiscard]] virtual std::uint16_t local_port() const noexcept
	{
		return 0;
	}
};

} // namespace e33::net
