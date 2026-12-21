// Sessions end to end over the memory network: handshake, roster, liveness, blobs, clocks.

#include "net_harness.hpp"

#include "blob.hpp"
#include "clock_sync.hpp"

#include <e33/net/hash.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>

using namespace e33::net;
using namespace e33::net::tests;

namespace
{

constexpr std::uint16_t port = 33033;
const std::string host_address = "10.0.0.1:33033";

// A raw endpoint for sending hand-made datagrams to the host.
struct Raw
{
	std::unique_ptr<Transport> transport;
	std::vector<std::vector<std::byte>> received;

	Raw(World& world, std::uint8_t octet) : transport(world.network->open(Address::v4(10, 0, 0, octet, 40000)))
	{}
	void send(const std::vector<std::byte>& datagram)
	{
		transport->send(Address::v4(10, 0, 0, 1, port), datagram);
	}
	void drain()
	{
		transport->receive(0,
			[&](const Address&, std::span<const std::byte> data, std::uint64_t)
			{
				received.emplace_back(data.begin(), data.end());
			});
	}
};

} // namespace

TEST_CASE("the test link applies loss, latency, jitter and duplication on the fake clock", "[net][simulator]")
{
	World world;
	const auto from = World::address_of(0, port);
	const auto to = World::address_of(1, port);
	auto receiver = world.network->open(to);
	auto settings = std::make_shared<SimSettings>();
	Simulator sender(
		world.network->open(from),
		[&world]
		{
			return world.now;
		},
		42, settings);
	const std::byte payload[]{ std::byte{ 1 } };
	int received = 0;
	const auto poll = [&]
	{
		sender.receive(world.now, [](const Address&, std::span<const std::byte>, std::uint64_t) {});
		receiver->receive(world.now,
			[&](const Address&, std::span<const std::byte>, std::uint64_t)
			{
				++received;
			});
	};

	settings->loss_percent = 100;
	sender.send(to, payload);
	poll();
	CHECK(received == 0);
	CHECK_FALSE(sender.next_deadline());

	*settings = { .latency_ms = 20, .jitter_ms = 5, .duplicate_percent = 100 };
	sender.send(to, payload);
	const auto first = sender.next_deadline();
	REQUIRE(first);
	CHECK(*first >= world.now + 20 * ms);
	CHECK(*first <= world.now + 25 * ms);
	world.step(19 * ms);
	poll();
	CHECK(received == 0);
	world.step(6 * ms);
	poll();
	CHECK(received == 2);
	CHECK_FALSE(sender.next_deadline());
}

TEST_CASE("a client joins, both sides see the roster, and leaving reaches the host", "[net][session]")
{
	World world;
	Node& host = world.add({ .name = "Host" });
	Node& client = world.add({ .name = "Client" });
	host.core->host(port, world.local(host));
	REQUIRE(host.status() == Status::hosting);
	REQUIRE(host.view->port == port);

	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return client.view->players.size() == 2;
		}));
	CHECK(client.status() == Status::connected);
	CHECK(client.view->local_id == 1);
	CHECK(host.view->players.size() == 2);
	CHECK(host.view->players[1].name == "Client");
	CHECK(client.view->players[0].name == "Host");
	CHECK(client.view->players[0].is_host);
	CHECK(client.view->players[1].is_local);
	CHECK(host.count<PlayerJoined>() == 1);
	CHECK(client.count<PlayerJoined>() == 1); // the host, from the roster

	client.core->leave(world.local(client));
	CHECK(client.view->end_reason == EndReason::left);
	REQUIRE(world.run_until(
		[&]
		{
			return host.view->players.size() == 1;
		}));
	REQUIRE(host.count<PlayerLeft>() == 1);
	CHECK(std::get<PlayerLeft>(host.events.back()).reason == EndReason::left);
}

