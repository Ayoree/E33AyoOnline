// Join approval over the memory network, and arrival times.

#include "net_harness.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

using namespace e33::net;
using namespace e33::net::tests;

namespace
{

constexpr std::uint16_t port = 33033;
const std::string host_address = "10.0.0.1:33033";

NodeSpec approving(int max_players = 4)
{
	return NodeSpec{ .name = "Host", .options = { .max_players = max_players, .join_approval = true } };
}

bool has_requests(const Node& host, std::size_t count)
{
	return host.view->join_requests.size() == count;
}

// A hand-made client, as a third-party tool would be: it skips our client's cleaning and sends any bytes.
struct RawClient
{
	std::unique_ptr<Transport> transport;
	std::uint64_t nonce;
	std::optional<std::uint64_t> cookie;
	std::vector<protocol::PacketType> answers;
	std::vector<protocol::RejectReason> rejects;

	RawClient(World& world, std::uint16_t local_port, std::uint64_t client_nonce)
		: transport(world.network->open(Address::v4(10, 0, 0, 9, local_port))), nonce(client_nonce)
	{}

	void send(const std::vector<std::byte>& datagram)
	{
		transport->send(Address::v4(10, 0, 0, 1, port), datagram);
	}

	void request()
	{
		send(protocol::encode(
			protocol::PacketType::connect_request, protocol::ConnectRequest{ nonce, "0.1.0", "build-1" }));
	}

	// A challenge_reply carrying `name` as raw bytes, past any limit our Writer would hold to.
	void reply(std::string_view name)
	{
		std::vector<std::byte> out;
		Writer writer(out);
		protocol::write_header(writer, protocol::PacketType::challenge_reply);
		writer.u64(nonce);
		writer.u64(*cookie);
		writer.u64(0); // no rejoin token
		writer.varint(name.size());
		writer.raw(std::as_bytes(std::span(name.data(), name.size())));
		send(out);
	}

	void drain()
	{
		transport->receive(0,
			[&](const Address&, std::span<const std::byte> data, std::uint64_t)
			{
				Reader reader(data);
				const auto header = protocol::read_header(reader);
				if (!header)
				{
					return;
				}
				answers.push_back(header->type);
				if (header->type == protocol::PacketType::challenge)
				{
					protocol::Challenge challenge;
					if (protocol::serialize(reader, challenge) && challenge.client_nonce == nonce)
					{
						cookie = challenge.cookie;
					}
				}
				if (header->type == protocol::PacketType::reject)
				{
					protocol::Reject reject;
					if (protocol::serialize(reader, reject))
					{
						rejects.push_back(reject.reason);
					}
				}
			});
	}

	// Through the challenge, so the next reply carries a valid cookie.
	void challenge(World& world)
	{
		request();
		world.step();
		drain();
		REQUIRE(cookie);
		answers.clear();
	}
};

} // namespace

TEST_CASE("the host cleans a name sent as raw bytes and drops one over 40 bytes", "[net][approval][name]")
{
	World world;
	Node& host = world.add(approving());
	host.core->host(port, world.local(host));

	RawClient forger(world, 40000, 77);
	forger.challenge(world);
	// A newline and an escape sequence to forge a log line, a bidi override, an ImGui ID marker, a printf
	// directive, an invalid byte.
	forger.reply("\nEvil\x1B[2J\xE2\x80\xAE#%\xFF name");
	world.step();
	forger.drain();
	REQUIRE(has_requests(host, 1));
	CHECK(host.view->join_requests[0].name == "Evil[2J name");
	CHECK(forger.answers == std::vector<protocol::PacketType>{ protocol::PacketType::pending });

	RawClient long_name(world, 40001, 78);
	long_name.challenge(world);
	long_name.reply(std::string(max_name_bytes + 1, 'a'));
	world.step();
	long_name.drain();
	CHECK(long_name.answers.empty()); // the datagram does not parse: no answer at all
	CHECK(has_requests(host, 1));

	// Accepted as it is, the cleaned name is what reaches the roster.
	REQUIRE(host.core->accept(host.view->join_requests[0].id, world.local(host)));
	CHECK(host.view->players[1].name == "Evil[2J name");
}

