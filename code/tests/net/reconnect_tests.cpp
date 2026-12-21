// A client reconnecting into the place the host kept.

#include "net_harness.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>

using namespace e33::net;
using namespace e33::net::tests;

namespace
{

constexpr std::uint16_t port = 33033;
const std::string host_address = "10.0.0.1:33033";
const SimSettings blackout{ .loss_percent = 100 };

NodeSpec approving(int max_players = 4)
{
	return NodeSpec{ .name = "Host", .options = { .max_players = max_players, .join_approval = true } };
}

// A client joined and accepted, its player id 1 for the first.
void join_accepted(World& world, Node& host, Node& client)
{
	client.core->join(host_address, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return !host.view->join_requests.empty();
		}));
	REQUIRE(host.core->accept(host.view->join_requests[0].id, world.local(host)));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::connected;
		}));
}

const PlayerView* row(const Node& node, PlayerId id)
{
	const auto it = std::ranges::find(node.view->players, id, &PlayerView::id);
	return it != node.view->players.end() ? &*it : nullptr;
}

template<typename T> const T* last(const Node& node)
{
	for (auto it = node.events.rbegin(); it != node.events.rend(); ++it)
	{
		if (const auto* event = std::get_if<T>(&*it))
		{
			return event;
		}
	}
	return nullptr;
}

// A hand-made client at its own address: the handshake by hand, reading the host's accept.
struct RawPeer
{
	std::unique_ptr<Transport> transport;
	Address host;
	std::uint64_t nonce;
	std::optional<std::uint64_t> cookie;
	std::optional<protocol::Accept> accept;
	std::vector<protocol::PacketType> answers;

	RawPeer(World& world, std::uint8_t octet, std::uint64_t client_nonce)
		: RawPeer(world, Address::v4(10, 0, 0, octet, 40000), Address::v4(10, 0, 0, 1, port), client_nonce)
	{}

	RawPeer(World& world, const Address& self, const Address& host_address, std::uint64_t client_nonce)
		: transport(world.network->open(self)), host(host_address), nonce(client_nonce)
	{}

	void send(const std::vector<std::byte>& datagram)
	{
		transport->send(host, datagram);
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
				if (header->type == protocol::PacketType::accept)
				{
					protocol::Accept accepted;
					if (protocol::serialize(reader, accepted) && accepted.client_nonce == nonce)
					{
						accept = accepted;
					}
				}
			});
	}

	// Through the challenge, then one reply with `token`.
	void handshake(World& world, std::uint64_t token)
	{
		send(protocol::encode(
			protocol::PacketType::connect_request, protocol::ConnectRequest{ nonce, "0.1.0", "build-1" }));
		world.step();
		drain();
		REQUIRE(cookie);
		send(protocol::encode(
			protocol::PacketType::challenge_reply, protocol::ChallengeReply{ nonce, *cookie, token, "Raw" }));
		world.step();
		drain();
	}
};

} // namespace