TEST_CASE("the host closing reaches the client", "[net][session]")
{
	World world;
	Node& host = world.add();
	Node& client = world.add();
	host.core->host(port, world.local(host));
	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::connected;
		}));

	host.core->leave(world.local(host));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::ended;
		},
		1 * seconds));
	CHECK(client.view->end_reason == EndReason::host_closed);
}

TEST_CASE("mismatched versions and a full session are rejected with the host's values", "[net][session]")
{
	World world;
	Node& host = world.add({ .options = { .max_players = 2 } });
	host.core->host(port, world.local(host));

	Node& old_mod = world.add({ .mod_version = "0.0.9" });
	old_mod.core->join(host_address, world.local(old_mod));
	REQUIRE(world.run_until(
		[&]
		{
			return old_mod.status() == Status::ended;
		}));
	CHECK(old_mod.view->end_reason == EndReason::rejected_mod_version);
	CHECK(old_mod.view->end_detail == "you 0.0.9, host 0.1.0");

	Node& other_build = world.add({ .game_build = "build-2" });
	other_build.core->join(host_address, world.local(other_build));
	REQUIRE(world.run_until(
		[&]
		{
			return other_build.status() == Status::ended;
		}));
	CHECK(other_build.view->end_reason == EndReason::rejected_game_build);
	CHECK(other_build.view->end_detail == "you build-2, host build-1");

	Node& first = world.add();
	first.core->join(host_address, world.local(first));
	REQUIRE(world.run_until(
		[&]
		{
			return first.status() == Status::connected;
		}));
	Node& second = world.add();
	second.core->join(host_address, world.local(second));
	REQUIRE(world.run_until(
		[&]
		{
			return second.status() == Status::ended;
		}));
	CHECK(second.view->end_reason == EndReason::rejected_full);
}

TEST_CASE("another protocol version gets a reject it can parse", "[net][session]")
{
	World world;
	Node& host = world.add();
	host.core->host(port, world.local(host));
	Raw raw(world, 9);

	std::vector<std::byte> request;
	Writer writer(request);
	writer.u32(protocol::magic);
	writer.u16(static_cast<std::uint16_t>(protocol::version + 1));
	writer.enumeration(protocol::PacketType::connect_request);
	writer.u64(0x1234);
	request.resize(max_datagram);
	raw.send(request);
	world.step();
	raw.drain();

	REQUIRE(raw.received.size() == 1);
	CHECK(raw.received[0].size() <= request.size());
	Reader reader(raw.received[0]);
	const auto header = protocol::read_header(reader);
	REQUIRE(header);
	REQUIRE(header->type == protocol::PacketType::reject);
	protocol::Reject reject;
	REQUIRE(protocol::serialize(reader, reject));
	CHECK(reject.client_nonce == 0x1234);
	CHECK(reject.reason == protocol::RejectReason::protocol);
	CHECK(reject.host_version == protocol::version);
}

TEST_CASE("the handshake allocates nothing for a forged cookie and answers a repeat the same way", "[net][session]")
{
	World world;
	Node& host = world.add();
	host.core->host(port, world.local(host));
	Raw raw(world, 9);

	raw.send(protocol::encode(protocol::PacketType::challenge_reply, protocol::ChallengeReply{ 5, 0xBAD, 0, "x" }));
	world.step();
	raw.drain();
	CHECK(raw.received.empty());
	CHECK(host.view->players.size() == 1);

	// A garbage datagram is dropped silently.
	raw.send(std::vector<std::byte>(40, std::byte{ 0x11 }));
	world.step();
	raw.drain();
	CHECK(raw.received.empty());

	raw.send(
		protocol::encode(protocol::PacketType::connect_request, protocol::ConnectRequest{ 5, "0.1.0", "build-1" }));
	world.step();
	raw.drain();
	REQUIRE(raw.received.size() == 1);
	CHECK(raw.received[0].size() < max_datagram);
	Reader reader(raw.received[0]);
	REQUIRE(protocol::read_header(reader)->type == protocol::PacketType::challenge);
	protocol::Challenge challenge;
	REQUIRE(protocol::serialize(reader, challenge));

	raw.received.clear();
	const auto reply = protocol::encode(
		protocol::PacketType::challenge_reply, protocol::ChallengeReply{ 5, challenge.cookie, 0, "Raw" });
	raw.send(reply);
	raw.send(reply);
	world.step();
	raw.drain();
	std::vector<std::uint32_t> ids;
	for (const auto& datagram : raw.received)
	{
		Reader r(datagram);
		if (protocol::read_header(r)->type == protocol::PacketType::accept)
		{
			protocol::Accept accept;
			REQUIRE(protocol::serialize(r, accept));
			ids.push_back(accept.connection_id);
		}
	}
	REQUIRE(ids.size() == 2);
	CHECK(ids[0] == ids[1]);
	CHECK(host.view->players.size() == 2);
}

