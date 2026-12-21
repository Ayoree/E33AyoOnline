// The breaks and hits sent by their target and replayed on the other machines.
#include "replication_harness.hpp"

#include "world_hits.hpp"

#include <e33/net/serialize.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

using namespace e33::game;
using e33::tests::Peer;
using e33::tests::Star;
namespace net = e33::net;

namespace
{

class FakeHitGame final : public WorldHitGame
{
public:
	Replayed replay(const WorldHit& hit) override
	{
		replayed.push_back(hit);
		if (answer)
		{
			return *answer;
		}
		if (during)
		{
			during(hit);
		}
		if (!loaded.contains(hit.target))
		{
			return Replayed::not_loaded;
		}
		return broken.insert(hit.target).second ? Replayed::done : Replayed::broken;
	}

	std::set<NetId> loaded;
	std::set<NetId> broken; // broken here, by a replay or the machine's own hit
	std::vector<WorldHit> replayed;
	std::function<void(const WorldHit&)> during; // the target's hooks, which run within the replay's call
	std::optional<Replayed> answer; // every replay's, when set
};

struct HitPeer
{
	HitPeer(Peer& peer, std::vector<net::PlayerId>& in_game)
		: peer(peer), hits(peer.replicator, game,
						  { .clients_in_game = [&in_game]
							  {
								  return in_game;
							  } })
	{
		peer.replicator.add(hits);
	}

	// This machine's own hit: the target's pre and post hooks around its own break
	void hit(const WorldHit& hit)
	{
		game.broken.insert(hit.target);
		hits.started(hit);
		hits.ended();
	}
	[[nodiscard]] WorldHits::KindCounts counts(WorldHit::Kind kind) const
	{
		return hits.view().kinds[static_cast<std::size_t>(kind) - 1];
	}

	Peer& peer;
	FakeHitGame game;
	WorldHits hits;
};

struct World
{
	explicit World(int clients = 2) : star(clients), host(std::make_unique<HitPeer>(star.host, in_game))
	{
		for (int i = 0; i < clients; ++i)
		{
			this->clients.push_back(std::make_unique<HitPeer>(star.client(i), in_game));
		}
		host->hits.set_in_game(true);
	}

	HitPeer& client(int index)
	{
		return *clients[static_cast<std::size_t>(index)];
	}

	void join(int index)
	{
		HitPeer& peer = client(index);
		star.join(peer.peer);
		in_game.push_back(peer.peer.id);
		peer.hits.set_in_game(true);
	}

	void settle(int ticks = 4)
	{
		for (int i = 0; i < ticks; ++i)
		{
			clock += 16'000;
			star.tick(clock);
			star.deliver();
		}
	}

	std::uint64_t clock = 1'000'000;
	std::vector<net::PlayerId> in_game;
	Star star;
	std::unique_ptr<HitPeer> host;
	std::vector<std::unique_ptr<HitPeer>> clients;
};

NetId target(std::wstring_view name)
{
	return placed_id(
		std::wstring(L"/Game/Levels/SpringMeadows/SpringMeadows.SpringMeadows:PersistentLevel.") + std::wstring(name));
}

WorldHit make(WorldHit::Kind kind, NetId target, std::array<float, 3> point = {}, std::array<float, 3> rotation = {},
	bool disabled = false)
{
	return { .kind = kind, .target = target, .point = point, .rotation = rotation, .disabled = disabled };
}

WorldHit boulder()
{
	return make(WorldHit::Kind::damage, target(L"BP_BoulderBreak_Lvl1_C_1"), { 1, 2, 3 });
}

WorldHit barrel(std::wstring_view name = L"BP_Barrel_C_1")
{
	return make(WorldHit::Kind::prop, target(name), { 4, 5, 6 }, { 0, 90, 0 });
}

WorldHit coral()
{
	return make(WorldHit::Kind::obstacle, target(L"BP_CoralDeepWater_C_1"));
}

WorldHit maelle_runs()
{
	return { .kind = WorldHit::Kind::animation,
		.path = "/Game/Levels/Lumiere/GameActions/ACT01/DA_GA_MULTI_MaelleIntro_1.DA_GA_MULTI_MaelleIntro_1."
				"BP_GameAction_PlayCharacterAnimation_C_0" };
}

WorldHit maelle_calls()
{
	return { .kind = WorldHit::Kind::bark,
		.path = "/Game/Narrative/InWorldDialogue/Data/Lumiere/DA_IWD_LuMaelleA.DA_IWD_LuMaelleA" };
}

} // namespace