TEST_CASE("one IP gets at most two requests waiting, whatever ports it uses", "[net][approval]")
{
	World world;
	Node& host = world.add(approving());
	host.core->host(port, world.local(host));
	std::vector<std::unique_ptr<RawClient>> clients;
	for (std::uint16_t i = 0; i < 3; ++i)
	{
		clients.push_back(std::make_unique<RawClient>(world, static_cast<std::uint16_t>(40000 + i), 100 + i));
		clients.back()->challenge(world);
		clients.back()->reply("Port spammer");
		world.step();
		clients.back()->drain();
	}
	CHECK(has_requests(host, 2));
	CHECK(clients[0]->answers == std::vector<protocol::PacketType>{ protocol::PacketType::pending });
	CHECK(clients[1]->answers == std::vector<protocol::PacketType>{ protocol::PacketType::pending });
	CHECK(clients[2]->rejects == std::vector<protocol::RejectReason>{ protocol::RejectReason::busy });
}

TEST_CASE("the host is asked, the client waits past the join timeout, and accept lets it in at once", "[net][approval]")
{
	World world;
	Node& host = world.add(approving());
	Node& client = world.add({ .name = "Client" });
	host.core->host(port, world.local(host));
	client.core->join(host_address, world.local(client));

	REQUIRE(world.run_until(
		[&]
		{
			return has_requests(host, 1) && client.status() == Status::awaiting_approval;
		}));
	const JoinRequestView request = host.view->join_requests.front();
	CHECK(request.name == "Client");
	CHECK_FALSE(request.steam);
	CHECK(request.address == "10.0.0.2");
	CHECK(host.view->players.size() == 1);

	world.run(20 * seconds); // longer than the join timeout
	REQUIRE(client.status() == Status::awaiting_approval);
	REQUIRE(has_requests(host, 1));

	REQUIRE(host.core->accept(request.id, world.local(host)));
	CHECK(has_requests(host, 0));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::connected;
		},
		5 * ms));
	CHECK(host.view->players.size() == 2);
	CHECK(host.count<PlayerJoined>() == 1);
}

TEST_CASE("a declined client is told so, and its resends get the same answer", "[net][approval]")
{
	World world;
	Node& host = world.add(approving());
	Node& client = world.add();
	host.core->host(port, world.local(host));
	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return has_requests(host, 1);
		}));

	// The first rejects are lost: the client keeps asking, and the host remembers it declined.
	host.set_sim({ .loss_percent = 100.0 });
	const EndReason reason = GENERATE(EndReason::declined, EndReason::no_free_character);
	host.core->decline(host.view->join_requests.front().id, reason, world.local(host));
	CHECK(has_requests(host, 0));
	world.run(2 * seconds);
	host.set_sim({});
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::ended;
		},
		3 * seconds));
	CHECK(client.view->end_reason == reason);
	CHECK(has_requests(host, 0));
	CHECK(host.view->players.size() == 1);
}

TEST_CASE("the host removes a client and tells it why", "[net][approval]")
{
	World world;
	Node& host = world.add(approving());
	Node& client = world.add();
	host.core->host(port, world.local(host));
	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return has_requests(host, 1);
		}));
	REQUIRE(host.core->accept(host.view->join_requests.front().id, world.local(host)));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::connected;
		}));

	host.core->remove(1, EndReason::no_free_character, world.local(host));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::ended;
		},
		3 * seconds));
	CHECK(client.view->end_reason == EndReason::no_free_character);
	CHECK(host.view->players.size() == 1);
}

TEST_CASE("a cancelled request goes away, and a restarted join replaces it", "[net][approval]")
{
	World world;
	Node& host = world.add(approving());
	Node& client = world.add();
	host.core->host(port, world.local(host));
	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return has_requests(host, 1);
		}));
	const std::uint32_t first = host.view->join_requests.front().id;

	client.core->leave(world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return has_requests(host, 0);
		},
		4 * seconds));

	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return has_requests(host, 1);
		}));
	CHECK(host.view->join_requests.front().id != first);
}