TEST_CASE("a join address without a port goes to the default port", "[net][session]")
{
	World world;
	Node& host = world.add();
	Node& client = world.add();
	host.core->host(default_port, world.local(host));
	REQUIRE(host.status() == Status::hosting);

	client.core->join("10.0.0.1", world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::connected;
		}));
	CHECK(default_port == 33033);
}

TEST_CASE("nobody listening ends the join as unreachable after 10 s", "[net][session]")
{
	World world;
	Node& client = world.add();
	client.core->join("10.0.0.77:33033", world.local(client));
	CHECK(client.status() == Status::connecting);
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::ended;
		},
		11 * seconds));
	CHECK(client.view->end_reason == EndReason::unreachable);
}

TEST_CASE("a bad address ends with its reason, and hosting again reuses the port", "[net][session]")
{
	World world;
	Node& client = world.add();
	client.core->join("not an address", world.local(client));
	CHECK(client.view->end_reason == EndReason::address_invalid);
	client.core->join("friend.example", world.local(client)); // the harness has no resolver
	CHECK(client.view->end_reason == EndReason::address_not_found);

	Node& first = world.add();
	first.core->host(port, world.local(first));
	REQUIRE(first.status() == Status::hosting);
	// Another node in the same world gets another IP; the same node hosting twice reuses its port.
	first.core->host(port, world.local(first));
	CHECK(first.status() == Status::hosting);
}

TEST_CASE("silence times both sides out; a consumer that never polls does not", "[net][session]")
{
	World world;
	Node& host = world.add();
	Node& client = world.add();
	host.core->host(port, world.local(host));
	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::connected;
		}));

	// Events pile up in the harness (nobody drains them): the link stays up.
	world.run(15 * seconds);
	CHECK(client.status() == Status::connected);

	// A timed-out client tries to get back, and the host keeps its place
	client.set_sim(SimSettings{ .loss_percent = 100 });
	host.set_sim(SimSettings{ .loss_percent = 100 });
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::reconnecting && host.view->players.size() == 2
				   && host.view->players[1].away;
		},
		11 * seconds));
	CHECK(std::get<PlayerLeft>(host.events.back()).reason == EndReason::timeout);
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::ended && host.view->players.size() == 1;
		},
		protocol::reconnect_window + 1 * seconds));
	CHECK(client.view->end_reason == EndReason::reconnect_failed);
}

TEST_CASE("a full receive queue ends the session with receive_overflow", "[net][session]")
{
	World world;
	Node& host = world.add();
	Node& client = world.add();
	host.core->host(port, world.local(host));
	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::connected;
		}));

	client.event_limit = client.events.size() + 5;
	for (int i = 0; i < 10; ++i)
	{
		const std::byte b{ 1 };
		host.core->send(to_all, Channel::reliable, std::span(&b, 1), world.local(host));
	}
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::ended;
		},
		2 * seconds));
	CHECK(client.view->end_reason == EndReason::receive_overflow);
}