TEST_CASE("each break and hit round-trips; a malformed one is refused", "[game][hits]")
{
	const WorldHit hits[]{ boulder(), barrel(), make(WorldHit::Kind::crush, target(L"Floor")),
		make(WorldHit::Kind::aim, target(L"Jar"), { 7, 8, 9 }, {}, true), coral(), maelle_runs(), maelle_calls() };
	for (const WorldHit& hit : hits)
	{
		const std::vector<std::byte> bytes = encode(hit);
		CHECK(decode_hit(static_cast<std::uint8_t>(hit.kind), bytes) == hit);
		std::vector<std::byte> longer = bytes;
		longer.push_back(std::byte{ 0 });
		CHECK_FALSE(decode_hit(static_cast<std::uint8_t>(hit.kind), longer));
		CHECK_FALSE(decode_hit(static_cast<std::uint8_t>(hit.kind), std::span(bytes).first(bytes.size() - 1)));
	}
	CHECK_FALSE(decode_hit(0, encode(boulder())));
	CHECK_FALSE(decode_hit(8, encode(coral())));
	// An animation and a bark name their object, never an empty or overlong one
	std::vector<std::byte> overlong;
	e33::net::Writer writer(overlong);
	writer.string(std::string(WorldHit::max_path_bytes + 1, 'a'), WorldHit::max_path_bytes + 1);
	for (const WorldHit& named : { maelle_runs(), maelle_calls() })
	{
		const auto type = static_cast<std::uint8_t>(named.kind);
		CHECK_FALSE(decode_hit(type, encode(coral())));
		WorldHit nameless = named;
		nameless.path.clear();
		CHECK_FALSE(decode_hit(type, encode(nameless)));
		CHECK_FALSE(decode_hit(type, overlong));
	}
	// A crush of an ID no level placed
	CHECK_FALSE(decode_hit(3, encode(make(WorldHit::Kind::crush, NetId{ Kind::player, 1 }))));
	std::vector<std::byte> disabled = encode(hits[3]);
	disabled.back() = std::byte{ 2 };
	CHECK_FALSE(decode_hit(4, disabled));
}

TEST_CASE("a hit is replayed on every other machine, not on its own", "[game][hits]")
{
	World world(2);
	world.join(0);
	world.join(1);
	for (HitPeer* peer : { world.host.get(), &world.client(0), &world.client(1) })
	{
		peer->game.loaded = { boulder().target, barrel().target };
	}

	SECTION("a client's")
	{
		world.client(0).hit(boulder());
		world.settle();
		CHECK(world.client(0).counts(WorldHit::Kind::damage).sent == 1);
		CHECK(world.client(0).game.replayed.empty());
		REQUIRE(world.host->game.replayed.size() == 1);
		CHECK(world.host->game.replayed[0] == boulder());
		CHECK(world.client(1).game.replayed == world.host->game.replayed);
		CHECK(world.host->counts(WorldHit::Kind::damage).replayed == 1);
		CHECK(world.client(1).counts(WorldHit::Kind::damage).replayed == 1);
	}
	SECTION("the host's")
	{
		world.host->hit(barrel());
		world.settle();
		CHECK(world.host->counts(WorldHit::Kind::prop).sent == 1);
		CHECK(world.host->game.replayed.empty());
		CHECK(world.client(0).game.replayed.size() == 1);
		CHECK(world.client(1).game.replayed.size() == 1);
	}
}

TEST_CASE("a hit is skipped where its target is not loaded or broken already", "[game][hits]")
{
	World world(2);
	world.join(0);
	world.join(1);
	world.host->game.loaded = { barrel().target };
	world.client(1).game.loaded = { barrel().target };
	world.client(1).game.broken = { barrel().target };

	world.client(0).hit(barrel());
	world.settle();
	CHECK(world.host->counts(WorldHit::Kind::prop).replayed == 1);
	CHECK(world.client(1).counts(WorldHit::Kind::prop).broken == 1);
	CHECK(world.client(1).counts(WorldHit::Kind::prop).replayed == 0);

	world.client(0).hit(boulder());
	world.settle();
	CHECK(world.host->counts(WorldHit::Kind::damage).not_loaded == 1);
	CHECK(world.client(1).counts(WorldHit::Kind::damage).not_loaded == 1);
}

