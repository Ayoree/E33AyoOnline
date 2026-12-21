#pragma once

// A host and its clients, each with a replicator, the messages carried by hand between them in send order.
#include "replicator.hpp"
#include "subsystem.hpp"
#include "wire.hpp"

#include <e33/net/session.hpp>

#include <deque>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace e33::tests
{

struct Packet
{
	net::PlayerId from = 0;
	net::PlayerId to = 0;
	net::Channel channel = net::Channel::reliable;
	std::vector<std::byte> data;
};

struct Wires
{
	using Way = std::pair<net::PlayerId, net::Channel>;

	std::deque<Packet> packets;
	std::vector<net::PlayerId> clients;
	bool drop_state = false;
	std::map<Way, std::size_t> handed; // by sender: each message once, as the replicator hands it over
	std::map<Way, std::size_t> delivered; // by receiver
};

class TestOutbox final : public game::Outbox
{
public:
	TestOutbox(Wires& wires, net::PlayerId self) : m_wires(wires), m_self(self)
	{}

	bool send(net::PlayerId to, net::Channel channel, std::span<const std::byte> data) override
	{
		m_wires.handed[{ m_self, channel }] += data.size();
		if (channel == net::Channel::state && m_wires.drop_state)
		{
			return true;
		}
		const std::vector<std::byte> bytes(data.begin(), data.end());
		if (m_self != net::host_player)
		{
			m_wires.packets.push_back({ m_self, net::host_player, channel, bytes });
		}
		else if (to == net::to_all)
		{
			for (const net::PlayerId client : m_wires.clients)
			{
				m_wires.packets.push_back({ m_self, client, channel, bytes });
			}
		}
		else
		{
			m_wires.packets.push_back({ m_self, to, channel, bytes });
		}
		return true;
	}

private:
	Wires& m_wires;
	net::PlayerId m_self;
};

// Records what reaches it; on the host it can answer a request with an event to everyone.
class Recorder final : public game::Subsystem
{
public:
	static constexpr std::uint8_t subsystem_id = 9;
	static constexpr std::uint8_t stream = 7;
	static constexpr std::uint8_t forwarded_type = 5;

	struct Seen
	{
		game::NetId id;
		std::vector<std::byte> bytes;
		std::uint64_t host_time_us = 0;
	};

	explicit Recorder(game::Replicator& replicator) : m_replicator(replicator)
	{}

	[[nodiscard]] std::uint8_t id() const noexcept override
	{
		return subsystem_id;
	}
	[[nodiscard]] std::string_view name() const noexcept override
	{
		return "recorder";
	}
	void on_event(const game::wire::Event& event) override
	{
		events.push_back(event);
		arrivals.push_back('e');
	}
	[[nodiscard]] bool forwarded(std::uint8_t type) const noexcept override
	{
		return type == forwarded_type;
	}
	void on_forwarded(net::PlayerId origin, const game::wire::Request& request) override
	{
		forwards.emplace_back(origin, request);
		arrivals.push_back('f');
	}
	void on_request(net::PlayerId from, const game::wire::Request& request) override
	{
		requests.emplace_back(from, request);
		if (echo)
		{
			m_replicator.emit(*this, request.type, request.payload, net::to_all, from);
		}
	}
	void on_state(game::NetId id, std::uint8_t, std::span<const std::byte> bytes, std::uint64_t host_time_us) override
	{
		states.push_back({ id, { bytes.begin(), bytes.end() }, host_time_us });
	}
	void write_state(std::vector<game::wire::StateEntry>& out) override
	{
		out.insert(out.end(), to_write.begin(), to_write.end());
	}
	[[nodiscard]] bool sends_to(game::NetId id, std::uint8_t, net::PlayerId player) const override
	{
		return !held_back.contains({ id, player });
	}
	void reset() override
	{
		++resets;
	}

	bool echo = false;
	std::set<std::pair<game::NetId, net::PlayerId>> held_back;
	std::vector<game::wire::Event> events;
	std::vector<std::pair<net::PlayerId, game::wire::Request>> requests;
	std::vector<std::pair<net::PlayerId, game::wire::Request>> forwards;
	std::string arrivals; // 'e' an event, 'f' a forwarded request, in the order they came
	std::vector<Seen> states;
	std::vector<game::wire::StateEntry> to_write;
	int resets = 0;

private:
	game::Replicator& m_replicator;
};

struct Peer
{
	Peer(Wires& wires, net::PlayerId id) : id(id), outbox(wires, id), replicator(outbox), recorder(replicator)
	{
		replicator.add(recorder);
		replicator.add_stream(Recorder::stream, recorder);
	}
	net::PlayerId id;
	TestOutbox outbox;
	game::Replicator replicator;
	Recorder recorder;
};

struct Star
{
	explicit Star(int clients = 2)
	{
		host.replicator.start_host(0xC0FFEE);
		for (int i = 1; i <= clients; ++i)
		{
			const auto id = static_cast<net::PlayerId>(i);
			wires.clients.push_back(id);
			this->clients.push_back(std::make_unique<Peer>(wires, id));
			this->clients.back()->replicator.start_client(id);
		}
	}

	Peer& client(int index)
	{
		return *clients[static_cast<std::size_t>(index)];
	}

	Peer* find(net::PlayerId id)
	{
		if (id == net::host_player)
		{
			return &host;
		}
		for (auto& client : clients)
		{
			if (client->id == id)
			{
				return client.get();
			}
		}
		return nullptr;
	}

	// Carries every message, the ones sent while carrying included. A client's reliable message reaching the host is
	// forwarded first, as the host's network thread does it before its game polls.
	void deliver()
	{
		while (!wires.packets.empty())
		{
			const Packet packet = wires.packets.front();
			wires.packets.pop_front();
			if (packet.to == net::host_player && packet.channel == net::Channel::reliable)
			{
				forward(packet);
			}
			if (Peer* peer = find(packet.to))
			{
				wires.delivered[{ packet.to, packet.channel }] += packet.data.size();
				peer->replicator.message(packet.from, packet.data);
			}
		}
	}

	void forward(const Packet& packet)
	{
		// Made at each message, so a subsystem added after the star counts
		const std::vector<std::byte> forwarded = host.replicator.forwarder()(packet.from, packet.data);
		if (forwarded.empty())
		{
			return;
		}
		++forwarded_messages;
		for (const net::PlayerId client : wires.clients)
		{
			if (client != packet.from)
			{
				wires.packets.push_back({ net::host_player, client, net::Channel::reliable, forwarded });
			}
		}
	}

	// A client joins as the flows would make it: holding, the snapshot's cut, then in the host's game.
	void join(Peer& client)
	{
		client.replicator.hold();
		deliver();
		client.replicator.cut_received(host.replicator.cut());
		deliver();
		client.replicator.in_game();
	}

	// The host's clock is every machine's here
	void tick(std::uint64_t host_time_us)
	{
		host.replicator.tick(host_time_us, host_time_us);
		for (auto& client : clients)
		{
			client->replicator.tick(host_time_us, host_time_us);
		}
	}

	Wires wires;
	Peer host{ wires, net::host_player };
	std::vector<std::unique_ptr<Peer>> clients;
	std::size_t forwarded_messages = 0;
};

inline std::vector<std::byte> bytes_of(std::initializer_list<int> values)
{
	std::vector<std::byte> out;
	for (const int value : values)
	{
		out.push_back(static_cast<std::byte>(value));
	}
	return out;
}

} // namespace e33::tests