TEST_CASE("by default two clients fit, a third is refused", "[net][session]")
{
	World world;
	Node& host = world.add();
	host.core->host(port, world.local(host));
	for (int i = 0; i < 2; ++i)
	{
		Node& client = world.add();
		client.core->join(host_address, world.local(client));
		REQUIRE(world.run_until(
			[&]
			{
				return client.status() == Status::connected;
			}));
	}

	Node& third = world.add();
	third.core->join(host_address, world.local(third));
	REQUIRE(world.run_until(
		[&]
		{
			return third.status() == Status::ended;
		}));
	CHECK(third.view->end_reason == EndReason::rejected_full);
}

TEST_CASE("three clients fit four places, a fourth is refused, ids are reused", "[net][session]")
{
	World world;
	Node& host = world.add({ .options = { .max_players = 4 } });
	host.core->host(port, world.local(host));
	std::vector<Node*> clients;
	for (int i = 0; i < 3; ++i)
	{
		Node& client = world.add();
		client.core->join(host_address, world.local(client));
		REQUIRE(world.run_until(
			[&]
			{
				return client.status() == Status::connected;
			}));
		clients.push_back(&client);
	}
	REQUIRE(world.run_until(
		[&]
		{
			return clients[0]->view->players.size() == 4;
		}));

	Node& fourth = world.add();
	fourth.core->join(host_address, world.local(fourth));
	REQUIRE(world.run_until(
		[&]
		{
			return fourth.status() == Status::ended;
		}));
	CHECK(fourth.view->end_reason == EndReason::rejected_full);

	const PlayerId freed = clients[1]->view->local_id;
	clients[1]->core->leave(world.local(*clients[1]));
	REQUIRE(world.run_until(
		[&]
		{
			return host.view->players.size() == 3;
		}));
	Node& again = world.add();
	again.core->join(host_address, world.local(again));
	REQUIRE(world.run_until(
		[&]
		{
			return again.status() == Status::connected;
		}));
	CHECK(again.view->local_id == freed);
}

TEST_CASE("application messages flow both ways on both channels", "[net][session]")
{
	World world;
	Node& host = world.add();
	Node& client = world.add();
	host.core->host(port, world.local(host));
	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::connected;
		}));

	const std::vector<std::byte> hello{ std::byte{ 'h' }, std::byte{ 'i' } };
	CHECK(client.core->send(host_player, Channel::reliable, hello, world.local(client)));
	CHECK(host.core->send(to_all, Channel::state, hello, world.local(host)));
	world.run(100 * ms);
	const auto has_message = [&](const Node& node, Channel channel)
	{
		return std::ranges::any_of(node.events,
			[&](const Event& e)
			{
				const auto* message = std::get_if<MessageEvent>(&e);
				return message != nullptr && message->channel == channel && message->data == hello;
			});
	};
	CHECK(has_message(host, Channel::reliable));
	CHECK(has_message(client, Channel::state));
}

namespace
{

// A host and two connected clients, the host forwarding what `forward` makes of a client's message.
struct ForwardWorld
{
	explicit ForwardWorld(SimSettings host_sim = {})
		: host(world.add({ .sim = host_sim })), first(world.add()), second(world.add())
	{
		host.core->host(port, world.local(host));
		host.core->set_forward(
			[](PlayerId from, std::span<const std::byte> data)
			{
				std::vector<std::byte> out;
				if (!data.empty() && data[0] == std::byte{ 'f' })
				{
					out.push_back(std::byte{ 'F' });
					out.push_back(static_cast<std::byte>(from));
					out.insert(out.end(), data.begin() + 1, data.end());
				}
				else if (!data.empty() && data[0] == std::byte{ 'b' })
				{
					out.resize(protocol::max_reliable_message + 1);
				}
				return out;
			});
		for (Node* client : { &first, &second })
		{
			client->core->join(host_address, world.local(*client));
			REQUIRE(world.run_until(
				[&]
				{
					return client->status() == Status::connected;
				}));
		}
		REQUIRE(world.run_until(
			[&]
			{
				return second.view->players.size() == 3;
			}));
	}

