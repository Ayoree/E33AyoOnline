#pragma once

#include <e33/net/transport.hpp>

#include <deque>
#include <map>
#include <memory>
#include <vector>

namespace e33::net
{

// An in-process datagram hub for tests: endpoints at fake addresses, immediate in-order delivery, no threads.
// Wrap an endpoint in the Simulator to make the network bad.
class MemoryNetwork : public std::enable_shared_from_this<MemoryNetwork>
{
public:
	// An endpoint at `address`; it stops receiving when destroyed. Null if the address is taken.
	[[nodiscard]] std::unique_ptr<Transport> open(const Address& address);

	// Datagrams sent to an address nobody listens on are dropped, as on a real network.
	void deliver(const Address& from, const Address& to, std::span<const std::byte> data);

private:
	friend class MemoryEndpoint;
	struct Datagram
	{
		Address from;
		std::vector<std::byte> data;
	};
	std::map<Address, std::deque<Datagram>> m_inboxes;
};

} // namespace e33::net