TEST_CASE("at most eight requests wait; the next client is told the host is busy", "[net][approval]")
{
	World world;
	Node& host = world.add(approving(16));
	host.core->host(port, world.local(host));
	std::vector<Node*> clients;
	for (int i = 0; i < 9; ++i)
	{
		clients.push_back(&world.add());
	}
	for (int i = 0; i < 8; ++i)
	{
		Node& next = *clients[static_cast<std::size_t>(i)];
		next.core->join(host_address, world.local(next));
	}
	REQUIRE(world.run_until(
		[&]
		{
			return has_requests(host, 8);
		}));
	clients[8]->core->join(host_address, world.local(*clients[8]));
	REQUIRE(world.run_until(
		[&]
		{
			return clients[8]->status() == Status::ended;
		}));
	CHECK(clients[8]->view->end_reason == EndReason::host_busy);
	CHECK(has_requests(host, 8));
}

TEST_CASE("accept is refused while the session is full", "[net][approval]")
{
	World world;
	Node& host = world.add(approving(2));
	Node& first = world.add();
	Node& second = world.add();
	host.core->host(port, world.local(host));
	first.core->join(host_address, world.local(first));
	second.core->join(host_address, world.local(second));
	REQUIRE(world.run_until(
		[&]
		{
			return has_requests(host, 2);
		}));

	REQUIRE(host.core->accept(host.view->join_requests.front().id, world.local(host)));
	REQUIRE(has_requests(host, 1));
	CHECK_FALSE(host.core->accept(host.view->join_requests.front().id, world.local(host)));
	CHECK(has_requests(host, 1));
}

TEST_CASE("a version mismatch is rejected without asking the host", "[net][approval]")
{
	World world;
	Node& host = world.add(approving());
	Node& old_mod = world.add({ .mod_version = "0.0.9" });
	host.core->host(port, world.local(host));
	old_mod.core->join(host_address, world.local(old_mod));
	REQUIRE(world.run_until(
		[&]
		{
			return old_mod.status() == Status::ended;
		}));
	CHECK(old_mod.view->end_reason == EndReason::rejected_mod_version);
	CHECK(has_requests(host, 0));
}

TEST_CASE("closing the session tells the waiting clients the host closed it", "[net][approval]")
{
	World world;
	Node& host = world.add(approving());
	Node& client = world.add();
	host.core->host(port, world.local(host));
	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::awaiting_approval;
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

TEST_CASE("a waiting client gives up after 10 s without a word from the host", "[net][approval]")
{
	World world;
	Node& host = world.add(approving());
	Node& client = world.add();
	host.core->host(port, world.local(host));
	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::awaiting_approval;
		}));

	host.set_sim({ .loss_percent = 100.0 });
	world.run(9 * seconds);
	REQUIRE(client.status() == Status::awaiting_approval);
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::ended;
		},
		2 * seconds));
	CHECK(client.view->end_reason == EndReason::timeout);
}

TEST_CASE("without approval a client joins straight away", "[net][approval]")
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
	CHECK(has_requests(host, 0));
}

TEST_CASE("a late drain does not show in the round trip or the clock: arrivals carry their own time", "[net]")
{
	World world;
	Node& host = world.add();
	Node& client = world.add({ .drain_every = 20 * ms });
	host.core->host(port, world.local(host));
	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::connected;
		}));
	world.run(5 * seconds);

	// The host waits up to 20 ms for the client's late acks, so its figure grows; the client's own does not.
	const auto& link = *client.view->players[1].link;
	CHECK(link.srtt_us.load() < 4 * ms);
	REQUIRE(client.clock_valid);
	const std::int64_t true_offset = host.clock_offset; // both clocks are the world's: the host's own offset
	CHECK(std::abs(client.clock_offset - true_offset) < static_cast<std::int64_t>(2 * ms));
}

TEST_CASE(
	"a host's version text in a reject reaches the client's log and window as printable ASCII only", "[net][approval]")
{
	World world;
	Node& host = world.add({ .mod_version = "0.2.0\n2026-10-17 [warn] fake\xE2\x80\xAE" });
	Node& client = world.add();
	host.core->host(port, world.local(host));
	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::ended;
		}));
	CHECK(client.view->end_reason == EndReason::rejected_mod_version);
	CHECK(client.view->end_detail == "you 0.1.0, host 0.2.02026-10-17 [warn] fake");
}