TEST_CASE("a client whose link goes silent comes back into its kept place, with no approval", "[net][reconnect]")
{
	World world;
	Node& host = world.add(approving());
	Node& client = world.add({ .name = "Client" });
	Node& other = world.add({ .name = "Other" });
	host.core->host(port, world.local(host));
	join_accepted(world, host, client);
	join_accepted(world, host, other);
	REQUIRE(client.view->local_id == 1);
	REQUIRE(world.run_until(
		[&]
		{
			return other.view->players.size() == 3 && client.view->players.size() == 3;
		}));
	CHECK(client.view->roster_current);
	CHECK(host.view->roster_current);
	const std::uint64_t session_id = host.view->session_id;
	CHECK(session_id != 0);
	CHECK(client.view->session_id == session_id);
	CHECK(other.view->session_id == session_id);

	// Nothing the client sends arrives: the host times it out, then, hearing nothing more, the client the host
	client.set_sim(blackout);
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::reconnecting && row(host, 1) != nullptr && row(host, 1)->away;
		},
		25 * seconds));
	CHECK(client.view->reconnect_until_us > world.local(client));
	CHECK(client.view->reconnect_attempt >= 1);
	CHECK(client.view->players.size() == 2); // the host's row and its own, until the roster comes again
	CHECK_FALSE(client.view->roster_current);
	CHECK(client.view->session_id == session_id);
	CHECK(std::ranges::none_of(client.events,
		[&](const Event& event)
		{
			const auto* left = std::get_if<PlayerLeft>(&event);
			return left != nullptr && left->id == client.view->local_id;
		}));
	CHECK(client.clock_valid); // the host's clock goes on meanwhile
	REQUIRE(last<PlayerLeft>(host) != nullptr);
	CHECK(last<PlayerLeft>(host)->reason == EndReason::timeout);
	CHECK(row(host, 1)->away_until_us > world.local(host));
	REQUIRE(world.run_until(
		[&]
		{
			return row(other, 1) != nullptr && row(other, 1)->away;
		}));
	REQUIRE(last<PlayerLeft>(other) != nullptr);
	CHECK(last<PlayerLeft>(other)->id == 1); // gone for the game on the other client too

	client.set_sim({});
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::connected;
		},
		12 * seconds));
	CHECK(client.view->local_id == 1);
	CHECK(host.view->join_requests.empty()); // never asked for approval again
	REQUIRE(last<PlayerJoined>(host) != nullptr);
	CHECK(last<PlayerJoined>(host)->id == 1);
	CHECK(last<PlayerJoined>(host)->rejoined);
	CHECK_FALSE(row(host, 1)->away);
	REQUIRE(world.run_until(
		[&]
		{
			return row(other, 1) != nullptr && !row(other, 1)->away && client.view->players.size() == 3;
		}));
	CHECK(client.view->roster_current);
	CHECK(last<PlayerJoined>(other)->rejoined);
	CHECK(client.view->session_id == session_id); // kept across the reconnect
}

TEST_CASE(
	"a kept place counts as taken, its id goes to nobody else, and it runs out after 2 minutes", "[net][reconnect]")
{
	World world;
	Node& host = world.add({ .options = { .max_players = 2 } });
	Node& away = world.add();
	host.core->host(port, world.local(host));
	away.core->join(host_address, world.local(away));
	REQUIRE(world.run_until(
		[&]
		{
			return away.status() == Status::connected;
		}));

	away.set_sim(blackout); // nothing it sends arrives, and it never gets back in
	REQUIRE(world.run_until(
		[&]
		{
			return row(host, 1) != nullptr && row(host, 1)->away;
		},
		12 * seconds));

	Node& newcomer = world.add();
	newcomer.core->join(host_address, world.local(newcomer));
	REQUIRE(world.run_until(
		[&]
		{
			return newcomer.status() == Status::ended;
		}));
	CHECK(newcomer.view->end_reason == EndReason::rejected_full);

	REQUIRE(world.run_until(
		[&]
		{
			return host.view->players.size() == 1;
		},
		protocol::reconnect_window + 1 * seconds));
	newcomer.core->join(host_address, world.local(newcomer));
	REQUIRE(world.run_until(
		[&]
		{
			return newcomer.status() == Status::connected;
		}));
	CHECK(newcomer.view->local_id == 1);
	CHECK_FALSE(last<PlayerJoined>(host)->rejoined);

	REQUIRE(world.run_until(
		[&]
		{
			return away.status() == Status::ended;
		},
		protocol::reconnect_window));
	CHECK(away.view->end_reason == EndReason::reconnect_failed);
	CHECK(away.view->end_detail == "the host did not answer");
}

TEST_CASE("a client back after its place ran out is asked for approval: its reconnect fails", "[net][reconnect]")
{
	World world;
	Node& host = world.add(approving());
	Node& client = world.add();
	host.core->host(port, world.local(host));
	join_accepted(world, host, client);

	// The host times it out first and keeps its place from then; the client hears the host until it is removed
	client.set_sim(blackout);
	REQUIRE(world.run_until(
		[&]
		{
			return row(host, 1) != nullptr && row(host, 1)->away;
		},
		12 * seconds));
	REQUIRE(world.run_until(
		[&]
		{
			return host.view->players.size() == 1;
		},
		protocol::reconnect_window + 1 * seconds));
	REQUIRE(client.status() == Status::reconnecting);

	client.set_sim({});
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::ended;
		},
		12 * seconds));
	CHECK(client.view->end_reason == EndReason::reconnect_failed);
	CHECK(client.view->end_detail == "the host no longer kept this player's place");
}

