#pragma once

#include "protocol.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace e33::net
{

// A client's estimate of the host's session clock from ping/pong samples.
class ClockSync
{
public:
	// t0 and t3: the local send and receive times of the ping; t1 and t2: the host's receive and send times.
	void add(std::uint64_t t0, std::uint64_t t1, std::uint64_t t2, std::uint64_t t3) noexcept;

	// host clock = local clock + offset. Taken from the sample with the smallest round trip among the latest ones:
	// it went through the least queueing, so its two directions are the most alike.
	[[nodiscard]] std::optional<std::int64_t> offset() const noexcept;

	void reset() noexcept;

private:
	struct Sample
	{
		std::uint64_t rtt = 0;
		std::int64_t offset = 0;
	};

	std::array<Sample, protocol::clock_samples> m_samples{};
	std::size_t m_count = 0;
	std::size_t m_next = 0;
};

} // namespace e33::net
