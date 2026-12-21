#include "simulator.hpp"

#include <algorithm>

namespace e33::net::tests
{

Simulator::Simulator(std::unique_ptr<Transport> inner, std::function<std::uint64_t()> clock, std::uint64_t seed,
	std::shared_ptr<const SimSettings> settings)
	: m_inner(std::move(inner)), m_clock(std::move(clock)), m_settings(std::move(settings)), m_random(seed)
{}

void Simulator::send(const Address& to, std::span<const std::byte> data)
{
	const SimSettings& current = *m_settings;
	if (current.passthrough())
	{
		m_inner->send(to, data);
		return;
	}
	std::uniform_real_distribution<double> percent(0.0, 100.0);
	const std::uint64_t now = m_clock();
	if (percent(m_random) >= current.loss_percent)
	{
		schedule(to, data, now, current);
	}
	if (current.duplicate_percent > 0.0 && percent(m_random) < current.duplicate_percent)
	{
		schedule(to, data, now, current);
	}
}

void Simulator::schedule(
	const Address& to, std::span<const std::byte> data, std::uint64_t now, const SimSettings& settings)
{
	double delay_ms = std::max(0.0, settings.latency_ms);
	if (settings.jitter_ms > 0.0)
	{
		delay_ms += std::uniform_real_distribution<double>(0.0, settings.jitter_ms)(m_random);
	}
	m_queue.push_back(Delayed{
		.release = now + static_cast<std::uint64_t>(delay_ms * 1000.0),
		.order = m_order++,
		.to = to,
		.data = std::vector<std::byte>(data.begin(), data.end()),
	});
	std::ranges::push_heap(m_queue, Later{});
}

void Simulator::receive(std::uint64_t now, DatagramSink sink)
{
	while (!m_queue.empty() && m_queue.front().release <= now)
	{
		std::ranges::pop_heap(m_queue, Later{});
		Delayed due = std::move(m_queue.back());
		m_queue.pop_back();
		m_inner->send(due.to, due.data);
	}
	m_inner->receive(now, sink);
}

std::optional<std::uint64_t> Simulator::next_deadline() const
{
	std::optional<std::uint64_t> deadline = m_inner->next_deadline();
	if (!m_queue.empty() && (!deadline || m_queue.front().release < *deadline))
	{
		deadline = m_queue.front().release;
	}
	return deadline;
}

std::uint16_t Simulator::local_port() const noexcept
{
	return m_inner->local_port();
}

} // namespace e33::net::tests