	World world;
	Node& host;
	Node& first;
	Node& second;
};

using Messages = std::vector<std::vector<std::byte>>;

Messages messages(const Node& node, Channel channel)
{
	Messages out;
	for (const Event& event : node.events)
	{
		if (const auto* message = std::get_if<MessageEvent>(&event); message != nullptr && message->channel == channel)
		{
			out.push_back(message->data);
		}
	}
	return out;
}

std::vector<std::byte> bytes(std::string_view text)
{
	std::vector<std::byte> out;
	for (const char c : text)
	{
		out.push_back(static_cast<std::byte>(c));
	}
	return out;
}

} // namespace

TEST_CASE("the host forwards a client's reliable message to the other clients as it arrives", "[net][session]")
{
	ForwardWorld w;
	const PlayerId from = w.first.view->local_id;
	CHECK(w.first.core->send(host_player, Channel::reliable, bytes("fxy"), w.world.local(w.first)));
	CHECK(w.first.core->send(host_player, Channel::reliable, bytes("n"), w.world.local(w.first)));
	CHECK(w.first.core->send(host_player, Channel::state, bytes("fs"), w.world.local(w.first)));
	REQUIRE(w.world.run_until(
		[&]
		{
			return messages(w.host, Channel::reliable).size() == 2;
		}));
	// The host's update in the wake that took it queued and flushed it; the client takes it at its next receive
	w.world.step();

	const std::vector<std::byte> forwarded{ std::byte{ 'F' }, static_cast<std::byte>(from), std::byte{ 'x' },
		std::byte{ 'y' } };
	CHECK(messages(w.second, Channel::reliable) == Messages{ forwarded });
	CHECK(messages(w.host, Channel::reliable) == Messages{ bytes("fxy"), bytes("n") });
	w.world.run(200 * ms);
	CHECK(messages(w.second, Channel::reliable) == Messages{ forwarded });
	CHECK(messages(w.second, Channel::state).empty());
	CHECK(messages(w.first, Channel::reliable).empty());
	CHECK(messages(w.host, Channel::state) == Messages{ bytes("fs") });
}

TEST_CASE("a forward comes after the host's messages its sender had received", "[net][session]")
{
	// Loss and jitter on the host's every link, so its messages are resent and reordered on the way
	ForwardWorld w({ .latency_ms = 5, .jitter_ms = 20, .loss_percent = 30 });
	for (int round = 0; round < 20; ++round)
	{
		const std::vector<std::byte> from_host{ std::byte{ 'h' }, static_cast<std::byte>(round) };
		REQUIRE(w.host.core->send(to_all, Channel::reliable, from_host, w.world.local(w.host)));
		REQUIRE(w.world.run_until(
			[&]
			{
				return std::ranges::contains(messages(w.first, Channel::reliable), from_host);
			}));
		const std::vector<std::byte> from_client{ std::byte{ 'f' }, static_cast<std::byte>(round) };
		REQUIRE(w.first.core->send(host_player, Channel::reliable, from_client, w.world.local(w.first)));
	}
	REQUIRE(w.world.run_until(
		[&]
		{
			return messages(w.second, Channel::reliable).size() == 40;
		}));
	// The host may send its next message before a forward arrives; only the one its sender had seen comes first
	const auto got = messages(w.second, Channel::reliable);
	const PlayerId from = w.first.view->local_id;
	for (int round = 0; round < 20; ++round)
	{
		const auto at = [&](const std::vector<std::byte>& message)
		{
			return std::ranges::find(got, message) - got.begin();
		};
		CHECK(at({ std::byte{ 'h' }, static_cast<std::byte>(round) })
			  < at({ std::byte{ 'F' }, static_cast<std::byte>(from), static_cast<std::byte>(round) }));
	}
}

