#include "clock_sync.hpp"

namespace e33::net
{

void ClockSync::add(std::uint64_t t0, std::uint64_t t1, std::uint64_t t2, std::uint64_t t3) noexcept
{
	if (t3 < t0 || t2 < t1)
	{
		return; // an arrival stamped before its own send: a clock mapping error, not a sample
	}
	const auto local_trip = static_cast<std::int64_t>(t3 - t0);
	const auto host_hold = static_cast<std::int64_t>(t2 - t1);
	const std::int64_t rtt = local_trip - host_hold;
	const std::int64_t offset = ((static_cast<std::int64_t>(t1) - static_cast<std::int64_t>(t0))
									+ (static_cast<std::int64_t>(t2) - static_cast<std::int64_t>(t3)))
								/ 2;
	m_samples[m_next] = Sample{ static_cast<std::uint64_t>(rtt < 0 ? 0 : rtt), offset };
	m_next = (m_next + 1) % m_samples.size();
	if (m_count < m_samples.size())
	{
		++m_count;
	}
}

std::optional<std::int64_t> ClockSync::offset() const noexcept
{
	if (m_count == 0)
	{
		return std::nullopt;
	}
	const Sample* best = &m_samples[0];
	for (std::size_t i = 1; i < m_count; ++i)
	{
		if (m_samples[i].rtt < best->rtt)
		{
			best = &m_samples[i];
		}
	}
	return best->offset;
}

void ClockSync::reset() noexcept
{
	m_count = 0;
	m_next = 0;
}

} // namespace e33::net