TEST_CASE("a replay and an inner hit send nothing", "[game][hits]")
{
	World world(2);
	world.join(0);
	world.join(1);
	for (HitPeer* peer : { world.host.get(), &world.client(0), &world.client(1) })
	{
		peer->game.loaded = { barrel(L"BP_Barrel_C_1").target, barrel(L"BP_Barrel_C_2").target };
		// The replayed prop's own call, and another prop's within it, through their hooks
		peer->game.during = [peer](const WorldHit& hit)
		{
			peer->hits.started(hit);
			peer->hits.started(barrel(L"BP_Barrel_C_2"));
			peer->hits.ended();
			peer->hits.ended();
		};
	}

	SECTION("a replay")
	{
		world.client(0).hit(barrel());
		world.settle();
		CHECK(world.host->counts(WorldHit::Kind::prop).sent == 0);
		CHECK(world.client(1).counts(WorldHit::Kind::prop).sent == 0);
		CHECK(world.client(0).game.replayed.empty());
		CHECK(world.client(1).game.replayed.size() == 1);
	}
	SECTION("an inner hit")
	{
		HitPeer& breaker = world.client(0);
		breaker.hits.started(barrel());
		breaker.hits.started(barrel(L"BP_Barrel_C_2"));
		breaker.hits.ended();
		breaker.hits.ended();
		// The next outermost one is sent again
		breaker.hit(boulder());
		world.settle();
		CHECK(breaker.counts(WorldHit::Kind::prop).sent == 1);
		CHECK(breaker.counts(WorldHit::Kind::damage).sent == 1);
		REQUIRE(world.host->game.replayed.size() == 2);
		CHECK(world.host->game.replayed[0] == barrel());
		CHECK(world.host->game.replayed[1] == boulder());
	}
}

TEST_CASE("an obstacle's break, told at its overlap's end, is sent then and replayed elsewhere", "[game][hits]")
{
	World world(2);
	world.join(0);
	world.join(1);
	for (HitPeer* peer : { world.host.get(), &world.client(0), &world.client(1) })
	{
		peer->game.loaded = { coral().target };
	}
	HitPeer& rider = world.client(0);

	SECTION("an overlap that broke it")
	{
		rider.hits.started(std::nullopt);
		rider.hits.ended(coral());
		world.settle();
		CHECK(rider.counts(WorldHit::Kind::obstacle).sent == 1);
		CHECK(rider.game.replayed.empty());
		CHECK(world.host->game.replayed == std::vector{ coral() });
		CHECK(world.client(1).game.replayed == std::vector{ coral() });
		CHECK(world.client(1).counts(WorldHit::Kind::obstacle).replayed == 1);
	}
	SECTION("one that did not, and one inside another target's call")
	{
		rider.hits.started(std::nullopt);
		rider.hits.ended();
		rider.hits.started(boulder());
		rider.hits.started(std::nullopt);
		rider.hits.ended(coral());
		rider.hits.ended();
		world.settle();
		CHECK(rider.counts(WorldHit::Kind::obstacle).sent == 0);
		CHECK(world.host->game.replayed == std::vector{ boulder() });
	}
	SECTION("the replay's own overlap")
	{
		for (HitPeer* peer : { world.host.get(), &world.client(1) })
		{
			peer->game.during = [peer](const WorldHit& hit)
			{
				peer->hits.started(std::nullopt);
				peer->hits.ended(hit);
			};
		}
		rider.hits.started(std::nullopt);
		rider.hits.ended(coral());
		world.settle();
		CHECK(world.host->counts(WorldHit::Kind::obstacle).sent == 0);
		CHECK(world.client(1).counts(WorldHit::Kind::obstacle).sent == 0);
		CHECK(world.client(1).game.replayed.size() == 1);
	}
}

TEST_CASE("a character animation a game action started is run again on every other machine", "[game][hits]")
{
	World world(2);
	world.join(0);
	world.join(1);
	for (HitPeer* peer : { world.host.get(), &world.client(0), &world.client(1) })
	{
		// Its game action is found by its path, with no target
		peer->game.loaded = { NetId{} };
		// The replay runs the game action, whose instance's hooks fire again
		peer->game.during = [peer](const WorldHit& hit)
		{
			peer->hits.started(hit);
			peer->hits.ended();
		};
	}

	SECTION("the host's, for the client that watches it")
	{
		world.host->hits.started(maelle_runs());
		world.host->hits.ended();
		world.settle();
		CHECK(world.host->counts(WorldHit::Kind::animation).sent == 1);
		CHECK(world.host->game.replayed.empty());
		CHECK(world.client(0).game.replayed == std::vector{ maelle_runs() });
		CHECK(world.client(1).game.replayed == std::vector{ maelle_runs() });
		CHECK(world.client(0).counts(WorldHit::Kind::animation).replayed == 1);
		CHECK(world.client(0).counts(WorldHit::Kind::animation).sent == 0);
	}
	SECTION("a client's, through the host")
	{
		world.client(1).hits.started(maelle_runs());
		world.client(1).hits.ended();
		world.settle();
		CHECK(world.host->game.replayed == std::vector{ maelle_runs() });
		CHECK(world.client(0).game.replayed == std::vector{ maelle_runs() });
		CHECK(world.client(1).game.replayed.empty());
		CHECK(world.host->counts(WorldHit::Kind::animation).sent == 0);
	}
	SECTION("one whose game action is not loaded here")
	{
		world.client(0).game.loaded.clear();
		world.host->hits.started(maelle_runs());
		world.host->hits.ended();
		world.settle();
		CHECK(world.client(0).counts(WorldHit::Kind::animation).not_loaded == 1);
		CHECK(world.client(1).counts(WorldHit::Kind::animation).replayed == 1);
	}
}

