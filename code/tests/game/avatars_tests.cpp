// Who walks as whom, and which avatars each machine shows, over an in-memory host and clients.
#include "replication_harness.hpp"

#include "avatars.hpp"
#include "roster.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace e33::game;
using e33::tests::Peer;
using e33::tests::Star;
namespace net = e33::net;

namespace
{

class FakeAvatarGame final : public AvatarGame
{
public:
	FakeAvatarGame()
	{
		moving.movement_mode = 1;
	}

	std::optional<Characters> characters() override
	{
		return walkable;
	}
	std::optional<std::string> current_character() override
	{
		return current;
	}
	void walk_as(const std::string& character) override
	{
		current = character;
		walked.push_back(character);
		calls.push_back("walk " + character);
	}
	motion::PresenceSample presence() override
	{
		return here;
	}
	std::optional<motion::MotionSample> motion() override
	{
		return moving;
	}
	bool teleport(const motion::MotionSample& destination) override
	{
		if (!can_move)
		{
			return false;
		}
		moving.location = destination.location;
		moving.rotation = destination.rotation;
		++teleports;
		return true;
	}
	std::optional<motion::PoseSample> pose() override
	{
		return posing;
	}
	std::optional<motion::AimSample> aim() override
	{
		return aiming;
	}
	void show(std::span<const ShownPlayer> players) override
	{
		shown.assign(players.begin(), players.end());
	}
	void set_watching(bool on) override
	{
		watching = on;
		calls.push_back(on ? "watch" : "play");
	}
	void watch_at(const motion::MotionSample& at) override
	{
		watched_at = at;
	}

	std::optional<Characters> walkable
		= Characters{ { "Frey", "Lune", "Maelle" }, { "Frey", "Lune", "Maelle", "Sciel", "Monoco" } };
	std::optional<std::string> current = std::string("Frey");
	std::vector<std::string> walked;
	motion::PresenceSample here{ 42, motion::Presence::walking };
	motion::MotionSample moving;
	bool can_move = true;
	int teleports = 0;
	motion::PoseSample posing;
	std::optional<motion::AimSample> aiming;
	std::vector<ShownPlayer> shown;
	bool watching = false;
	std::optional<motion::MotionSample> watched_at;
	std::vector<std::string> calls; // walk_as and set_watching, in order
};

struct AvatarPeer
{
	AvatarPeer(Peer& peer, std::uint64_t& clock)
		: peer(peer), avatars(peer.replicator, game,
						  { .host_time_us =
								  [&clock]
							  {
								  return clock;
							  },
							  .follow =
								  [this]
							  {
								  ++follows;
							  },
							  .owners_changed =
								  [this]
							  {
								  ++owners_changes;
							  } })
	{
		peer.replicator.add(avatars);
		peer.replicator.add_stream(Avatars::presence_stream, avatars);
		peer.replicator.add_stream(Avatars::motion_stream, avatars);
		peer.replicator.add_stream(Avatars::pose_stream, avatars);
		peer.replicator.add_stream(Avatars::aim_stream, avatars);
		peer.replicator.add_stream(Avatars::stand_in_stream, avatars);
	}
	Peer& peer;
	FakeAvatarGame game;
	Avatars avatars;
	int follows = 0;
	int owners_changes = 0;
};

struct World
{
	explicit World(int clients = 2) : star(clients), host(std::make_unique<AvatarPeer>(star.host, clock))
	{
		for (int i = 0; i < clients; ++i)
		{
			this->clients.push_back(std::make_unique<AvatarPeer>(star.client(i), clock));
		}
		host->avatars.hosting();
		host->avatars.set_in_game(true);
	}

	AvatarPeer& client(int index)
	{
		return *clients[static_cast<std::size_t>(index)];
	}

	// The host gives the joining player its character; the client enters the game.
	void join(int index)
	{
		AvatarPeer& joining = client(index);
		host->avatars.player_joined(joining.peer.id);
		star.join(joining.peer);
		joining.avatars.set_in_game(true);
		run(1);
	}