TEST_CASE("a forward over the reliable limit, or with none set, sends nothing", "[net][session]")
{
	ForwardWorld w;
	CHECK(w.first.core->send(host_player, Channel::reliable, bytes("big"), w.world.local(w.first)));
	REQUIRE(w.world.run_until(
		[&]
		{
			return messages(w.host, Channel::reliable).size() == 1;
		}));
	w.host.core->set_forward({});
	CHECK(w.first.core->send(host_player, Channel::reliable, bytes("fz"), w.world.local(w.first)));
	REQUIRE(w.world.run_until(
		[&]
		{
			return messages(w.host, Channel::reliable).size() == 2;
		}));
	w.world.run(200 * ms);
	CHECK(messages(w.second, Channel::reliable).empty());
	CHECK(w.host.status() == Status::hosting);
	CHECK(w.second.status() == Status::connected);
}

TEST_CASE("a 5 MiB blob arrives intact through 2% loss", "[net][session][blob]")
{
	World world;
	Node& host = world.add({ .sim = { .latency_ms = 20, .jitter_ms = 5, .loss_percent = 2 } });
	Node& client = world.add({ .sim = { .latency_ms = 20, .jitter_ms = 5, .loss_percent = 2 } });
	host.core->host(port, world.local(host));
	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::connected;
		}));

	auto data = std::make_shared<std::vector<std::byte>>(5 * 1024 * 1024);
	std::mt19937 random(3);
	for (std::byte& b : *data)
	{
		b = static_cast<std::byte>(random());
	}
	REQUIRE(host.core->send_blob(to_all, 1, 77, data, world.local(host)));
	REQUIRE(host.view->blobs.size() == 1);
	world.run(500 * ms);
	REQUIRE(client.view->blobs.size() == 1);
	CHECK(client.view->blobs[0].done->load() > 0);

	REQUIRE(world.run_until(
		[&]
		{
			return client.count<BlobEvent>() == 1;
		},
		30 * seconds));
	const auto it = std::ranges::find_if(client.events,
		[](const Event& e)
		{
			return std::holds_alternative<BlobEvent>(e);
		});
	const BlobEvent& blob = std::get<BlobEvent>(*it);
	CHECK(blob.tag == 77);
	CHECK(blob.data == *data);
	CHECK(client.view->blobs.empty());
	REQUIRE(world.run_until(
		[&]
		{
			return host.view->blobs.empty();
		},
		2 * seconds));
}

TEST_CASE("a blob with a wrong hash is a protocol error", "[net][blob]")
{
	BlobReceiver receiver;
	std::vector<std::byte> begin;
	Writer writer(begin);
	writer.u32(1);
	writer.u32(0);
	writer.u64(4);
	writer.u64(0xDEAD); // not the hash of the bytes below
	Reader begin_reader(begin);
	const auto started = [](BlobId, std::uint64_t, const std::shared_ptr<std::atomic<std::uint64_t>>&) {};
	const auto complete = [](BlobId, std::uint32_t, std::vector<std::byte>&&)
	{
		FAIL("must not complete");
	};
	REQUIRE(receiver.on_message(protocol::BlobKind::begin, begin_reader, started, complete));

	std::vector<std::byte> chunk;
	Writer chunk_writer(chunk);
	chunk_writer.u32(1);
	chunk_writer.raw(std::vector<std::byte>(4, std::byte{ 9 }));
	Reader chunk_reader(chunk);
	CHECK_FALSE(receiver.on_message(protocol::BlobKind::chunk, chunk_reader, started, complete));
}

TEST_CASE("a disconnect drops the transfers in flight", "[net][session][blob]")
{
	World world;
	Node& host = world.add();
	Node& client = world.add();
	host.core->host(port, world.local(host));
	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::connected;
		}));
	REQUIRE(host.core->send_blob(
		to_all, 1, 0, std::make_shared<std::vector<std::byte>>(8 * 1024 * 1024), world.local(host)));
	world.run(200 * ms);
	REQUIRE(client.view->blobs.size() == 1);
	client.core->leave(world.local(client));
	CHECK(client.view->blobs.empty());
	REQUIRE(world.run_until(
		[&]
		{
			return host.view->blobs.empty();
		},
		1 * seconds));
}