TEST_CASE("a token from another address replaces a link the host still has, at once", "[net][reconnect]")
{
	World world;
	Node& host = world.add(approving());
	host.core->host(port, world.local(host));

	RawPeer first(world, 9, 1);
	first.handshake(world, 0);
	REQUIRE(host.view->join_requests.size() == 1);
	REQUIRE(host.core->accept(host.view->join_requests[0].id, world.local(host)));
	world.step();
	first.drain();
	REQUIRE(first.accept);
	REQUIRE(first.accept->rejoin_token != 0);
	const PlayerId id = first.accept->player_id;

	// The same player from another network, before the host has timed the first link out
	RawPeer moved(world, 10, 2);
	moved.handshake(world, first.accept->rejoin_token);
	REQUIRE(moved.accept);
	CHECK(moved.accept->player_id == id);
	CHECK(moved.accept->rejoin_token != first.accept->rejoin_token); // a fresh one for the next time
	CHECK(host.view->join_requests.empty());
	REQUIRE(host.view->players.size() == 2);
	CHECK_FALSE(host.view->players[1].away);
	CHECK(last<PlayerJoined>(host)->rejoined);

	SECTION("an unknown token is a first join, through approval")
	{
		RawPeer stranger(world, 11, 3);
		stranger.handshake(world, 0x1234'5678'9ABC'DEF0);
		CHECK_FALSE(stranger.accept);
		CHECK(stranger.answers.back() == protocol::PacketType::pending);
		CHECK(host.view->join_requests.size() == 1);
	}
}

TEST_CASE("over Steam a kept place is its account's: another account's token is a first join, and the account "
		  "joining without its token drops the place",
	"[net][reconnect][steam]")
{
	constexpr std::uint64_t host_id = 76561197960000001;
	constexpr std::uint64_t first_id = 76561197960000002;
	constexpr std::uint64_t other_id = 76561197960000003;
	constexpr std::uint64_t lobby = 109775240000000001;
	World world;
	Node& host = world.add({ .name = "Host", .options = { .join_approval = true }, .steam_id = host_id });
	host.core->on_steam_state(SteamState{ SteamState::State::ready, {}, true }, world.local(host));
	host.core->host_steam(world.local(host));
	REQUIRE(host.lobby_creates.size() == 1);
	host.core->on_lobby_created(host.lobby_creates.back().first, lobby, world.local(host));
	host.core->on_lobby_members(lobby, { host_id, first_id, other_id });

	RawPeer first(world, Address::steam(first_id), Address::steam(host_id), 1);
	first.handshake(world, 0);
	REQUIRE(host.view->join_requests.size() == 1);
	REQUIRE(host.core->accept(host.view->join_requests[0].id, world.local(host)));
	world.step();
	first.drain();
	REQUIRE(first.accept);
	const PlayerId id = first.accept->player_id;

	// It sends nothing more: the host times it out and keeps its place
	REQUIRE(world.run_until(
		[&]
		{
			return row(host, id) != nullptr && row(host, id)->away;
		},
		12 * seconds));

	SECTION("another account's token is no way into the place")
	{
		RawPeer other(world, Address::steam(other_id), Address::steam(host_id), 2);
		other.handshake(world, first.accept->rejoin_token);
		CHECK_FALSE(other.accept);
		CHECK(other.answers.back() == protocol::PacketType::pending);
		REQUIRE(row(host, id) != nullptr);
		CHECK(row(host, id)->away);
	}
	SECTION("the account's game started again: its join without the token drops the place")
	{
		first.transport.reset();
		RawPeer again(world, Address::steam(first_id), Address::steam(host_id), 3);
		again.handshake(world, 0);
		CHECK(again.answers.back() == protocol::PacketType::pending);
		CHECK(row(host, id) == nullptr);
		REQUIRE(host.view->join_requests.size() == 1);
		REQUIRE(host.core->accept(host.view->join_requests[0].id, world.local(host)));
		world.step();
		again.drain();
		REQUIRE(again.accept);
		CHECK(again.accept->player_id == id);
		REQUIRE(row(host, id) != nullptr);
		CHECK(row(host, id)->name == "Raw"); // its own name, not one beside its old place's
		CHECK_FALSE(last<PlayerJoined>(host)->rejoined);
	}
}

TEST_CASE(
	"over Steam a kept place's account is answered though Steam dropped it from the lobby", "[net][reconnect][steam]")
{
	constexpr std::uint64_t host_id = 76561197960000001;
	constexpr std::uint64_t first_id = 76561197960000002;
	constexpr std::uint64_t stranger_id = 76561197960000003;
	constexpr std::uint64_t lobby = 109775240000000001;
	World world;
	Node& host = world.add({ .name = "Host", .options = { .join_approval = true }, .steam_id = host_id });
	host.core->on_steam_state(SteamState{ SteamState::State::ready, {}, true }, world.local(host));
	host.core->host_steam(world.local(host));
	REQUIRE(host.lobby_creates.size() == 1);
	host.core->on_lobby_created(host.lobby_creates.back().first, lobby, world.local(host));
	host.core->on_lobby_members(lobby, { host_id, first_id });

	RawPeer first(world, Address::steam(first_id), Address::steam(host_id), 1);
	first.handshake(world, 0);
	REQUIRE(host.view->join_requests.size() == 1);
	REQUIRE(host.core->accept(host.view->join_requests[0].id, world.local(host)));
	world.step();
	first.drain();
	REQUIRE(first.accept);
	const PlayerId id = first.accept->player_id;
	CHECK(host.kept_answers.empty());

	// Its link and its account's link to Steam go: the host times it out, and Steam takes it out of the lobby
	REQUIRE(world.run_until(
		[&]
		{
			return row(host, id) != nullptr && row(host, id)->away;
		},
		12 * seconds));
	host.core->on_lobby_members(lobby, { host_id });
	REQUIRE_FALSE(host.kept_answers.empty());
	CHECK(host.kept_answers.back() == std::vector<std::uint64_t>{ first_id });

	RawPeer stranger(world, Address::steam(stranger_id), Address::steam(host_id), 2);
	stranger.send(
		protocol::encode(protocol::PacketType::connect_request, protocol::ConnectRequest{ 2, "0.1.0", "build-1" }));
	world.step();
	stranger.drain();
	CHECK(stranger.answers.empty());

	first.transport.reset();
	RawPeer back(world, Address::steam(first_id), Address::steam(host_id), 3);
	back.handshake(world, first.accept->rejoin_token);
	REQUIRE(back.accept);
	CHECK(back.accept->player_id == id);
	REQUIRE(row(host, id) != nullptr);
	CHECK_FALSE(row(host, id)->away);
	CHECK(last<PlayerJoined>(host)->rejoined);
	CHECK(host.kept_answers.back().empty());
}

TEST_CASE("the host's transfers in flight go with the link: none shows while the client reconnects", "[net][reconnect]")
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

	client.set_sim(blackout);
	host.set_sim(blackout);
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::reconnecting && row(host, 1) != nullptr && row(host, 1)->away;
		},
		12 * seconds));
	CHECK(client.view->blobs.empty());
	CHECK(host.view->blobs.empty());
}

TEST_CASE("only a timed-out client keeps a place: one that leaves or is removed does not", "[net][reconnect]")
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

	SECTION("left")
	{
		client.core->leave(world.local(client));
	}
	SECTION("removed")
	{
		host.core->remove(1, EndReason::no_free_character, world.local(host));
	}
	REQUIRE(world.run_until(
		[&]
		{
			return host.count<PlayerLeft>() == 1;
		}));
	world.step();
	CHECK(host.view->players.size() == 1);
}