	void run(int ticks, std::uint64_t tick_us = 16'000)
	{
		for (int i = 0; i < ticks; ++i)
		{
			clock += tick_us;
			host->avatars.update();
			for (auto& client : clients)
			{
				client->avatars.update();
			}
			star.tick(clock);
			star.deliver();
		}
	}

	std::uint64_t clock = 1'000'000;
	Star star;
	std::unique_ptr<AvatarPeer> host;
	std::vector<std::unique_ptr<AvatarPeer>> clients;
};

std::vector<net::PlayerId> players(const std::vector<ShownPlayer>& shown)
{
	std::vector<net::PlayerId> out;
	for (const ShownPlayer& player : shown)
	{
		out.push_back(player.player);
	}
	return out;
}

// The character `viewer`'s game shows `player`'s avatar as; empty when it shows none.
std::string shown_as(const AvatarPeer& viewer, net::PlayerId player)
{
	const auto shown = std::ranges::find(viewer.game.shown, player, &ShownPlayer::player);
	return shown != viewer.game.shown.end() ? shown->character : std::string();
}

// Runs `ticks` and counts those in which `viewer`'s game was given a shot of `player` to play.
int shots_played(World& world, AvatarPeer& viewer, net::PlayerId player, int ticks)
{
	int played = 0;
	for (int i = 0; i < ticks; ++i)
	{
		world.run(1);
		const auto shown = std::ranges::find(viewer.game.shown, player, &ShownPlayer::player);
		played += shown != viewer.game.shown.end() && shown->shoot ? 1 : 0;
	}
	return played;
}

} // namespace

TEST_CASE("the roster gives the party first, then the collection, and steps over taken characters", "[game][avatars]")
{
	const Characters characters{ { "Frey", "Lune" }, { "Frey", "Lune", "Maelle", "Sciel" } };
	Roster roster;
	roster.set(0, "Frey");
	CHECK(roster.first_free(characters) == "Lune");
	roster.set(1, "Lune");
	CHECK(roster.first_free(characters) == "Maelle");
	roster.set(2, "Maelle");
	CHECK(roster.next_free(characters, "Lune") == "Sciel");
	CHECK(roster.next_free(characters, "Sciel") == "Sciel"); // around the end: Frey, Lune and Maelle are taken
	roster.set(3, "Sciel");
	CHECK_FALSE(roster.first_free(characters));
	CHECK_FALSE(roster.next_free(characters, "Frey"));
	CHECK(roster.holder("lune") == net::PlayerId{ 1 }); // without case, as FNames
	roster.set(1, {});
	CHECK(roster.first_free(characters) == "Lune");
	CHECK(roster.stale(Characters{ {}, { "Frey", "Maelle" } }) == std::vector<net::PlayerId>{ 3 });
}

TEST_CASE("the party is shared so that nobody has none, the host's choices holding", "[game][avatars]")
{
	const std::vector<std::string> party{ "Frey", "Lune", "Maelle" };
	const std::map<net::PlayerId, std::string> walking{ { 0, "Frey" } };
	using Given = std::vector<std::pair<std::string, net::PlayerId>>;
	const auto share = [&](std::vector<net::PlayerId> players, const Owned& current, const Given& given = {})
	{
		return distribute(party, players, current, given, walking);
	};

	CHECK(share({ 0 }, {}) == Owned{ { 0, { "Frey", "Lune", "Maelle" } } });
	// A join takes the first the host neither walks as nor chose for itself
	const Owned two = share({ 0, 1 }, { { 0, { "Frey", "Lune", "Maelle" } } });
	CHECK(two == Owned{ { 0, { "Frey", "Maelle" } }, { 1, { "Lune" } } });
	CHECK(share({ 0, 1, 2 }, two) == Owned{ { 0, { "Frey" } }, { 1, { "Lune" } }, { 2, { "Maelle" } } });
	// A leaver's go to the fewest, the host first on a tie
	CHECK(share({ 0, 2 }, { { 0, { "Frey" } }, { 2, { "Maelle" } } })
		  == Owned{ { 0, { "Frey", "Lune" } }, { 2, { "Maelle" } } });
	// A new party member goes to the fewest
	CHECK(distribute(std::vector<std::string>{ "Frey", "Lune", "Maelle", "Sciel" }, std::vector<net::PlayerId>{ 0, 1 },
			  two, {}, walking)
		  == Owned{ { 0, { "Frey", "Maelle" } }, { 1, { "Lune", "Sciel" } } });
	// The host gives a second one to a client; and takes one back, so the client gets another
	CHECK(share({ 0, 1 }, two, { { "Maelle", 1 } }) == Owned{ { 0, { "Frey" } }, { 1, { "Lune", "Maelle" } } });
	CHECK(share({ 0, 1 }, two, { { "Lune", 0 } }) == Owned{ { 0, { "Frey", "Lune" } }, { 1, { "Maelle" } } });
	// Nobody is left with none, even against the host's choices
	CHECK(share({ 0, 1 }, {}, { { "Frey", 0 }, { "Lune", 0 }, { "Maelle", 0 } })
		  == Owned{ { 0, { "Frey", "Maelle" } }, { 1, { "Lune" } } });
	// More players than members
	CHECK(distribute(std::vector<std::string>{ "Frey" }, std::vector<net::PlayerId>{ 0, 1 }, {}, {}, walking)
		  == Owned{ { 0, { "Frey" } }, { 1, {} } });

	const std::vector<std::string> own{ "Lune", "Maelle" };
	CHECK(next_own(own, "Lune") == "Maelle");
	CHECK(next_own(own, "maelle") == "Lune");
	CHECK_FALSE(next_own(std::vector<std::string>{ "Lune" }, "Lune"));
}

TEST_CASE("a joining player gets a party member from the player with the most, known to everyone", "[game][avatars]")
{
	World world;
	world.join(0);
	CHECK(world.host->avatars.view().owned.at(0) == std::vector<std::string>{ "Frey", "Maelle" });
	CHECK(world.client(0).avatars.view().owned.at(1) == std::vector<std::string>{ "Lune" });
	CHECK(world.host->owners_changes == 2); // hosting, then the join
	world.join(1);
	CHECK(world.client(0).avatars.own() == "Lune");
	CHECK(world.client(1).avatars.own() == "Maelle");
	CHECK(world.client(0).game.walked == std::vector<std::string>{ "Lune" });
	CHECK(world.client(1).avatars.view().roster.at(0) == "Frey");
	CHECK(world.client(1).avatars.view().owned.at(0) == std::vector<std::string>{ "Frey" });
	CHECK(world.client(1).avatars.view().owned.at(2) == std::vector<std::string>{ "Maelle" });
}

TEST_CASE("with no party member to spare a join walks as a free character", "[game][avatars]")
{
	World world(1);
	world.host->game.walkable = Characters{ { "Frey" }, { "Frey", "Lune" } };
	world.host->avatars.characters_changed();
	world.join(0);
	CHECK(world.client(0).avatars.own() == "Lune");
	CHECK(world.host->avatars.view().owned.count(1) == 0);
	CHECK(world.host->avatars.view().watching.empty());
}

TEST_CASE("a join with no character free watches the host's, unseen, until one is free", "[game][avatars]")
{
	using Watching = std::map<net::PlayerId, net::PlayerId>;
	World world;
	world.host->game.walkable = Characters{ { "Frey" }, { "Frey" } };
	world.host->avatars.characters_changed();
	world.host->game.moving.location = { 7, 8, 9 };
	world.join(0);
	world.run(30);
	AvatarPeer& watcher = world.client(0);
	CHECK_FALSE(watcher.avatars.own());
	CHECK(watcher.avatars.view().watching == Watching{ { 1, 0 } });
	CHECK(world.host->avatars.view().watching == Watching{ { 1, 0 } });
	// Out of play, placed where the host's avatar stands; never walking as anyone
	CHECK(watcher.game.watching);
	REQUIRE(watcher.game.watched_at);
	CHECK(watcher.game.watched_at->location.x == 7);
	CHECK(watcher.game.walked.empty());
	CHECK(players(watcher.game.shown) == std::vector<net::PlayerId>{ 0 });
	// Its presence walks the host's map, but it has no character to show
	CHECK(world.host->game.shown.empty());

	// The snapshot carries it
	std::vector<std::byte> bytes;
	world.host->avatars.write_cut(bytes);
	world.client(1).avatars.read_cut(bytes);
	CHECK(world.client(1).avatars.view().watching == Watching{ { 1, 0 } });

	// A member joins the party: the watcher gets it, its pawn back in play before it walks as it
	world.host->game.walkable = Characters{ { "Frey", "Lune" }, { "Frey", "Lune" } };
	world.host->avatars.characters_changed();
	world.run(1);
	CHECK(watcher.avatars.own() == "Lune");
	CHECK(watcher.avatars.view().watching.empty());
	CHECK_FALSE(watcher.game.watching);
	CHECK(watcher.game.calls == std::vector<std::string>{ "watch", "play", "walk Lune" });
}

TEST_CASE("a watcher's switch key follows the next player with a character on its map; a leaver's watchers follow "
		  "the host",
	"[game][avatars]")
{
	using Watching = std::map<net::PlayerId, net::PlayerId>;
	World world(3);
	world.host->game.walkable = Characters{ { "Frey" }, { "Frey", "Lune" } };
	world.host->avatars.characters_changed();
	world.join(0); // a free character of the collection
	world.join(1);
	world.join(2);
	world.client(0).game.moving.location = { 100, 0, 0 };
	world.run(30);
	REQUIRE(world.client(0).avatars.own() == "Lune");
	REQUIRE(world.host->avatars.view().watching == Watching{ { 2, 0 }, { 3, 0 } });

	// Player 1, then around the end past the other watcher and itself to the host, then player 1 again
	AvatarPeer& watcher = world.client(2);
	watcher.avatars.switch_pressed();
	world.run(1);
	CHECK(watcher.avatars.view().watching.at(3) == 1);
	CHECK(watcher.avatars.followed(3) == 1);
	CHECK_FALSE(watcher.avatars.followed(1));
	watcher.avatars.switch_pressed();
	world.run(1);
	CHECK(watcher.avatars.view().watching.at(3) == 0);
	watcher.avatars.switch_pressed();
	world.run(30);
	REQUIRE(watcher.avatars.view().watching.at(3) == 1);
	REQUIRE(watcher.game.watched_at);
	CHECK(watcher.game.watched_at->location.x == 100);

	// Another map: it is not followed, and the watcher's own falls back to the host's avatar
	world.client(0).game.here = { 43, motion::Presence::walking };
	world.host->game.moving.location = { 7, 0, 0 };
	world.run(30);
	CHECK(watcher.game.watched_at->location.x == 7);
	watcher.avatars.switch_pressed();
	world.run(1);
	CHECK(watcher.avatars.view().watching.at(3) == 0);
	watcher.avatars.switch_pressed(); // the host is the only one on its map
	world.run(1);
	CHECK(watcher.avatars.view().watching.at(3) == 0);
	world.client(0).game.here = { 42, motion::Presence::walking };
	world.run(30);
	watcher.avatars.switch_pressed();
	world.run(1);
	REQUIRE(watcher.avatars.view().watching.at(3) == 1);

	// Player 1 leaves: its character goes to the first watcher, the other follows the host
	world.star.host.replicator.player_left(1);
	world.run(1);
	CHECK(world.client(1).avatars.own() == "Lune");
	CHECK(world.client(1).game.calls == std::vector<std::string>{ "watch", "play", "walk Lune" });
	CHECK(watcher.avatars.view().watching == Watching{ { 3, 0 } });
	CHECK(world.host->avatars.view().watching == Watching{ { 3, 0 } });
	CHECK(watcher.avatars.view().roster.count(1) == 0);
}

TEST_CASE("a watcher whose followed player is not shown here stands at another player shown, else stays put",
	"[game][avatars]")
{
	using Watching = std::map<net::PlayerId, net::PlayerId>;
	World world;
	world.host->game.walkable = Characters{ { "Frey" }, { "Frey", "Lune" } };
	world.host->avatars.characters_changed();
	world.join(0); // a free character of the collection
	world.join(1);
	world.host->game.moving.location = { 7, 0, 0 };
	world.client(0).game.moving.location = { 100, 0, 0 };
	world.run(30);
	AvatarPeer& watcher = world.client(1);
	REQUIRE(world.host->avatars.view().watching == Watching{ { 2, 0 } });
	REQUIRE(watcher.game.watched_at);
	CHECK(watcher.game.watched_at->location.x == 7);

	// The followed host out of play on its own machine: the watcher goes to the player still shown
	world.host->game.here = { 0, motion::Presence::absent };
	world.run(30);
	REQUIRE(players(watcher.game.shown) == std::vector<net::PlayerId>{ 1 });
	CHECK(watcher.game.watched_at->location.x == 100);

	// Nobody shown here: it stays where it was put last
	world.client(0).game.here = { 43, motion::Presence::walking };
	world.client(0).game.moving.location = { 500, 0, 0 };
	world.run(30);
	REQUIRE(watcher.game.shown.empty());
	CHECK(watcher.game.watched_at->location.x == 100);

	// The host back: followed again, though player 1 is shown too
	world.client(0).game.here = { 42, motion::Presence::walking };
	world.client(0).game.moving.location = { 100, 0, 0 };
	world.host->game.here = { 42, motion::Presence::walking };
	world.run(30);
	REQUIRE(players(watcher.game.shown) == std::vector<net::PlayerId>{ 0, 1 });
	CHECK(watcher.game.watched_at->location.x == 7);
}

TEST_CASE("the switch key cycles a player's own characters, through the host", "[game][avatars]")
{
	World world;
	world.join(0);
	world.client(0).avatars.switch_pressed(); // Lune is its only one
	world.run(1);
	CHECK(world.client(0).avatars.own() == "Lune");
	world.host->avatars.switch_pressed();
	world.run(1);
	CHECK(world.host->game.current == "Maelle");
	world.host->avatars.switch_pressed();
	world.run(1);
	CHECK(world.host->game.current == "Frey");

	world.host->avatars.reassign(1, "Maelle");
	world.run(1);
	CHECK(world.client(0).avatars.view().owned.at(1) == std::vector<std::string>{ "Lune", "Maelle" });
	world.client(0).avatars.switch_pressed();
	world.run(1);
	CHECK(world.client(0).avatars.own() == "Maelle");
	CHECK(world.client(0).game.current == "Maelle");
}

TEST_CASE("the host gives party members; a player left with none gets one back", "[game][avatars]")
{
	World world;
	world.join(0);
	world.join(1);
	world.host->avatars.reassign(1, "Maelle"); // player 2's only one: player 1 gives up the one it walks as
	world.run(1);
	CHECK(world.client(0).avatars.own() == "Maelle");
	CHECK(world.client(1).avatars.own() == "Lune");
	CHECK(world.client(1).game.current == "Lune");

	world.host->avatars.reassign(0, "Lune");
	world.run(1);
	CHECK(world.host->game.current == "Lune");
	CHECK(world.client(1).avatars.own() == "Frey");

	world.host->avatars.reassign(2, "Nobody"); // not a character: nothing happens
	world.run(1);
	CHECK(world.client(1).avatars.own() == "Frey");
	CHECK(world.host->avatars.party().size() == 3);
}

TEST_CASE("the host giving away the one it walks as takes the character the other player leaves", "[game][avatars]")
{
	World world(1);
	world.host->game.walkable = Characters{ { "Frey" }, { "Frey", "Lune" } };
	world.host->avatars.characters_changed();
	world.join(0);
	REQUIRE(world.client(0).avatars.own() == "Lune");

	world.host->avatars.reassign(1, "Frey");
	world.run(1);
	CHECK(world.client(0).avatars.own() == "Frey");
	CHECK(world.host->avatars.own() == "Lune");
	CHECK(world.host->game.current == "Lune");
	CHECK(world.client(0).avatars.view().roster.at(0) == "Lune");
}

TEST_CASE("a leaving player's characters go to the player with the fewest", "[game][avatars]")
{
	World world;
	world.join(0);
	world.join(1);
	world.star.host.replicator.player_left(2);
	world.run(1);
	CHECK(world.client(0).avatars.view().roster.count(2) == 0);
	CHECK(world.client(0).avatars.view().owned.at(0) == std::vector<std::string>{ "Frey", "Maelle" });
	CHECK(world.client(0).avatars.view().owned.count(2) == 0);
}

TEST_CASE(
	"a player back from a drop gets its party members again, but one the host gave away meanwhile", "[game][avatars]")
{
	World world(1);
	world.join(0);
	world.host->avatars.reassign(1, "Maelle");
	world.run(1);
	REQUIRE(world.host->avatars.view().owned.at(1) == std::vector<std::string>{ "Lune", "Maelle" });
	// Its link timed out: its place is kept, its characters are the host's meanwhile
	world.host->avatars.player_away(1);
	world.star.host.replicator.player_left(1);
	world.run(1);
	REQUIRE(world.host->avatars.view().owned.at(0) == std::vector<std::string>{ "Frey", "Lune", "Maelle" });

	SECTION("back: both again, where a new player would get one")
	{
		world.host->avatars.player_joined(1, true);
		world.run(1);
		CHECK(world.host->avatars.view().owned.at(1) == std::vector<std::string>{ "Lune", "Maelle" });
		CHECK(world.host->avatars.view().owned.at(0) == std::vector<std::string>{ "Frey" });
	}
	SECTION("the host took one for itself meanwhile: that choice holds")
	{
		world.host->avatars.reassign(0, "Maelle");
		world.run(1);
		world.host->avatars.player_joined(1, true);
		world.run(1);
		CHECK(world.host->avatars.view().owned.at(1) == std::vector<std::string>{ "Lune" });
		CHECK(world.host->avatars.view().owned.at(0) == std::vector<std::string>{ "Frey", "Maelle" });
	}
	SECTION("a new player under the old id")
	{
		world.host->avatars.player_joined(1);
		world.run(1);
		CHECK(world.host->avatars.view().owned.at(1).size() == 1);
	}
}

TEST_CASE("the host's game taking a client's character gives the client another, or has it watch", "[game][avatars]")
{
	World world(1);
	world.join(0);
	world.host->avatars.host_activated("Lune");
	world.run(1);
	CHECK(world.host->avatars.own() == "Lune");
	CHECK(world.host->avatars.view().owned.at(0) == std::vector<std::string>{ "Lune", "Maelle" });
	CHECK(world.client(0).avatars.own() == "Frey");

	world.host->game.walkable = Characters{ { "Lune" }, { "Lune" } };
	world.host->avatars.characters_changed();
	world.run(1);
	CHECK(world.client(0).avatars.view().roster.count(1) == 0);
	CHECK(world.client(0).avatars.view().watching.at(1) == 0);
	CHECK(world.client(0).game.watching);
}

TEST_CASE("the roster rides on the snapshot", "[game][avatars]")
{
	World world;
	world.join(0);
	std::vector<std::byte> bytes;
	world.host->avatars.write_cut(bytes);
	world.client(1).avatars.read_cut(bytes);
	CHECK(world.client(1).avatars.view().roster.at(1) == "Lune");
	CHECK(world.client(1).avatars.view().owned.at(1) == std::vector<std::string>{ "Lune" });
}

TEST_CASE("an avatar is shown only for a player walking in the same map", "[game][avatars]")
{
	World world;
	world.join(0);
	world.join(1);
	world.client(0).game.moving.location = { 100, 200, 300 };
	world.run(30);
	auto& seen = world.host->game.shown;
	CHECK(players(seen) == std::vector<net::PlayerId>{ 1, 2 });
	REQUIRE(seen.size() == 2);
	CHECK(seen[0].avatar);
	CHECK(seen[0].character == "Lune");
	CHECK(seen[0].motion.location.x == 100);

	// Another map, riding with its Esquie's mode and fly input, walking again, absent
	world.client(0).game.here = { 43, motion::Presence::walking };
	world.client(1).game.here = { 42, motion::Presence::riding };
	world.client(1).game.posing.rider_mode = motion::RiderMode::fly;
	world.client(1).game.posing.fly_input = -1;
	world.run(30);
	REQUIRE(players(seen) == std::vector<net::PlayerId>{ 2 });
	CHECK_FALSE(seen[0].avatar);
	REQUIRE(seen[0].pose);
	CHECK(seen[0].pose->rider_mode == motion::RiderMode::fly);
	CHECK(seen[0].pose->fly_input == -1);
	world.client(1).game.here = { 42, motion::Presence::walking };
	world.client(1).game.posing = {};
	world.run(30);
	REQUIRE(players(seen) == std::vector<net::PlayerId>{ 2 });
	CHECK(seen[0].avatar);
	CHECK(seen[0].pose == motion::PoseSample{});
	world.client(1).game.here = { 42, motion::Presence::absent };
	world.run(5);
	CHECK(seen.empty());

	// Out of the game, nothing at all
	world.client(1).game.here = { 42, motion::Presence::walking };
	world.run(5);
	CHECK(players(world.client(1).game.shown) == std::vector<net::PlayerId>{ 0 });
	world.client(1).avatars.set_in_game(false);
	CHECK(world.client(1).game.shown.empty());
}

TEST_CASE("each player stays within the bandwidth budget during a two-player walk", "[game][avatars]")
{
	World world(1);
	world.join(0);
	std::array<AvatarPeer*, 2> walkers{ world.host.get(), &world.client(0) };
	const auto handed = [&](const AvatarPeer& walker)
	{
		std::size_t bytes = 0;
		for (const auto& [way, size] : world.star.wires.handed)
		{
			bytes += way.first == walker.peer.id ? size : 0;
		}
		return bytes;
	};
	// A new motion sample every tick at 60 a second; the presence and the pose unchanged
	const auto walk = [&](int ticks)
	{
		for (int i = 0; i < ticks; ++i)
		{
			for (AvatarPeer* walker : walkers)
			{
				walker->game.moving.location.x += 5;
				walker->game.moving.velocity.x = 300;
			}
			world.run(1, 16'667);
		}
	};
	walk(60);
	const std::array<std::size_t, 2> before{ handed(*walkers[0]), handed(*walkers[1]) };
	walk(600);

	// Allow 25% above each peer's baseline in bytes per second (host, then client).
	constexpr std::array<std::size_t, 2> measured{ 5880, 5880 };
	for (std::size_t i = 0; i < walkers.size(); ++i)
	{
		const std::size_t per_second = (handed(*walkers[i]) - before[i]) / 10;
		INFO("player " << int{ walkers[i]->peer.id });
		CHECK(per_second <= measured[i] * 5 / 4);
		CHECK(per_second > 0);
	}
}

// A cinematic hides its machine's own pawn
TEST_CASE("a machine whose own player is absent shows no other player and is shown nowhere until it is back",
	"[game][avatars]")
{
	World world;
	world.join(0);
	world.join(1);
	world.run(30);
	REQUIRE(players(world.client(0).game.shown) == std::vector<net::PlayerId>{ 0, 2 });
	world.client(0).game.here = { 42, motion::Presence::absent };
	world.run(5);
	CHECK(world.client(0).game.shown.empty());
	CHECK(players(world.host->game.shown) == std::vector<net::PlayerId>{ 2 });
	CHECK(players(world.client(1).game.shown) == std::vector<net::PlayerId>{ 0 });

	world.client(0).game.here = { 42, motion::Presence::walking };
	world.run(30);
	CHECK(players(world.client(0).game.shown) == std::vector<net::PlayerId>{ 0, 2 });
	CHECK(players(world.host->game.shown) == std::vector<net::PlayerId>{ 1, 2 });
}

TEST_CASE("a rider back from absent with its pose unchanged is shown with its Esquie's mode", "[game][avatars]")
{
	World world;
	world.join(0);
	world.client(0).game.here = { 42, motion::Presence::riding };
	world.client(0).game.posing.rider_mode = motion::RiderMode::fly;
	world.run(30);
	auto& seen = world.host->game.shown;
	REQUIRE(players(seen) == std::vector<net::PlayerId>{ 1 });
	world.client(0).game.here = { 42, motion::Presence::absent };
	world.run(5);
	CHECK(seen.empty());

	world.client(0).game.here = { 42, motion::Presence::riding };
	world.run(30);
	REQUIRE(players(seen) == std::vector<net::PlayerId>{ 1 });
	REQUIRE(seen[0].pose);
	CHECK(seen[0].pose->rider_mode == motion::RiderMode::fly);
}

TEST_CASE("a player given a character again after watching is shown on every machine", "[game][avatars]")
{
	World world;
	world.join(0);
	world.join(1);
	world.run(30);
	AvatarPeer& other = world.client(0);
	REQUIRE(players(other.game.shown) == std::vector<net::PlayerId>{ 0, 2 });

	// The party shrinks: player 2 loses its character and watches, unseen
	world.host->game.walkable = Characters{ { "Frey", "Lune" }, { "Frey", "Lune" } };
	world.host->avatars.characters_changed();
	world.run(30);
	REQUIRE(world.client(1).game.watching);
	CHECK(players(other.game.shown) == std::vector<net::PlayerId>{ 0 });

	// A character again: its streams never changed, so nothing of them comes again; it is shown all the same
	world.host->game.walkable = Characters{ { "Frey", "Lune", "Maelle" }, { "Frey", "Lune", "Maelle" } };
	world.host->avatars.characters_changed();
	world.run(30);
	REQUIRE(world.client(1).avatars.own() == "Maelle");
	CHECK(players(other.game.shown) == std::vector<net::PlayerId>{ 0, 2 });
}

TEST_CASE("a client forgets a player who left, so one back under its id shows afresh", "[game][avatars]")
{
	World world;
	world.join(0);
	world.join(1);
	AvatarPeer& other = world.client(0);
	AvatarPeer& leaving = world.client(1);
	leaving.game.aiming = motion::AimSample{};
	leaving.game.aiming->shots = 120;
	CHECK(shots_played(world, other, 2, 30) == 0);

	// It leaves; a client hears of it from the session alone, as Coop passes it on
	world.star.host.replicator.player_left(2);
	other.avatars.player_left(2);
	world.run(1);
	CHECK(std::ranges::none_of(other.avatars.view().remotes,
		[](const Avatars::RemoteView& row)
		{
			return row.player == 2;
		}));

	// Back after a drop, having shot meanwhile: the count it comes with is taken, not played against the old one
	leaving.game.aiming->shots = 121;
	leaving.peer.replicator.start_client(2);
	world.join(1);
	CHECK(shots_played(world, other, 2, 30) == 0);
	REQUIRE(players(other.game.shown) == std::vector<net::PlayerId>{ 0, 2 });
	CHECK(other.game.shown[1].aim == leaving.game.aiming);
}

TEST_CASE("another player's aim reaches the game with its avatar, and each shot is played once", "[game][avatars]")
{
	World world(1);
	world.join(0);
	AvatarPeer& shooter = world.client(0);
	motion::AimSample aim;
	aim.ring = motion::Ring::trail;
	aim.coloured = true;
	aim.colour = { 1, 0, 0, 1 };
	aim.shots = 254;
	shooter.game.aiming = aim;
	// The count it is first shown with is taken as it is
	CHECK(shots_played(world, *world.host, 1, 30) == 0);
	auto& seen = world.host->game.shown;
	REQUIRE(seen.size() == 1);
	CHECK(seen[0].aim == aim);

	const auto shoot = [&](std::uint8_t shots)
	{
		shooter.game.aiming->shots = shots;
		shooter.game.aiming->hit = !shooter.game.aiming->hit;
		shooter.game.aiming->location.x += 100;
		return shots_played(world, *world.host, 1, 30);
	};
	CHECK(shoot(255) == 1);
	REQUIRE(seen.size() == 1);
	CHECK(seen[0].aim == shooter.game.aiming);
	CHECK(shots_played(world, *world.host, 1, 30) == 0); // the count stays
	CHECK(shoot(0) == 1); // around the wrap
	CHECK(shoot(2) == 1); // two within a round trip: the last
	shooter.game.aiming->ring = motion::Ring::off;
	CHECK(shots_played(world, *world.host, 1, 30) == 0);
	CHECK(seen[0].aim->ring == motion::Ring::off);

	// The other way round
	world.host->game.aiming = aim;
	world.run(30);
	REQUIRE(shooter.game.shown.size() == 1);
	CHECK(shooter.game.shown[0].aim == aim);
}

TEST_CASE("a shot plays when the count moves ahead, not when an older sample shows again", "[game][avatars]")
{
	std::optional<std::uint8_t> last;
	CHECK_FALSE(shot_due(last, 7)); // the first is taken as it is
	CHECK(last == 7);
	CHECK_FALSE(shot_due(last, 7));
	CHECK(shot_due(last, 8));
	// The playout delay grew: the sample before shows again, then this one again
	CHECK_FALSE(shot_due(last, 7));
	CHECK(last == 8);
	CHECK_FALSE(shot_due(last, 8));
	CHECK(shot_due(last, 10)); // two at once: one
	last = 255;
	CHECK(shot_due(last, 0)); // around the wrap
	CHECK_FALSE(shot_due(last, 255));
	CHECK(last == 0);
}

TEST_CASE("a rider is given no aim, and a player shown again takes the count it comes with", "[game][avatars]")
{
	World world(1);
	world.join(0);
	AvatarPeer& shooter = world.client(0);
	shooter.game.aiming = motion::AimSample{};
	shooter.game.aiming->ring = motion::Ring::on;
	CHECK(shots_played(world, *world.host, 1, 30) == 0);
	auto& seen = world.host->game.shown;

	// Riding Esquie: no aim and no shot, nor one after it for a count that moved meanwhile
	shooter.game.here = { 42, motion::Presence::riding };
	shooter.game.aiming->shots = 1;
	CHECK(shots_played(world, *world.host, 1, 30) == 0);
	REQUIRE(seen.size() == 1);
	CHECK_FALSE(seen[0].aim);
	shooter.game.here = { 42, motion::Presence::walking };
	CHECK(shots_played(world, *world.host, 1, 30) == 0);
	REQUIRE(seen.size() == 1);
	CHECK(seen[0].aim == shooter.game.aiming);

	// Another map, a shot there, back: the aim it last sent is kept over the buffer's clears, its count taken
	shooter.game.here = { 43, motion::Presence::walking };
	shooter.game.moving.location.x = 500;
	shooter.game.aiming->shots = 2;
	CHECK(shots_played(world, *world.host, 1, 30) == 0);
	CHECK(seen.empty());
	shooter.game.here = { 42, motion::Presence::walking };
	shooter.game.moving.location.x = 600;
	CHECK(shots_played(world, *world.host, 1, 30) == 0);
	REQUIRE(seen.size() == 1);
	CHECK(seen[0].aim == shooter.game.aiming);
	shooter.game.aiming->shots = 3;
	CHECK(shots_played(world, *world.host, 1, 30) == 1);
}

TEST_CASE("a client follows the host's map change", "[game][avatars]")
{
	World world;
	world.join(0);
	world.host->avatars.map_changed();
	world.run(1);
	CHECK(world.client(0).follows == 1);
}

TEST_CASE("hosts and guests can teleport to any other player on their map", "[game][avatars]")
{
	World world;
	world.join(0);
	world.join(1);
	auto& host = *world.host;
	auto& guest = world.client(0);
	auto& other = world.client(1);
	host.game.moving.location = { 120, 450, 700 };
	other.game.moving.location = { 4000, 100, 300 };
	other.game.here.state = motion::Presence::riding;
	world.run(30);
	CHECK(host.avatars.teleport_targets() == std::vector<net::PlayerId>{ 1, 2 });
	CHECK(guest.avatars.teleport_targets() == std::vector<net::PlayerId>{ 0, 2 });
	CHECK_FALSE(guest.avatars.teleport_to(1));
	CHECK(guest.avatars.teleport_to(0));
	CHECK(guest.game.moving.location == host.game.moving.location);
	CHECK(guest.avatars.teleport_to(2));
	CHECK(guest.game.moving.location == other.game.moving.location);
	CHECK(host.avatars.teleport_to(2));
	CHECK(host.game.moving.location == other.game.moving.location);
	CHECK(other.game.teleports == 0);
	world.run(3);
	CHECK(other.avatars.teleport_to(0));
	CHECK(other.game.moving.location == host.game.moving.location);
}

TEST_CASE("teleport uses the last real position and checks that the destination is still usable", "[game][avatars]")
{
	World world(1);
	world.join(0);
	auto& host = *world.host;
	auto& guest = world.client(0);
	guest.game.moving.location = { 900, 20, 50 };
	guest.game.moving.velocity.x = 100;
	world.run(30, 100'000);
	REQUIRE(host.avatars.teleport_to(1));
	CHECK(host.game.moving.location == guest.game.moving.location);
	SECTION("the local player changed map before the click ran")
	{
		host.game.here.map = 99;
	}
	SECTION("the friend left")
	{
		host.avatars.player_left(1);
	}
	SECTION("the friend changed map")
	{
		guest.game.here.map = 99;
		world.run(3);
	}
	SECTION("the friend is hidden")
	{
		guest.game.here = {};
		world.run(3);
	}
	SECTION("the player is watching")
	{
		host.game.walkable = Characters{ { "Frey" }, { "Frey" } };
		host.avatars.characters_changed();
		world.run(3);
		REQUIRE(guest.game.watching);
		CHECK(guest.avatars.teleport_targets().empty());
		CHECK_FALSE(guest.avatars.teleport_to(0));
	}
	SECTION("the friend is in the air")
	{
		guest.game.moving.movement_mode = 3;
		world.run(3);
	}
	SECTION("the position is invalid")
	{
		guest.game.moving.location.z = std::numeric_limits<float>::infinity();
		world.run(3);
	}
	SECTION("the engine refused the move")
	{
		host.game.can_move = false;
	}
	CHECK_FALSE(host.avatars.teleport_to(1));
	CHECK(host.game.teleports == 1);
}

TEST_CASE("abandoning a battle returns each guest to their own entry point once", "[game][avatars]")
{
	World world;
	world.join(0);
	world.join(1);
	auto& first = world.client(0);
	auto& second = world.client(1);
	first.game.moving.location = { 30'000, -50'000, 900 };
	first.game.moving.rotation.yaw = 75;
	second.game.moving.location = { 31'000, -50'000, 880 };
	const auto entry = first.game.moving;
	const auto other = second.game.moving;
	first.avatars.remember_battle_entry(false);
	second.game.here.state = motion::Presence::riding;
	second.avatars.remember_battle_entry(false);
	second.game.here.state = motion::Presence::walking;
	first.game.moving = {};
	second.game.moving = {};
	first.avatars.remember_battle_entry(true);
	first.avatars.abandoned();
	second.avatars.abandoned();
	first.game.here = {};
	first.avatars.restore_after_abandon();
	CHECK(first.game.teleports == 0);
	first.game.here = { 42, motion::Presence::walking };
	first.game.can_move = false;
	first.avatars.restore_after_abandon();
	CHECK(first.game.teleports == 0);
	first.game.can_move = true;
	first.avatars.restore_after_abandon();
	second.avatars.restore_after_abandon();
	first.avatars.restore_after_abandon();
	CHECK(first.game.moving.location == entry.location);
	CHECK(first.game.moving.rotation == entry.rotation);
	CHECK(second.game.moving.location == other.location);
	CHECK(first.game.teleports == 1);
	CHECK(second.game.teleports == 1);
	CHECK(world.host->game.teleports == 0);
}

TEST_CASE("a battle return cannot move a guest after a change of world or session", "[game][avatars]")
{
	World world(1);
	world.join(0);
	auto& guest = world.client(0);
	guest.game.moving.location = { 7000, 300, 20 };
	guest.avatars.remember_battle_entry(false);
	guest.game.moving.location = {};
	SECTION("a normal finish")
	{
		guest.avatars.restore_after_abandon();
	}
	SECTION("a change of map")
	{
		guest.avatars.abandoned();
		guest.game.here.map = 43;
	}
	SECTION("a new load on the same map")
	{
		guest.avatars.abandoned();
		guest.avatars.arrived(std::nullopt);
	}
	SECTION("disconnect")
	{
		guest.avatars.abandoned();
		guest.avatars.reset();
	}
	SECTION("a new battle")
	{
		guest.avatars.abandoned();
		guest.avatars.remember_battle_entry(false);
	}
	SECTION("the pawn came back too late")
	{
		guest.avatars.abandoned();
		world.clock += 16'000'000;
	}
	guest.avatars.restore_after_abandon();
	CHECK(guest.game.teleports == 0);
}

// A scene's own character
TEST_CASE("a client's scene swap stands in for its character on every machine until the scene ends", "[game][avatars]")
{
	World world;
	world.join(0);
	world.join(1);
	world.run(30);
	AvatarPeer& talker = world.client(0);
	REQUIRE(shown_as(*world.host, 1) == "Lune");

	// An NPC's forced character: the game activates it, and the mod lets it through
	talker.game.current = "Verso";
	talker.avatars.scene_swapped(Scene::dialogue, "Verso");
	world.run(30);
	CHECK(talker.avatars.walker() == "Verso");
	CHECK(talker.avatars.view().stand_in == "Verso");
	CHECK(talker.game.walked == std::vector<std::string>{ "Lune" });
	CHECK(shown_as(*world.host, 1) == "Verso");
	CHECK(shown_as(world.client(1), 1) == "Verso");
	const auto remotes = world.host->avatars.view().remotes;
	const auto row = std::ranges::find(remotes, net::PlayerId{ 1 }, &Avatars::RemoteView::player);
	REQUIRE(row != remotes.end());
	CHECK(row->stand_in == "Verso");
	// The roster keeps its own
	CHECK(world.host->avatars.view().roster.at(1) == "Lune");
	CHECK(world.client(1).avatars.view().roster.at(1) == "Lune");

	talker.avatars.scene_ended(Scene::dialogue);
	CHECK_FALSE(talker.avatars.standing_in());
	CHECK(talker.game.walked == std::vector<std::string>{ "Lune", "Lune" });
	world.run(30);
	CHECK(talker.game.walked.size() == 2);
	// Its stream empty again: its own character
	CHECK(shown_as(*world.host, 1) == "Lune");
	CHECK(shown_as(world.client(1), 1) == "Lune");
}

TEST_CASE("the host's scene swap to a client's character leaves the roster and that client alone", "[game][avatars]")
{
	World world(1);
	world.join(0);
	world.run(30);
	REQUIRE(world.client(0).avatars.own() == "Lune");

	// A dialogue forces Lune: the post hook passes the game's activation on, which is no choice of the host's
	world.host->game.current = "Lune";
	world.host->avatars.scene_swapped(Scene::dialogue, "Lune");
	world.host->avatars.host_activated("Lune");
	world.run(30);
	CHECK(world.host->avatars.own() == "Frey");
	CHECK(world.host->avatars.view().owned.at(1) == std::vector<std::string>{ "Lune" });
	CHECK(world.client(0).avatars.own() == "Lune");
	CHECK(world.client(0).game.walked == std::vector<std::string>{ "Lune" });
	// Two players as Lune for the scene's time
	CHECK(shown_as(world.client(0), 0) == "Lune");

	world.host->avatars.scene_ended(Scene::dialogue);
	CHECK(world.host->game.walked == std::vector<std::string>{ "Frey" });
	world.run(30);
	CHECK(shown_as(world.client(0), 0) == "Frey");
	CHECK(world.client(0).avatars.own() == "Lune");
}

TEST_CASE(
	"a cinematic inside a dialogue keeps the stand-in, the last swap's, until the dialogue ends", "[game][avatars]")
{
	World world(1);
	world.join(0);
	AvatarPeer& talker = world.client(0);
	talker.avatars.scene_swapped(Scene::dialogue, "Verso");
	talker.avatars.scene_swapped(Scene::cinematic, "Sciel");
	CHECK(talker.avatars.walker() == "Sciel");
	talker.avatars.scene_ended(Scene::cinematic);
	world.run(30);
	CHECK(talker.avatars.walker() == "Sciel");
	CHECK(shown_as(*world.host, 1) == "Sciel");
	CHECK(talker.game.walked == std::vector<std::string>{ "Lune" });
	// The end of a scene that swapped nothing ends nothing
	talker.avatars.scene_ended(Scene::cinematic);
	CHECK(talker.avatars.standing_in());
	talker.avatars.scene_ended(Scene::dialogue);
	CHECK(talker.avatars.walker() == "Lune");
	CHECK(talker.game.walked == std::vector<std::string>{ "Lune", "Lune" });

	// A stand-in equal to its own walks nothing at the end
	talker.avatars.scene_swapped(Scene::cinematic, "Lune");
	talker.avatars.scene_ended(Scene::cinematic);
	world.run(30);
	CHECK(talker.game.walked.size() == 2);
}

TEST_CASE("an assignment during a scene waits for the scene's end", "[game][avatars]")
{
	World world(1);
	world.join(0);
	AvatarPeer& talker = world.client(0);
	talker.avatars.scene_swapped(Scene::dialogue, "Verso");
	world.host->avatars.scene_swapped(Scene::cinematic, "Sciel");
	// The host takes the client's Lune, so the client gets Maelle; then the host switches to Lune
	world.host->avatars.reassign(0, "Lune");
	world.host->avatars.switch_pressed();
	world.run(30);
	CHECK(talker.avatars.own() == "Maelle");
	CHECK(world.host->avatars.own() == "Lune");
	CHECK(talker.game.walked == std::vector<std::string>{ "Lune" });
	CHECK(world.host->game.walked.empty());
	CHECK(shown_as(*world.host, 1) == "Verso");
	CHECK(shown_as(talker, 0) == "Sciel");

	talker.avatars.scene_ended(Scene::dialogue);
	world.host->avatars.scene_ended(Scene::cinematic);
	CHECK(talker.game.walked == std::vector<std::string>{ "Lune", "Maelle" });
	CHECK(world.host->game.walked == std::vector<std::string>{ "Lune" });
	world.run(30);
	CHECK(talker.game.walked.size() == 2);
	CHECK(shown_as(*world.host, 1) == "Maelle");
	CHECK(shown_as(talker, 0) == "Lune");
}

TEST_CASE("a client's load ends its scene with no walk; the host's arrival ends its own with a walk", "[game][avatars]")
{
	World world(1);
	world.join(0);
	AvatarPeer& client = world.client(0);
	client.avatars.scene_swapped(Scene::dialogue, "Verso");
	world.run(30);
	REQUIRE(shown_as(*world.host, 1) == "Verso");
	client.avatars.set_in_game(false);
	CHECK_FALSE(client.avatars.standing_in());
	CHECK(client.game.walked == std::vector<std::string>{ "Lune" });
	// Out of the game a swap is no stand-in
	client.avatars.scene_swapped(Scene::cinematic, "Sciel");
	CHECK_FALSE(client.avatars.standing_in());
	client.avatars.set_in_game(true);
	world.run(30);
	CHECK(client.avatars.walker() == "Lune");
	CHECK(shown_as(*world.host, 1) == "Lune");

	// The host's new pawn activated the stand-in its GameInstance kept
	world.host->avatars.scene_swapped(Scene::dialogue, "Sciel");
	world.host->avatars.arrived(std::nullopt);
	CHECK_FALSE(world.host->avatars.standing_in());
	CHECK(world.host->game.walked == std::vector<std::string>{ "Frey" });
	world.host->avatars.arrived(std::nullopt);
	CHECK(world.host->game.walked.size() == 1);
}

// The camp's own character
TEST_CASE("in the camp a client stands in as the camp's character on every machine until it arrives elsewhere",
	"[game][avatars]")
{
	World world(1);
	world.join(0);
	world.run(30);
	AvatarPeer& client = world.client(0);
	REQUIRE(client.avatars.own() == "Lune");

	// Its pawn's pick, which its game then activates; the camp's own arrival keeps it
	client.avatars.camp("Frey");
	client.game.current = "Frey";
	client.avatars.arrived("Frey");
	world.run(30);
	CHECK(client.avatars.walker() == "Frey");
	CHECK(client.avatars.view().stand_in == "Frey");
	CHECK(client.game.walked == std::vector<std::string>{ "Lune" });
	CHECK(shown_as(*world.host, 1) == "Frey");
	CHECK(world.host->avatars.view().roster.at(1) == "Lune");
	CHECK(client.avatars.own() == "Lune");

	// A load in the camp arriving before its new pawn's pick keeps it
	client.avatars.arrived("");
	CHECK(client.avatars.walker() == "Frey");
	CHECK(client.game.walked.size() == 1);

	client.avatars.arrived(std::nullopt);
	CHECK(client.game.walked == std::vector<std::string>{ "Lune", "Lune" });
	world.run(30);
	CHECK(client.game.walked.size() == 2);
	CHECK(client.avatars.walker() == "Lune");
	CHECK(shown_as(*world.host, 1) == "Lune");
}

TEST_CASE("the host's camp pick takes no player's character and lasts through the camp's arrival", "[game][avatars]")
{
	World world(1);
	world.join(0);
	world.run(30);
	REQUIRE(world.client(0).avatars.own() == "Lune");
	const std::size_t walks = world.host->game.walked.size();

	// The pick is the client's character (in the game Frey, which a client may have): the host's new pawn picks it and
	// activates it before the arrival
	world.host->avatars.camp("Lune");
	world.host->game.current = "Lune";
	world.host->avatars.host_activated("Lune");
	world.host->avatars.arrived("Lune");
	world.run(30);
	CHECK(world.host->avatars.own() == "Frey");
	CHECK(world.client(0).avatars.own() == "Lune");
	CHECK(world.client(0).game.walked == std::vector<std::string>{ "Lune" });
	CHECK(world.host->game.walked.size() == walks);
	CHECK(shown_as(world.client(0), 0) == "Lune");

	// Out of the camp: its new pawn activates the GameInstance's Lune, still the stand-in's, then the arrival
	world.host->avatars.host_activated("Lune");
	world.host->avatars.arrived(std::nullopt);
	CHECK(world.host->game.walked.back() == "Frey");
	world.run(30);
	CHECK(world.client(0).avatars.own() == "Lune");
	CHECK(shown_as(world.client(0), 0) == "Frey");
}

TEST_CASE(
	"a scene in the camp ends on the camp's character, and an assignment waits for the camp's end", "[game][avatars]")
{
	World world(1);
	world.join(0);
	world.run(30);
	AvatarPeer& client = world.client(0);
	client.avatars.camp("Frey");
	client.avatars.scene_swapped(Scene::dialogue, "Verso");
	world.run(30);
	CHECK(shown_as(*world.host, 1) == "Verso");
	client.avatars.scene_ended(Scene::dialogue);
	CHECK(client.game.walked == std::vector<std::string>{ "Lune", "Frey" });
	world.run(30);
	CHECK(shown_as(*world.host, 1) == "Frey");

	// The host takes the client's Lune, so the client gets Maelle
	world.host->avatars.reassign(0, "Lune");
	world.run(30);
	CHECK(client.avatars.own() == "Maelle");
	CHECK(client.game.walked.size() == 2);
	CHECK(shown_as(*world.host, 1) == "Frey");
	client.avatars.arrived(std::nullopt);
	CHECK(client.game.walked.back() == "Maelle");
	world.run(30);
	CHECK(shown_as(*world.host, 1) == "Maelle");
}

TEST_CASE("a client's load into the camp keeps the stand-in its pawn's pick set; a watcher has none", "[game][avatars]")
{
	World world(1);
	world.join(0);
	world.run(30);
	AvatarPeer& client = world.client(0);
	client.avatars.set_in_game(false);
	client.avatars.camp("Frey");
	client.avatars.arrived("Frey");
	client.avatars.set_in_game(true);
	world.run(30);
	CHECK(client.avatars.walker() == "Frey");
	CHECK(client.game.walked.back() == "Frey");
	CHECK(shown_as(*world.host, 1) == "Frey");
	CHECK(world.host->avatars.view().roster.at(1) == "Lune");

	World watched(1);
	watched.host->game.walkable = Characters{ { "Frey" }, { "Frey" } };
	watched.host->avatars.characters_changed();
	watched.join(0);
	watched.run(30);
	AvatarPeer& watcher = watched.client(0);
	REQUIRE(watcher.game.watching);
	watcher.avatars.camp("Frey");
	watcher.avatars.arrived("Frey");
	watched.run(30);
	CHECK_FALSE(watcher.avatars.walker());
	CHECK(watcher.avatars.view().stand_in.empty());
	CHECK(watcher.game.walked.empty());
	watcher.avatars.arrived(std::nullopt);
	CHECK(watcher.game.walked.empty());
}

TEST_CASE("out of the camp each new pawn's pick is its player's own character, with no second walk", "[game][avatars]")
{
	World world(1);
	world.join(0);
	world.run(30);
	AvatarPeer& client = world.client(0);
	client.avatars.camp("Frey");
	client.avatars.arrived("Frey");
	world.host->avatars.camp("Lune");
	world.host->avatars.host_activated("Lune");
	world.host->avatars.arrived("Lune");
	world.run(30);
	const std::size_t host_walks = world.host->game.walked.size();
	const std::size_t client_walks = client.game.walked.size();

	// The next level's pick, before its activation; the host's GameInstance still names the camp's character
	CHECK(world.host->avatars.camp_left() == "Frey");
	world.host->avatars.host_activated("Frey");
	world.host->avatars.arrived(std::nullopt);
	CHECK(client.avatars.camp_left() == "Lune");
	CHECK_FALSE(client.avatars.camp_left());
	client.avatars.arrived(std::nullopt);
	world.run(30);
	CHECK(world.host->game.walked.size() == host_walks);
	CHECK(client.game.walked.size() == client_walks);
	CHECK(world.host->avatars.own() == "Frey");
	CHECK(client.avatars.own() == "Lune");
	CHECK(shown_as(client, 0) == "Frey");
	CHECK(shown_as(*world.host, 1) == "Lune");

	// A scene standing then: the game activates the scene's, and the arrival walks back
	client.avatars.camp("Frey");
	client.avatars.scene_swapped(Scene::dialogue, "Verso");
	CHECK_FALSE(client.avatars.camp_left());
	client.avatars.arrived(std::nullopt);
	CHECK(client.game.walked.back() == "Lune");
}

TEST_CASE("a watcher's scene swap puts nothing back and shows nowhere", "[game][avatars]")
{
	World world(1);
	world.host->game.walkable = Characters{ { "Frey" }, { "Frey" } };
	world.host->avatars.characters_changed();
	world.join(0);
	world.run(30);
	AvatarPeer& watcher = world.client(0);
	REQUIRE(watcher.game.watching);

	// A copy of the host's cinematic, with its character for after
	watcher.avatars.scene_swapped(Scene::cinematic, "Lune");
	world.run(30);
	CHECK(world.host->game.shown.empty());
	watcher.avatars.scene_ended(Scene::cinematic);
	world.run(30);
	CHECK(watcher.game.walked.empty());
	CHECK(watcher.game.watching);
}

TEST_CASE("another player's Esquie splashes while it swims, and is wet only after a flight down into the sea",
	"[game][avatars]")
{
	using enum motion::RiderMode;
	constexpr std::uint8_t walking = 1;
	constexpr std::uint8_t falling = 3;
	constexpr std::uint8_t flying = 5;
	RiderLook look;
	std::optional<motion::RiderMode> was;
	const auto tick = [&](motion::RiderMode mode, std::uint8_t movement)
	{
		look = next_look(look, was, mode, movement);
		was = mode;
		return look;
	};

	// One that appears swimming starts dry
	CHECK(tick(boat, walking) == RiderLook{ true, false, false });
	// Walking out of the sea, then back in: a splash, still dry
	CHECK(tick(normal, walking) == RiderLook{});
	CHECK(tick(boat, walking) == RiderLook{ true, false, false });

	// Flying off, then down into the sea: no splash in the air, wet as it touches the water
	CHECK(tick(fly, flying) == RiderLook{});
	CHECK(tick(boat, falling) == RiderLook{ false, false, true });
	CHECK(tick(boat, falling) == RiderLook{ false, false, true });
	CHECK(tick(boat, walking) == RiderLook{ true, true, false });
	// A fall inside the boat mode stops the splash but keeps it wet
	CHECK(tick(boat, falling) == RiderLook{ false, true, false });
	CHECK(tick(boat, walking) == RiderLook{ true, true, false });
	// Leaving the sea dries it
	CHECK(tick(normal, walking) == RiderLook{});

	// A flight down onto land: neither
	tick(fly, flying);
	CHECK(tick(normal, falling) == RiderLook{});
	CHECK(tick(normal, walking) == RiderLook{});
	// Taking off from the sea, wet: dry in the air
	tick(fly, flying);
	tick(boat, falling);
	REQUIRE(tick(boat, walking).wet);
	CHECK(tick(fly, flying) == RiderLook{});
}

TEST_CASE("a name tag is full up to 30 m and gone from 60 m on", "[game][avatars]")
{
	CHECK(name_tag_opacity(0) == 1.0f);
	CHECK(name_tag_opacity(30) == 1.0f);
	CHECK(name_tag_opacity(45) == 0.5f);
	CHECK(name_tag_opacity(60) == 0.0f);
	CHECK(name_tag_opacity(250) == 0.0f);
}

TEST_CASE(
	"a name tag shows with its body, under no menu, named and near, each call only when it changes", "[game][avatars]")
{
	NameTagState applied;
	const std::string bea = "Bea";
	const auto tick = [&](bool body_shown, bool menu_open, double distance_m, const std::string* name)
	{
		const NameTagState calls = name_tag_calls(applied, body_shown, menu_open, distance_m, name);
		applied.text = calls.text ? calls.text : applied.text;
		applied.opacity = calls.opacity ? calls.opacity : applied.opacity;
		applied.visible = calls.visible ? calls.visible : applied.visible;
		return calls;
	};

	// A new tag gets its text and opacity before it shows; then nothing while nothing changes
	CHECK(tick(true, false, 10, &bea) == NameTagState{ "Bea", 1.0f, true });
	CHECK(tick(true, false, 12, &bea) == NameTagState{});
	// Fading, then a new name
	CHECK(tick(true, false, 45, &bea) == NameTagState{ std::nullopt, 0.5f, std::nullopt });
	const std::string cid = "Cid";
	CHECK(tick(true, false, 45, &cid) == NameTagState{ "Cid", std::nullopt, std::nullopt });

	// Hidden under a menu, a hidden body, past 60 m and with no name; a hidden tag keeps its text and opacity
	CHECK(tick(true, true, 10, &bea) == NameTagState{ std::nullopt, std::nullopt, false });
	CHECK(tick(true, true, 10, &bea) == NameTagState{});
	CHECK(tick(true, false, 10, &bea) == NameTagState{ "Bea", 1.0f, true });
	CHECK(tick(false, false, 10, &bea) == NameTagState{ std::nullopt, std::nullopt, false });
	CHECK(tick(true, false, 10, &bea) == NameTagState{ std::nullopt, std::nullopt, true });
	CHECK(tick(true, false, 60, &bea) == NameTagState{ std::nullopt, std::nullopt, false });
	CHECK(tick(true, false, 59, &bea) == NameTagState{ std::nullopt, name_tag_opacity(59), true });
	CHECK(tick(true, false, 59, nullptr) == NameTagState{ std::nullopt, std::nullopt, false });

	// A new tag whose body is not shown is only hidden
	applied = {};
	CHECK(tick(false, false, 10, &bea) == NameTagState{ std::nullopt, std::nullopt, false });

	// One made collapsed asks nothing while hidden, and its text and opacity before it shows
	applied = NameTagState{ std::nullopt, std::nullopt, false };
	CHECK(tick(false, false, 10, &bea) == NameTagState{});
	CHECK(tick(true, false, 10, nullptr) == NameTagState{});
	CHECK(tick(true, false, 10, &bea) == NameTagState{ "Bea", 1.0f, true });
}
