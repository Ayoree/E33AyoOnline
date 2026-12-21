#include "memory_transport.hpp"

namespace e33::net
{

class MemoryEndpoint final : public Transport
{
public:
	MemoryEndpoint(std::shared_ptr<MemoryNetwork> network, const Address& address)
		: m_network(std::move(network)), m_address(address)
	{}

	~MemoryEndpoint() override
	{
		m_network->m_inboxes.erase(m_address);
	}

	void send(const Address& to, std::span<const std::byte> data) override
	{
		m_network->deliver(m_address, to, data);
	}

	void receive(std::uint64_t now, DatagramSink sink) override
	{
		// Taken out first: the sink may send, and a send to ourselves would land in the queue being drained.
		auto& inbox = m_network->m_inboxes[m_address];
		std::deque<MemoryNetwork::Datagram> pending;
		pending.swap(inbox);
		for (const MemoryNetwork::Datagram& datagram : pending)
		{
			sink(datagram.from, datagram.data, now);
		}
	}

	[[nodiscard]] std::uint16_t local_port() const noexcept override
	{
		return m_address.port;
	}

private:
	std::shared_ptr<MemoryNetwork> m_network;
	Address m_address;
};

std::unique_ptr<Transport> MemoryNetwork::open(const Address& address)
{
	if (m_inboxes.contains(address))
	{
		return nullptr;
	}
	m_inboxes[address];
	return std::make_unique<MemoryEndpoint>(shared_from_this(), address);
}

void MemoryNetwork::deliver(const Address& from, const Address& to, std::span<const std::byte> data)
{
	const auto inbox = m_inboxes.find(to);
	if (inbox != m_inboxes.end())
	{
		inbox->second.push_back(Datagram{ from, std::vector<std::byte>(data.begin(), data.end()) });
	}
}

} // namespace e33::net