TEST_CASE("the client's estimate of the host clock is within 5 ms", "[net][session][clock]")
{
	World world;
	const SimSettings bad{ .latency_ms = 75, .jitter_ms = 10 };
	Node& host = world.add({ .sim = bad, .skew = 5 * static_cast<std::int64_t>(seconds) });
	Node& client = world.add({ .sim = bad, .skew = -37 * static_cast<std::int64_t>(seconds) });
	host.core->host(port, world.local(host));
	const std::uint64_t host_start = world.local(host);
	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::connected;
		}));
	world.run(2 * seconds);

	REQUIRE(client.clock_valid);
	const auto client_estimate = static_cast<std::int64_t>(world.local(client)) + client.clock_offset;
	const auto host_session = static_cast<std::int64_t>(world.local(host) - host_start);
	CHECK(std::llabs(client_estimate - host_session) <= static_cast<std::int64_t>(5 * ms));
	CHECK(host.clock_valid);
	CHECK(static_cast<std::int64_t>(world.local(host)) + host.clock_offset == host_session);
}

TEST_CASE("the clock estimate follows the sample with the shortest round trip", "[net][clock]")
{
	ClockSync sync;
	// host = local + 1000; a slow sample with an uneven path would say 1040
	sync.add(0, 1000 + 100, 1000 + 101, 300); // rtt 299, offset 950.5
	sync.add(500, 1000 + 520, 1000 + 520, 540); // rtt 40, offset 1000
	CHECK(sync.offset() == 1000);
}

TEST_CASE("the public IP lookup result reaches the view; a failure or no answer means failed", "[net][session]")
{
	World world;
	Node& host = world.add({ .public_ip = true });
	host.core->host(port, world.local(host));
	REQUIRE(host.public_ip_requests.size() == 1);
	CHECK(host.view->public_ip.state == PublicIp::State::pending);
	host.core->on_public_ip(
		host.public_ip_requests[0], PublicIpAnswer{ "203.0.113.7", "checkip.amazonaws.com" }, world.local(host));
	CHECK(host.view->public_ip.state == PublicIp::State::found);
	CHECK(host.view->public_ip.address == "203.0.113.7");
	CHECK(host.view->public_ip.service == "checkip.amazonaws.com");

	host.core->leave(world.local(host));
	host.core->host(port, world.local(host));
	REQUIRE(host.public_ip_requests.size() == 2);
	host.core->on_public_ip(
		host.public_ip_requests[0], PublicIpAnswer{ "198.51.100.1", "api.ipify.org" }, world.local(host)); // stale
	CHECK(host.view->public_ip.state == PublicIp::State::pending);
	world.run(10 * seconds + ms);
	CHECK(host.view->public_ip.state == PublicIp::State::failed);

	host.core->leave(world.local(host));
	host.core->host(port, world.local(host));
	REQUIRE(host.public_ip_requests.size() == 3);
	host.core->on_public_ip(host.public_ip_requests[2], std::unexpected(std::string("blocked")), world.local(host));
	CHECK(host.view->public_ip.state == PublicIp::State::failed);
}

TEST_CASE("the host cleans the names clients give and keeps them apart from each other and its own", "[net][session]")
{
	World world;
	Node& host = world.add({ .name = "Host" });
	Node& forger = world.add({ .name = "Evil\n2026-10-17 [info] net: fake\U0000202E\U0000200Bline" });
	Node& twin = world.add({ .name = "host" });
	host.core->host(port, world.local(host));
	forger.core->join(host_address, world.local(forger));
	REQUIRE(world.run_until(
		[&]
		{
			return forger.status() == Status::connected;
		}));
	twin.core->join(host_address, world.local(twin));
	REQUIRE(world.run_until(
		[&]
		{
			return host.view->players.size() == 3 && forger.view->players.size() == 3;
		}));
	CHECK(host.view->players[1].name == "Evil2026-10-17 [info");
	CHECK(host.view->players[2].name == "host (2)");
	CHECK(forger.view->players[2].name == "host (2)");
}