TEST_CASE("a bark that started here starts on every other machine that can show it", "[game][hits]")
{
	World world(2);
	world.join(0);
	world.join(1);
	for (HitPeer* peer : { world.host.get(), &world.client(0), &world.client(1) })
	{
		peer->game.loaded = { NetId{} };
		// The replay starts it through the same function, whose hooks tell its start at their end
		peer->game.during = [peer](const WorldHit& hit)
		{
			peer->hits.started(std::nullopt);
			peer->hits.ended(hit);
		};
	}
	const auto bark = [](HitPeer& peer, std::optional<WorldHit> started)
	{
		peer.hits.started(std::nullopt);
		peer.hits.ended(std::move(started));
	};

	SECTION("a client's, through the host, and one that started nothing")
	{
		bark(world.client(0), maelle_calls());
		bark(world.client(0), std::nullopt);
		world.settle();
		CHECK(world.client(0).counts(WorldHit::Kind::bark).sent == 1);
		CHECK(world.client(0).game.replayed.empty());
		CHECK(world.host->game.replayed == std::vector{ maelle_calls() });
		CHECK(world.client(1).game.replayed == std::vector{ maelle_calls() });
		CHECK(world.host->counts(WorldHit::Kind::bark).sent == 0);
		CHECK(world.client(1).counts(WorldHit::Kind::bark).replayed == 1);
	}
	SECTION("not on a machine in a battle, a dialogue or a cinematic")
	{
		world.client(1).game.answer = WorldHitGame::Replayed::busy;
		bark(*world.host, maelle_calls());
		world.settle();
		CHECK(world.client(0).counts(WorldHit::Kind::bark).replayed == 1);
		CHECK(world.client(1).counts(WorldHit::Kind::bark).busy == 1);
		CHECK(world.client(1).counts(WorldHit::Kind::bark).replayed == 0);
	}
	SECTION("one loaded first: the game's start once loaded is the replay's")
	{
		world.client(0).game.answer = WorldHitGame::Replayed::loading;
		bark(*world.host, maelle_calls());
		world.settle();
		CHECK(world.client(0).counts(WorldHit::Kind::bark).replayed == 1);
		bark(world.client(0), maelle_calls());
		world.settle();
		CHECK(world.client(0).counts(WorldHit::Kind::bark).sent == 0);
		CHECK(world.host->game.replayed.empty());
		// Its own next start of it is its own
		bark(world.client(0), maelle_calls());
		world.settle();
		CHECK(world.client(0).counts(WorldHit::Kind::bark).sent == 1);
		CHECK(world.host->game.replayed == std::vector{ maelle_calls() });
	}
}

TEST_CASE("a client out of the host's game sends no hit, and the host takes none from it", "[game][hits]")
{
	World world(1);
	world.join(0);
	world.host->game.loaded = { boulder().target };

	world.client(0).hits.set_in_game(false);
	world.client(0).hit(boulder());
	world.settle();
	CHECK(world.client(0).counts(WorldHit::Kind::damage).sent == 0);

	// One in flight while the host takes it out of its game
	world.client(0).hits.set_in_game(true);
	world.client(0).hit(boulder());
	world.in_game.clear();
	world.settle();
	CHECK(world.client(0).counts(WorldHit::Kind::damage).sent == 1);
	CHECK(world.host->game.replayed.empty());
}

TEST_CASE("a malformed hit message is dropped", "[game][hits]")
{
	World world(1);
	world.join(0);
	world.star.client(0).replicator.request(world.client(0).hits, 1, e33::tests::bytes_of({ 5 }));
	world.star.client(0).replicator.request(world.client(0).hits, 9, {});
	world.settle();
	CHECK(world.host->hits.view().malformed == 2);
	CHECK(world.host->game.replayed.empty());
}
