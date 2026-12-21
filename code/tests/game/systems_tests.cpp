// Story flags and replication probes over an in-memory host and clients.
#include "replication_harness.hpp"

#include "probes.hpp"
#include "story_flags.hpp"

#include <catch2/catch_test_macros.hpp>

#include <map>
#include <memory>
#include <set>
#include <vector>

using namespace e33::game;
using e33::tests::Peer;
using e33::tests::Star;
namespace net = e33::net;

namespace
{

Guid guid(int value)
{
	Guid out{};
	out[0] = static_cast<std::byte>(value);
	return out;
}

// The GameInstance's flags. Writing goes through the hook, as in the game: the subsystem hears its own writes.
class FakeFlags final : public FlagGame
{
public:
	std::map<Guid, bool> values;
	std::set<Guid> known{ guid(1), guid(2) };
	int writes = 0;
	StoryFlags* flags = nullptr;

	std::optional<bool> value(const Guid& flag) override
	{
		if (!known.contains(flag))
		{
			return std::nullopt;
		}
		return values[flag];
	}
	bool write(const Guid& flag, bool value) override
	{
		if (!known.contains(flag))
		{
			return false;
		}
		++writes;
		values[flag] = value;
		flags->written(flag, value);
		return true;
	}
	// The game itself writes a flag
	void play(const Guid& flag, bool value)
	{
		values[flag] = value;
		flags->written(flag, value);
	}
};

struct FlagPeer
{
	explicit FlagPeer(Peer& peer)
		: flags(peer.replicator, game,
			  [this]
			  {
				  return in_copy;
			  })
	{
		game.flags = &flags;
		peer.replicator.add(flags);
	}
	FakeFlags game;
	bool in_copy = false; // another machine's cinematic plays here
	StoryFlags flags;
};

struct FlagStar
{
	FlagStar()
	{
		star.join(star.client(0));
		star.join(star.client(1));
	}
	Star star;
	FlagPeer host{ star.host };
	FlagPeer first{ star.client(0) };
	FlagPeer second{ star.client(1) };
};

} // namespace

TEST_CASE("a flag the host's game writes reaches every client", "[game][flags]")
{
	FlagStar world;
	world.host.game.play(guid(1), true);
	world.star.deliver();
	CHECK(world.first.game.values[guid(1)]);
	CHECK(world.second.game.values[guid(1)]);
	CHECK(world.first.game.writes == 1);
	// Applying it sent nothing back: the subsystem's own write is not a new one
	for (const auto& row : world.star.host.replicator.view().subsystems)
	{
		CHECK(row.requests_in == 0);
	}
	REQUIRE(world.first.flags.view().changes.size() == 1);
	CHECK(world.first.flags.view().changes[0].origin == net::host_player);
	CHECK(world.first.flags.view().changes[0].applied);
}

TEST_CASE("a flag a client's game writes reaches the host and the other client", "[game][flags]")
{
	FlagStar world;
	world.first.game.play(guid(1), true);
	world.star.deliver();
	CHECK(world.host.game.values[guid(1)]);
	CHECK(world.host.game.writes == 1);
	CHECK(world.second.game.values[guid(1)]);
	CHECK(world.second.flags.view().changes[0].origin == 1);
	CHECK(world.first.game.writes == 0); // its own write came back with the value it has
	CHECK(world.first.flags.view().equal == 1);
}

TEST_CASE("a value the host already has is not written or sent again", "[game][flags]")
{
	FlagStar world;
	world.host.game.values[guid(1)] = true;
	world.first.game.play(guid(1), true);
	world.star.deliver();
	CHECK(world.host.game.writes == 0);
	CHECK(world.host.flags.view().equal == 1);
	CHECK(world.second.flags.view().changes.empty());
}

TEST_CASE("when the host and a client write a flag at once, the host's order wins everywhere", "[game][flags]")
{
	FlagStar world;
	world.host.game.play(guid(2), true);
	world.first.game.play(guid(2), false); // before it hears the host
	world.star.deliver();
	const bool final_value = world.host.game.values[guid(2)];
	CHECK_FALSE(final_value);
	CHECK(world.first.game.values[guid(2)] == final_value);
	CHECK(world.second.game.values[guid(2)] == final_value);
}

TEST_CASE("a flag written while another machine's cinematic plays here is not sent; the origin's still applies",
	"[game][flags]")
{
	FlagStar world;
	world.first.in_copy = true;
	world.first.game.play(guid(1), true);
	world.star.deliver();
	CHECK_FALSE(world.host.game.values.contains(guid(1)));
	CHECK_FALSE(world.second.game.values.contains(guid(1)));
	CHECK(world.first.flags.view().sent == 0);

	// The origin's write comes and is applied in the copy
	world.second.game.play(guid(2), true);
	world.star.deliver();
	CHECK(world.first.game.values[guid(2)]);
	CHECK(world.first.flags.view().applied == 1);

	// The copy over, its writes go again; the host's alike
	world.first.in_copy = false;
	world.first.game.play(guid(1), true);
	world.star.deliver();
	CHECK(world.second.game.values[guid(1)]);
	world.host.in_copy = true;
	const auto sent = world.host.flags.view().sent;
	world.host.game.play(guid(2), false);
	world.star.deliver();
	CHECK(world.second.game.values[guid(2)]);
	CHECK(world.host.flags.view().sent == sent);
}

