#pragma once

#include <e33/net/transport.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <random>
#include <vector>

namespace e33::net::tests
{

// A bad network, per direction: the settings apply to the datagrams this endpoint sends. With latency_ms = 75 on
// both ends the round trip is about 150 ms.
struct SimSettings
{
	double latency_ms = 0.0;
	double jitter_ms = 0.0; // uniform in [0, jitter_ms] per datagram, so it also reorders
	double loss_percent = 0.0;
	double duplicate_percent = 0.0;

	[[nodiscard]] bool passthrough() const noexcept
	{
		return latency_ms <= 0.0 && jitter_ms <= 0.0 && loss_percent <= 0.0 && duplicate_percent <= 0.0;
	}
	friend bool operator==(const SimSettings&, const SimSettings&) = default;
};

// Wraps a transport and delays, drops and duplicates what it sends. Zero settings pass datagrams straight through.
class Simulator final : public Transport
{
public:
	Simulator(std::unique_ptr<Transport> inner, std::function<std::uint64_t()> clock, std::uint64_t seed,
		std::shared_ptr<const SimSettings> settings);

	void send(const Address& to, std::span<const std::byte> data) override;
	void receive(std::uint64_t now, DatagramSink sink) override;
	[[nodiscard]] std::optional<std::uint64_t> next_deadline() const override;
	[[nodiscard]] std::uint16_t local_port() const noexcept override;

private:
	struct Delayed
	{
		std::uint64_t release;
		std::uint64_t order; // keeps equal release times in send order
		Address to;
		std::vector<std::byte> data;
	};
	struct Later
	{
		bool operator()(const Delayed& a, const Delayed& b) const noexcept
		{
			return a.release != b.release ? a.release > b.release : a.order > b.order;
		}
	};

	void schedule(const Address& to, std::span<const std::byte> data, std::uint64_t now, const SimSettings& settings);

	std::unique_ptr<Transport> m_inner;
	std::function<std::uint64_t()> m_clock;
	std::shared_ptr<const SimSettings> m_settings;
	std::mt19937_64 m_random;
	std::vector<Delayed> m_queue; // a heap ordered by Later
	std::uint64_t m_order = 0;
};

} // namespace e33::net::tests
