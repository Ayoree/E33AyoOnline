#pragma once

#include "steam_api.hpp"

#include <e33/net/transport.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace e33::net
{

// Datagrams over ISteamNetworkingMessages. Steam addresses only.
class SteamTransport final : public Transport
{
public:
	SteamTransport(std::shared_ptr<steam::SteamApi> api, std::function<std::uint64_t()> clock);

	void send(const Address& to, std::span<const std::byte> data) override;
	void receive(std::uint64_t now, DatagramSink sink) override;
	// Steam has no wait handle: the network thread reads it on this deadline.
	[[nodiscard]] std::optional<std::uint64_t> next_deadline() const override;
	[[nodiscard]] std::optional<Path> path(const Address& peer) override;
	void forget(const Address& peer) override;

	[[nodiscard]] std::uint64_t send_failures() const noexcept
	{
		return m_send_failures;
	}

private:
	std::shared_ptr<steam::SteamApi> m_api;
	std::function<std::uint64_t()> m_clock;
	std::uint64_t m_send_failures = 0;
};

} // namespace e33::net