TEST_CASE("a flag this game does not know is dropped", "[game][flags]")
{
	FlagStar world;
	world.first.game.known.erase(guid(1));
	world.host.game.play(guid(1), true);
	world.star.deliver();
	CHECK(world.first.flags.view().unknown == 1);
	CHECK(world.first.game.writes == 0);
	CHECK(world.second.game.values[guid(1)]);
}

namespace
{

class FakeProbes final : public ProbeGame
{
public:
	std::optional<Position> where;
	HashesNow now;
	std::vector<Level> visible;
	std::uint64_t clock = 1000;
	std::uint32_t next = 1;

	std::optional<Position> position() override
	{
		return where;
	}
	HashesNow hashes() override
	{
		return now;
	}
	std::vector<Level> levels() override
	{
		return visible;
	}
	std::uint64_t now_us() override
	{
		return clock += 500;
	}
	std::uint32_t random() override
	{
		return next++ * 1000;
	}
};

struct ProbePeer
{
	explicit ProbePeer(Peer& peer) : probes(peer.replicator, game)
	{
		peer.replicator.add(probes);
		peer.replicator.add_stream(position_stream, probes);
	}
	FakeProbes game;
	Probes probes;
};

struct ProbeStar
{
	ProbeStar()
	{
		star.join(star.client(0));
		star.join(star.client(1));
	}
	Star star;
	ProbePeer host{ star.host };
	ProbePeer first{ star.client(0) };
	ProbePeer second{ star.client(1) };
};

} // namespace

TEST_CASE("each player's position reaches the others", "[game][probes]")
{
	ProbeStar world;
	world.host.game.where = Position{ 1, 2, 3 };
	world.first.game.where = Position{ 4, 5, 6 };
	for (std::uint64_t time = 1000; time <= 3000; time += 1000)
	{
		world.star.tick(time);
		world.star.deliver();
	}
	const Probes::View view = world.second.probes.view();
	REQUIRE(view.positions.size() == 2);
	CHECK(view.positions[0].player == 0);
	CHECK(view.positions[0].position == Position{ 1, 2, 3 });
	CHECK(view.positions[1].player == 1);
	CHECK(view.positions[1].position == Position{ 4, 5, 6 });
}

TEST_CASE("a ping goes through the host and back", "[game][probes]")
{
	ProbeStar world;
	world.first.probes.ping();
	world.star.deliver();
	CHECK(world.first.probes.view().ping_us == std::uint64_t{ 500 });
	CHECK(world.second.probes.view().pings_seen == 1);
	CHECK_FALSE(world.second.probes.view().ping_us);
}

TEST_CASE("anyone may take the token, and it goes back when its owner leaves", "[game][probes]")
{
	ProbeStar world;
	world.first.probes.take_token();
	world.star.deliver();
	CHECK(world.host.probes.view().token_owner == 1);
	CHECK(world.second.probes.view().token_owner == 1);
	world.second.probes.take_token();
	world.star.deliver();
	CHECK(world.first.probes.view().token_owner == 2);
	world.star.host.replicator.player_left(2);
	world.star.deliver();
	CHECK(world.first.probes.view().token_owner == net::host_player);
}

TEST_CASE("a roll and a seeded roll give the host's values everywhere", "[game][probes]")
{
	ProbeStar world;
	world.host.probes.roll();
	world.host.probes.seeded_roll();
	world.star.deliver();
	for (const ProbePeer* peer : { &world.first, &world.second })
	{
		const Probes::View view = peer->probes.view();
		REQUIRE(view.rolls.size() == 2);
		CHECK(view.rolls[0].seeded);
		CHECK(view.rolls[0].here == view.rolls[0].host);
		CHECK_FALSE(view.rolls[1].seeded);
		CHECK(view.rolls[1].here == view.rolls[1].host);
		CHECK(view.rolls[1].here == world.host.probes.view().rolls[1].here);
	}
	// Each roll is its own scope: a second one matches as well
	world.host.probes.roll();
	world.star.deliver();
	CHECK(world.first.probes.view().rolls[0].here == world.host.probes.view().rolls[0].here);
}

TEST_CASE("the placed IDs and the hashes are compared with the host's", "[game][probes]")
{
	ProbeStar world;
	world.first.game.visible
		= { { { 1, 10, 0xAA }, "Level_A" }, { { 2, 5, 0xBB }, "Level_B" }, { { 3, 1, 0 }, "Here" } };
	world.host.game.visible = { { { 1, 10, 0xAA }, "Level_A" }, { { 2, 6, 0xCC }, "Level_B" } };
	world.first.probes.compare_placed();
	world.star.deliver();
	const Probes::View placed = world.first.probes.view();
	CHECK(placed.levels_compared);
	REQUIRE(placed.levels.size() == 2);
	CHECK(placed.levels[0].equal);
	CHECK_FALSE(placed.levels[1].equal);
	CHECK(placed.levels[1].host == 6);

	world.first.game.now.hashes = Hashes{ 1, 2, 3, 4 };
	world.host.game.now.hashes = Hashes{ 1, 2, 9, 4 };
	world.first.probes.hashes_now();
	world.star.deliver();
	CHECK(world.first.probes.view().hashes.done);
	CHECK(world.first.probes.view().hashes.differing == 0b0100);

	world.host.game.now = { Busy::battle, std::nullopt, {} };
	world.first.probes.hashes_now();
	world.star.deliver();
	CHECK(world.first.probes.view().hashes.reason == "the host: in battle");
}
