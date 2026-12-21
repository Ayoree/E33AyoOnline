// The world enemies' drivers, takes, stuns and stream over an in-memory host and clients.
#include "replication_harness.hpp"

#include "world_enemies.hpp"

#include <e33/core/perf.hpp>
#include <e33/net/serialize.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

using namespace e33::game;
using Catch::Approx;
using e33::tests::Peer;
using e33::tests::Star;
namespace net = e33::net;

namespace
{

constexpr std::uint64_t ms = 1000;

class FakeEnemyGame final : public WorldEnemyGame
{
public:
	std::optional<motion::EnemyRead> sample(NetId enemy) override
	{
		const auto found = current.find(enemy);
		if (found == current.end())
		{
			return std::nullopt;
		}
		const auto every = moves_every_us.find(enemy);
		return motion::EnemyRead{ found->second, every != moves_every_us.end() ? every->second : 0,
			!unanimated.contains(enemy) };
	}
	void show(NetId enemy, const motion::EnemySample& sample) override
	{
		shown[enemy] = sample;
	}
	bool draws(NetId enemy) override
	{
		return drawing.contains(enemy);
	}
	void to_puppet(NetId) override
	{
		calls.push_back("puppet");
	}
	void to_driver(NetId) override
	{
		calls.push_back("driver");
	}
	void restore_roaming(NetId, std::uint8_t index) override
	{
		calls.push_back(std::format("roaming {}", index));
	}
	void set_current_state(NetId, std::uint8_t state) override
	{
		calls.push_back(std::format("current {}", state));
	}
	void react(NetId, Reaction reaction) override
	{
		calls.push_back(reaction == Reaction::detection ? "react detection" : "react vision");
	}
	void enter_state(NetId, std::optional<std::uint8_t> state) override
	{
		calls.push_back(state ? std::format("enter {}", *state) : std::string("enter main"));
	}
	void stun(NetId, float duration) override
	{
		stuns.push_back(duration);
	}
	void withdraw(NetId enemy, bool out) override
	{
		if (out != withdrawn_here.contains(enemy))
		{
			calls.push_back(out ? "withdraw" : "back");
			out ? (void)withdrawn_here.insert(enemy) : (void)withdrawn_here.erase(enemy);
		}
	}
	bool withdrawn(NetId enemy) override
	{
		return withdrawn_here.contains(enemy);
	}

	std::map<NetId, motion::EnemySample> current; // the driven enemies as the game has them
	std::set<NetId> withdrawn_here; // out of the world, as the game has them
	std::map<NetId, std::uint64_t> moves_every_us; // those off this machine's screen
	std::set<NetId> unanimated;
	std::map<NetId, motion::EnemySample> shown;
	std::set<NetId> drawing;
	std::vector<std::string> calls;
	std::vector<float> stuns;
};

struct EnemyPeer
{
	EnemyPeer(Peer& peer, std::uint64_t& clock, std::vector<net::PlayerId>& in_game)
		: peer(peer), enemies(peer.replicator, game,
						  { .host_time_us =
								  [&clock]
							  {
								  return clock;
							  },
							  .clients_in_game =
								  [&in_game]
							  {
								  return in_game;
							  } })
	{
		peer.replicator.add(enemies);
		peer.replicator.add_stream(WorldEnemies::enemy_stream, enemies);
	}
	Peer& peer;
	FakeEnemyGame game;
	WorldEnemies enemies;
};

struct World
{
	explicit World(int clients = 2) : star(clients), host(std::make_unique<EnemyPeer>(star.host, clock, in_game))
	{
		for (int i = 0; i < clients; ++i)
		{
			this->clients.push_back(std::make_unique<EnemyPeer>(star.client(i), clock, in_game));
		}
		host->enemies.set_in_game(true);
	}

	EnemyPeer& client(int index)
	{
		return *clients[static_cast<std::size_t>(index)];
	}

	void join(int index)
	{
		EnemyPeer& peer = client(index);
		star.join(peer.peer);
		in_game.push_back(peer.peer.id);
		peer.enemies.set_in_game(true);
	}

	// One tick of every machine: the subsystems, then the replicators, then the wires.
	void step(std::uint64_t advance_us = 16 * ms)
	{
		clock += advance_us;
		host->enemies.update();
		for (auto& client : clients)
		{
			client->enemies.update();
		}
		star.tick(clock);
		star.deliver();
	}
	void settle(int ticks = 4)
	{
		for (int i = 0; i < ticks; ++i)
		{
			step();
		}
	}

	[[nodiscard]] net::PlayerId driver(NetId enemy) const
	{
		return star.host.replicator.authority().owner(enemy);
	}

	std::uint64_t clock = 1'000'000;
	std::vector<net::PlayerId> in_game;
	Star star;
	std::unique_ptr<EnemyPeer> host;
	std::vector<std::unique_ptr<EnemyPeer>> clients;
};

NetId enemy(std::wstring_view name)
{
	return placed_id(
		std::wstring(L"/Game/Levels/SpringMeadows/SpringMeadows.SpringMeadows:PersistentLevel.") + std::wstring(name));
}

motion::EnemySample roaming_at(float x, std::uint8_t state = ai_state::roaming)
{
	motion::EnemySample sample;
	sample.location.x = x;
	sample.ai_state = state;
	return sample;
}

// How the game moves an enemy, at 300 cm/s.
enum class Moves
{
	off_screen, // walking, its movement ticked every 0.2 s
	cornering, // walking legs of 2 s, its velocity turned at a corner and its yaw after it at 180 degrees a second
	slope, // walking up 10 degrees on the navigation mesh, its velocity's Z at 0
	frozen_montage, // standing off screen, its mesh not ticking
	left_over, // standing off screen, a velocity left in its movement
};
constexpr std::array all_moves{ Moves::off_screen, Moves::cornering, Moves::slope, Moves::frozen_montage,
	Moves::left_over };
constexpr float speed = 300;
constexpr int ticks_per_leg = 125; // world.step()'s 16 ms

void moves(FakeEnemyGame& game, NetId id, Moves kind, int tick)
{
	motion::EnemySample sample = roaming_at(0);
	const float t = static_cast<float>(tick) * 0.016f;
	switch (kind)
	{
		case Moves::off_screen:
			// At the first tick past 0.2 s since its last move, by the time since then
			sample.location.x = speed * static_cast<float>(tick / 13 * 13) * 0.016f;
			sample.velocity.x = speed;
			game.moves_every_us[id] = 200 * ms;
			break;
		case Moves::cornering:
		{
			const int leg = tick / ticks_per_leg;
			const float in_leg = static_cast<float>(tick - leg * ticks_per_leg) * 0.016f;
			const bool along_y = leg % 2 == 1;
			sample.location.x = 600.0f * static_cast<float>((leg + 1) / 2) + (along_y ? 0 : speed * in_leg);
			sample.location.y = 600.0f * static_cast<float>(leg / 2) + (along_y ? speed * in_leg : 0);
			(along_y ? sample.velocity.y : sample.velocity.x) = speed;
			const float turned = std::min(in_leg * 180.0f, 90.0f);
			sample.yaw = leg == 0 ? 0.0f : along_y ? turned : 90.0f - turned;
			break;
		}
		case Moves::slope:
			sample.location.x = speed * t;
			sample.location.z = speed * t * std::tan(10.0f * 3.14159265f / 180.0f);
			sample.velocity.x = speed;
			break;
		case Moves::frozen_montage:
			sample.montage = 5;
			sample.montage_position = 0.3f;
			sample.montage_rate = 1;
			game.moves_every_us[id] = 200 * ms;
			game.unanimated.insert(id);
			break;
		case Moves::left_over:
			sample.velocity.x = speed;
			game.moves_every_us[id] = 200 * ms;
			break;
	}
	game.current[id] = sample;
}

} // namespace

TEST_CASE("an enemy is driven by its machine, the host's, or the lowest-numbered player that has it", "[game][enemies]")
{
	World world(2);
	world.join(0);
	world.join(1);
	const NetId shared = enemy(L"Enemy_1");
	const NetId far = enemy(L"Enemy_2");
	const NetId both = enemy(L"Enemy_3");

	world.host->enemies.loaded(shared);
	world.host->game.current[shared] = roaming_at(0);
	world.client(0).enemies.loaded(shared);
	world.settle();
	CHECK(world.driver(shared) == net::host_player);
	CHECK(world.host->enemies.drives(shared));
	CHECK_FALSE(world.client(0).enemies.drives(shared));

	// Only a client has it: it goes to that client at its loaded
	world.client(0).enemies.loaded(far);
	world.client(0).game.current[far] = roaming_at(100);
	world.settle();
	CHECK(world.driver(far) == 1);
	CHECK(world.client(0).enemies.drives(far));

	// Its driver unloads it: to the next loader, the host having it not; then back to the host
	world.client(1).enemies.loaded(far);
	world.settle();
	CHECK(world.driver(far) == 1);
	world.client(0).enemies.unloaded(far);
	world.settle();
	CHECK(world.driver(far) == 2);
	world.client(1).enemies.unloaded(far);
	world.settle();
	CHECK(world.driver(far) == net::host_player);

	// Two clients load it in one tick: the lowest-numbered; the host's own load later changes nothing; once that client
	// unloads it, the host has it before the other client
	world.client(1).enemies.loaded(both);
	world.client(0).enemies.loaded(both);
	world.settle();
	CHECK(world.driver(both) == 1);
	world.host->enemies.loaded(both);
	world.settle();
	CHECK(world.driver(both) == 1);
	world.client(0).enemies.unloaded(both);
	world.settle();
	CHECK(world.driver(both) == net::host_player);

	SECTION("a leaver's go back by the same rule")
	{
		world.client(0).enemies.loaded(far);
		world.settle();
		REQUIRE(world.driver(far) == 1);
		world.client(1).enemies.loaded(far);
		world.settle();
		world.star.host.replicator.player_left(1);
		std::erase(world.in_game, net::PlayerId{ 1 });
		world.client(0).peer.replicator.stop();
		world.settle();
		CHECK(world.driver(far) == 2);
	}
	SECTION("a client out of the host's game counts no loads, and tells them all once back")
	{
		world.client(0).enemies.loaded(far);
		world.settle();
		REQUIRE(world.driver(far) == 1);
		world.client(0).enemies.set_in_game(false);
		std::erase(world.in_game, net::PlayerId{ 1 });
		world.settle();
		CHECK(world.driver(far) == net::host_player);

		world.in_game.push_back(1);
		world.client(0).enemies.set_in_game(true);
		world.settle();
		CHECK(world.driver(far) == 1);
	}
}

TEST_CASE("a puppet's machine takes the enemy when it reacts to its player and no other", "[game][enemies]")
{
	World world(2);
	world.join(0);
	world.join(1);
	const NetId wolf = enemy(L"Enemy_1");
	world.host->enemies.loaded(wolf);
	world.host->game.current[wolf] = roaming_at(0);
	world.client(0).enemies.loaded(wolf);
	world.client(1).enemies.loaded(wolf);
	world.settle();

	// One take until it is answered
	world.client(0).enemies.reacted(wolf, Reaction::detection);
	world.client(0).enemies.reacted(wolf, Reaction::detection);
	CHECK(world.client(0).enemies.view().counts.takes_sent == 1);
	world.settle();
	CHECK(world.driver(wolf) == 1);
	CHECK(world.host->enemies.view().counts.takes_granted == 1);
	CHECK(world.client(0).enemies.drives(wolf));
	CHECK(
		world.client(0).game.calls == std::vector<std::string>{ "puppet", "driver", "current 10", "react detection" });
	CHECK(world.host->game.calls == std::vector<std::string>{ "puppet" });

	// It chases client 0: client 1, not yet shown the chase, asks, and is refused from the driver's sample
	world.client(0).game.current[wolf] = roaming_at(0, ai_state::chasing);
	world.step();
	world.client(1).enemies.reacted(wolf, Reaction::vision);
	CHECK(world.client(1).enemies.view().enemies.at(0).asking);
	world.settle();
	CHECK(world.driver(wolf) == 1);
	CHECK(world.client(1).enemies.view().counts.takes_refused == 1);
	CHECK_FALSE(world.client(1).enemies.view().enemies.at(0).asking);

	// The chase ends while client 1's player is still seen there: it asks again, and has it
	world.client(1).game.drawing.insert(wolf);
	world.client(0).game.current[wolf] = roaming_at(0, ai_state::waiting);
	world.settle(8);
	CHECK(world.driver(wolf) == 2);
	CHECK(world.client(1).enemies.drives(wolf));
	CHECK(world.client(0).game.calls.back() == "puppet");

	SECTION("two takes in one tick: the first")
	{
		const NetId bat = enemy(L"Enemy_2");
		world.host->enemies.loaded(bat);
		world.host->game.current[bat] = roaming_at(500);
		world.client(0).enemies.loaded(bat);
		world.client(1).enemies.loaded(bat);
		world.settle();
		world.client(0).enemies.reacted(bat, Reaction::detection);
		world.client(1).enemies.reacted(bat, Reaction::detection);
		world.settle();
		CHECK(world.driver(bat) == 1);
		CHECK(world.client(1).enemies.view().counts.takes_refused == 2);
	}
	SECTION("an enemy waiting for a trigger is drawn by an aggro room, not by its detection")
	{
		const NetId sentry = enemy(L"Enemy_4");
		world.host->enemies.loaded(sentry);
		world.host->game.current[sentry] = roaming_at(0, ai_state::waiting_trigger);
		world.client(0).enemies.loaded(sentry);
		world.settle(8);
		const auto sent = world.client(0).enemies.view().counts.takes_sent;
		world.client(0).enemies.reacted(sentry, Reaction::detection);
		CHECK(world.client(0).enemies.view().counts.takes_sent == sent);
		world.client(0).enemies.reacted(sentry, Reaction::vision);
		CHECK(world.client(0).enemies.view().counts.takes_sent == sent + 1);
		world.settle();
		CHECK(world.driver(sentry) == 1);
	}
	SECTION("the host's own puppet asks without a message")
	{
		world.client(1).game.current[wolf] = roaming_at(0);
		world.settle();
		world.host->enemies.reacted(wolf, Reaction::detection);
		CHECK(world.driver(wolf) == net::host_player);
		world.settle();
		CHECK(world.host->enemies.drives(wolf));
		CHECK(world.host->game.calls.back() == "react detection");
	}
	SECTION("a take of an enemy not loaded there is refused")
	{
		const NetId far = enemy(L"Enemy_3");
		world.host->enemies.loaded(far);
		world.host->game.current[far] = roaming_at(0);
		world.settle();
		world.star.client(0).replicator.request(world.client(0).enemies, 3,
			[&]
			{
				std::vector<std::byte> payload;
				net::Writer writer(payload);
				NetId id = far;
				serialize(writer, id);
				return payload;
			}());
		world.settle();
		CHECK(world.driver(far) == net::host_player);
		CHECK(world.host->enemies.view().counts.takes_refused == 2);
	}
}

TEST_CASE("an enemy's driver sends a new sample only when it strays from its dead reckoning", "[game][enemies]")
{
	World world(1);
	world.join(0);
	const NetId boar = enemy(L"Enemy_1");
	world.host->enemies.loaded(boar);
	world.client(0).enemies.loaded(boar);

	motion::EnemySample walking = roaming_at(0);
	walking.velocity.x = 300;
	const std::uint64_t start = world.clock;
	const auto walk = [&](int ticks)
	{
		for (int i = 0; i < ticks; ++i)
		{
			walking.location.x = 300 * static_cast<float>(world.clock + 16 * ms - start) / 1e6f;
			world.host->game.current[boar] = walking;
			world.step();
		}
	};
	walk(30);
	CHECK(world.host->enemies.view().counts.samples_written == 1);

	// Past the newest sample the puppet goes on along its velocity
	const auto shown = world.client(0).game.shown.at(boar);
	CHECK(world.client(0).enemies.view().enemies.at(0).extrapolating);
	CHECK(shown.location.x
		  == Approx(300 * static_cast<float>(world.clock - start - motion::min_delay_us) / 1e6f).margin(1));

	walking.yaw = 3;
	walk(1);
	CHECK(world.host->enemies.view().counts.samples_written == 2);
	walking.location.y = 6;
	walk(1);
	CHECK(world.host->enemies.view().counts.samples_written == 3);
	walking.ai_state = ai_state::waiting;
	walk(1);
	CHECK(world.host->enemies.view().counts.samples_written == 4);
	walk(10);
	CHECK(world.host->enemies.view().counts.samples_written == 4);

	// Each counted by what made it new, and on its enemy
	const WorldEnemies::View view = world.host->enemies.view();
	CHECK(view.counts.samples_by_change == std::array<std::uint64_t, motion::enemy_changes>{ 1, 1, 1, 1, 0 });
	REQUIRE(view.enemies.size() == 1);
	CHECK(view.enemies.at(0).samples == 4);
	CHECK(view.enemies.at(0).last_change == motion::EnemyChange::discrete);
	CHECK(world.client(0).enemies.view().enemies.at(0).samples == 0);
}

TEST_CASE("the enemies driven here are listed by the samples they wrote, the most first", "[game][enemies]")
{
	World world(1);
	world.join(0);
	const NetId quiet = enemy(L"Enemy_1");
	const NetId busy = enemy(L"Enemy_2");
	for (const NetId id : { quiet, busy })
	{
		world.host->enemies.loaded(id);
		world.client(0).enemies.loaded(id);
		world.host->game.current[id] = roaming_at(0);
	}
	world.step();

	// Turning back and forth in place: a new sample at each turn
	motion::EnemySample turning = roaming_at(0);
	for (int i = 1; i <= 5; ++i)
	{
		turning.yaw = i % 2 == 1 ? 3.0f : 0.0f;
		world.host->game.current[busy] = turning;
		world.step();
	}
	const WorldEnemies::View view = world.host->enemies.view();
	REQUIRE(view.enemies.size() == 2);
	CHECK(view.enemies.at(0).id == busy);
	CHECK(view.enemies.at(0).samples == 6);
	CHECK(view.enemies.at(0).last_change == motion::EnemyChange::turned);
	CHECK(view.enemies.at(1).id == quiet);
	CHECK(view.enemies.at(1).samples == 1);
	CHECK(view.counts.samples_by_change[static_cast<std::size_t>(motion::EnemyChange::turned)] == 5);
}

TEST_CASE("the driver sends a sample only where the game changes an enemy's motion", "[game][enemies]")
{
	World world(1);
	world.join(0);
	std::map<NetId, Moves> enemies;
	for (const Moves kind : all_moves)
	{
		const NetId id = enemy(std::format(L"Enemy_{}", static_cast<int>(kind)));
		enemies.emplace(id, kind);
		world.host->enemies.loaded(id);
		world.client(0).enemies.loaded(id);
	}
	for (int tick = 0; tick <= 4 * ticks_per_leg + 60; ++tick)
	{
		for (const auto& [id, kind] : enemies)
		{
			moves(world.host->game, id, kind, tick);
		}
		world.step();
	}

	std::map<Moves, std::uint64_t> samples;
	for (const WorldEnemies::EnemyView& row : world.host->enemies.view().enemies)
	{
		samples[enemies.at(row.id)] = row.samples;
	}
	CHECK(samples[Moves::off_screen] == 1); // carried on along its velocity between the game's moves
	CHECK(samples[Moves::cornering] <= 1 + 3 * 4); // at each corner its velocity, its turn's start and end
	CHECK(samples[Moves::slope] <= 2); // its climb from its moves
	CHECK(samples[Moves::frozen_montage] == 1); // played on as it plays when seen
	CHECK(samples[Moves::left_over] == 2); // standing once the game has not moved it past its interval

	// Off screen it is shown walking smoothly, not by the game's steps
	const auto walker = std::ranges::find(enemies, Moves::off_screen, &std::pair<const NetId, Moves>::second);
	const motion::EnemySample shown = world.client(0).game.shown.at(walker->first);
	const float walked_s = static_cast<float>(4 * ticks_per_leg + 60) * 0.016f;
	CHECK(shown.location.x == Approx(speed * (walked_s - static_cast<float>(motion::min_delay_us) / 1e6f)).margin(5));
}

TEST_CASE("a level's enemies moving as the game moves them stay under a link's budget", "[game][enemies]")
{
	World world(1);
	world.join(0);
	std::map<NetId, Moves> enemies;
	for (int i = 0; i < 12; ++i)
	{
		for (const Moves kind : all_moves)
		{
			const NetId id = enemy(std::format(L"Enemy_{}_{}", i, static_cast<int>(kind)));
			enemies.emplace(id, kind);
			world.host->enemies.loaded(id);
			world.client(0).enemies.loaded(id);
		}
	}
	const auto handed = [&]
	{
		return world.star.wires.handed[{ net::host_player, net::Channel::state }];
	};
	const auto run = [&](int from, int to)
	{
		for (int tick = from; tick < to; ++tick)
		{
			for (const auto& [id, kind] : enemies)
			{
				moves(world.host->game, id, kind, tick);
			}
			world.step();
		}
	};
	run(0, 60);
	const std::size_t before = handed();
	run(60, 60 + 625);

	const std::size_t per_second = (handed() - before) / 10;
	CHECK(per_second <= e33::core::perf::budgets.link_exploring);
	CHECK(per_second > 0);
}

TEST_CASE("an enemy's samples go only to the clients that have it loaded", "[game][enemies]")
{
	World world(2);
	world.join(0);
	world.join(1);
	const NetId boar = enemy(L"Enemy_1");
	const NetId ghost = enemy(L"Enemy_2");
	const auto kept = [&](int client, NetId id)
	{
		return std::ranges::any_of(world.client(client).peer.replicator.view().streams,
			[&](const Replicator::StreamView& stream)
			{
				return stream.id == id && stream.stream == WorldEnemies::enemy_stream;
			});
	};
	const auto place = [&](EnemyPeer& driver, NetId id, float x)
	{
		driver.game.current[id] = roaming_at(x);
		world.step();
	};
	world.host->enemies.loaded(boar);
	world.client(0).enemies.loaded(boar);
	place(*world.host, boar, 10);
	world.settle();
	CHECK(world.client(0).game.shown.at(boar).location.x == Approx(10));
	CHECK_FALSE(kept(1, boar));

	// Its load: the newest at once
	world.client(1).enemies.loaded(boar);
	place(*world.host, boar, 20);
	world.settle();
	CHECK(world.client(1).game.shown.at(boar).location.x == Approx(20));

	// Unloaded: nothing kept, nothing sent, the sample on its way when the host took the unload included
	world.client(1).enemies.unloaded(boar);
	place(*world.host, boar, 30);
	world.settle();
	CHECK_FALSE(kept(1, boar));
	const std::size_t received = world.star.wires.delivered[{ 2, net::Channel::state }];
	place(*world.host, boar, 40);
	world.settle();
	CHECK(world.star.wires.delivered[{ 2, net::Channel::state }] == received);
	CHECK(world.client(0).game.shown.at(boar).location.x == Approx(40));

	// Loaded again: the current one, not the last seen played on
	world.client(1).game.shown.clear();
	world.client(1).enemies.loaded(boar);
	world.settle();
	CHECK(world.client(1).game.shown.at(boar).location.x == Approx(40));

	// One a client drives: the host gets it though it has it not; another client its unchanged value at each load
	world.client(0).enemies.loaded(ghost);
	place(world.client(0), ghost, 50);
	world.settle();
	REQUIRE(world.driver(ghost) == 1);
	CHECK(world.host->enemies.view().loaded == 1);
	CHECK(std::ranges::any_of(world.star.host.replicator.view().streams,
		[&](const Replicator::StreamView& stream)
		{
			return stream.id == ghost;
		}));
	CHECK_FALSE(kept(1, ghost));
	for (int load = 0; load < 2; ++load)
	{
		world.client(1).game.shown.clear();
		world.client(1).enemies.loaded(ghost);
		world.settle();
		CHECK(world.client(1).game.shown.at(ghost).location.x == Approx(50));
		world.client(1).enemies.unloaded(ghost);
		world.settle();
		CHECK_FALSE(kept(1, ghost));
	}

	SECTION("an unload and a load the host takes in one tick")
	{
		world.client(1).enemies.loaded(ghost);
		world.settle();
		world.client(1).game.shown.clear();
		for (const bool loads : { false, true })
		{
			if (loads)
			{
				world.client(1).enemies.loaded(ghost);
			}
			else
			{
				world.client(1).enemies.unloaded(ghost);
			}
			world.clock += 16 * ms;
			world.client(1).enemies.update();
			world.star.client(1).replicator.tick(world.clock, world.clock);
		}
		world.star.deliver();
		world.settle();
		CHECK(world.client(1).game.shown.at(ghost).location.x == Approx(50));
	}
}

TEST_CASE("a former driver's sample in flight is dropped, a new driver's first continues", "[game][enemies]")
{
	World world(2);
	world.join(0);
	world.join(1);
	const NetId ghost = enemy(L"Enemy_1");
	world.client(0).enemies.loaded(ghost);
	world.client(0).game.current[ghost] = roaming_at(10);
	world.settle();
	REQUIRE(world.driver(ghost) == 1);
	world.client(1).enemies.loaded(ghost);
	world.host->enemies.loaded(ghost);
	world.settle(8);
	REQUIRE(world.host->game.shown.at(ghost).location.x == Approx(10));

	// Client 1's take reaches the host before client 0's next sample, which jumps
	world.client(1).enemies.reacted(ghost, Reaction::detection);
	world.client(1).game.current[ghost] = roaming_at(20);
	world.client(0).game.current[ghost] = roaming_at(9000);
	world.step();
	REQUIRE(world.driver(ghost) == 2);
	world.settle(8);
	CHECK(world.host->game.shown.at(ghost).location.x == Approx(20));
}

TEST_CASE("a new driver's entries are taken though its clock runs behind the old driver's", "[game][enemies]")
{
	World world(2);
	world.join(0);
	world.join(1);
	const NetId ghost = enemy(L"Enemy_1");
	world.client(0).enemies.loaded(ghost);
	world.client(0).game.current[ghost] = roaming_at(10);
	world.settle();
	world.client(1).enemies.loaded(ghost);
	world.host->enemies.loaded(ghost);
	world.settle(8);
	world.client(1).enemies.reacted(ghost, Reaction::detection);
	world.settle();
	REQUIRE(world.client(1).enemies.drives(ghost));

	// Its replicator stamps 200 ms behind everyone's: the old driver keeps no entry of its own to hold them back
	world.client(1).game.current[ghost] = roaming_at(20);
	for (int i = 0; i < 10; ++i)
	{
		world.clock += 16 * ms;
		world.host->enemies.update();
		world.client(0).enemies.update();
		world.client(1).enemies.update();
		world.star.host.replicator.tick(world.clock, world.clock);
		world.star.client(0).replicator.tick(world.clock, world.clock);
		world.star.client(1).replicator.tick(world.clock - 200 * ms, world.clock);
		world.star.deliver();
	}
	CHECK(world.client(0).game.shown.at(ghost).location.x == Approx(20));
}

TEST_CASE("a grant turns a puppet into a driver from what it showed, and back", "[game][enemies]")
{
	World world(1);
	world.join(0);
	const NetId golem = enemy(L"Enemy_1");
	world.host->enemies.loaded(golem);
	motion::EnemySample waiting = roaming_at(0, ai_state::waiting);
	waiting.roaming = 3;
	world.host->game.current[golem] = waiting;
	world.client(0).enemies.loaded(golem);
	world.settle(8);
	// Loaded as a puppet: turned into one at once, its movement off
	REQUIRE(world.client(0).game.calls == std::vector<std::string>{ "puppet" });
	world.client(0).game.calls.clear();

	SECTION("given, not taken: the state it showed entered")
	{
		world.host->enemies.unloaded(golem);
		world.settle();
		CHECK(world.driver(golem) == 1);
		CHECK(world.client(0).game.calls == std::vector<std::string>{ "driver", "roaming 3", "current 10", "enter 4" });
	}
	SECTION("given while it chased: its MainState")
	{
		waiting.ai_state = ai_state::chasing;
		world.host->game.current[golem] = waiting;
		world.settle(8);
		world.host->enemies.unloaded(golem);
		world.settle();
		CHECK(world.client(0).game.calls
			  == std::vector<std::string>{ "driver", "roaming 3", "current 10", "enter main" });
	}
	SECTION("taken: the reaction let through")
	{
		world.client(0).enemies.reacted(golem, Reaction::vision);
		world.settle();
		CHECK(world.client(0).game.calls
			  == std::vector<std::string>{ "driver", "roaming 3", "current 10", "react vision" });

		// The host's player draws it next: client 0's is a puppet again
		world.client(0).game.current[golem] = roaming_at(0);
		world.settle(8);
		world.host->enemies.reacted(golem, Reaction::detection);
		world.settle();
		CHECK(world.driver(golem) == net::host_player);
		CHECK(world.client(0).game.calls.back() == "puppet");
	}
}

TEST_CASE("clients mirror an enemy's withdrawal and return", "[game][enemies]")
{
	// A fleeing Petank stays loaded, so clients need an explicit withdrawal.
	World world(2);
	world.join(0);
	world.join(1);
	const NetId petank = enemy(L"BP_EnemyWorld_Petank_Yellow_C_2");
	world.host->enemies.loaded(petank);
	world.host->game.current[petank] = roaming_at(0, ai_state::waiting);
	world.client(0).enemies.loaded(petank);
	world.settle(8);
	world.client(0).game.calls.clear();

	world.host->game.current[petank] = roaming_at(0, ai_state::wait_for_reset);
	world.host->game.withdrawn_here.insert(petank);
	world.settle(8);
	CHECK(world.client(0).game.calls == std::vector<std::string>{ "withdraw" });

	SECTION("a newly loaded puppet withdraws on its first update")
	{
		world.client(1).enemies.loaded(petank);
		world.settle(8);
		CHECK(world.client(1).game.calls == std::vector<std::string>{ "puppet", "withdraw" });
	}
	SECTION("the puppet returns when the driver restores the enemy")
	{
		world.host->game.current[petank] = roaming_at(0, ai_state::waiting);
		world.host->game.withdrawn_here.erase(petank);
		world.settle(8);
		CHECK(world.client(0).game.calls == std::vector<std::string>{ "withdraw", "back" });
	}
	SECTION("changing drivers keeps the enemy withdrawn")
	{
		world.client(0).game.current[petank] = roaming_at(0, ai_state::wait_for_reset);
		world.host->enemies.unloaded(petank);
		world.settle(8);
		REQUIRE(world.driver(petank) == 1);
		CHECK(world.client(0).game.calls == std::vector<std::string>{ "withdraw", "driver" });
		CHECK(world.client(0).game.withdrawn_here.contains(petank));
	}
	SECTION("a puppet loaded after the enemy returns stays visible")
	{
		world.host->game.current[petank] = roaming_at(0, ai_state::waiting);
		world.host->game.withdrawn_here.erase(petank);
		world.settle(8);
		world.client(1).enemies.loaded(petank);
		world.settle(8);
		CHECK(world.client(1).game.calls == std::vector<std::string>{ "puppet" });
	}
}

TEST_CASE("a puppet's stun reaches the enemy's driver only", "[game][enemies]")
{
	World world(2);
	world.join(0);
	world.join(1);
	const NetId hosted = enemy(L"Enemy_1");
	const NetId remote = enemy(L"Enemy_2");
	world.host->enemies.loaded(hosted);
	world.host->game.current[hosted] = roaming_at(0);
	world.client(0).enemies.loaded(hosted);
	world.client(1).enemies.loaded(hosted);
	world.client(0).enemies.loaded(remote);
	world.client(0).game.current[remote] = roaming_at(0);
	world.settle();
	world.client(1).enemies.loaded(remote);
	world.host->enemies.loaded(remote);
	world.settle();
	REQUIRE(world.driver(remote) == 1);

	world.client(0).enemies.stunned(hosted, 2.5f);
	world.settle();
	CHECK(world.host->game.stuns == std::vector<float>{ 2.5f });
	CHECK(world.client(0).game.stuns.empty());
	CHECK(world.client(1).game.stuns.empty());

	world.client(1).enemies.stunned(remote, 1);
	world.settle();
	world.host->enemies.stunned(remote, 3);
	world.settle();
	CHECK(world.client(0).game.stuns == std::vector<float>{ 1, 3 });
	CHECK(world.host->game.stuns.size() == 1);
	CHECK(world.client(1).game.stuns.empty());

	// A driver's own stun is the game's: nothing to send
	world.host->enemies.stunned(hosted, 4);
	CHECK(world.host->enemies.view().counts.stuns_sent == 1);
}

TEST_CASE("a malformed enemy message is dropped", "[game][enemies]")
{
	World world(1);
	world.join(0);
	world.star.client(0).replicator.request(world.client(0).enemies, 1, e33::tests::bytes_of({ 5 }));
	world.star.client(0).replicator.request(world.client(0).enemies, 9, {});
	world.settle();
	CHECK(world.host->enemies.view().counts.malformed == 2);
}

TEST_CASE("an AI state is named by E_AiStates' value", "[game][enemies]")
{
	CHECK(ai_state_name(ai_state::roaming) == "roaming");
	CHECK(ai_state_name(ai_state::chasing) == "chasing");
	CHECK(ai_state_name(ai_state::detect_player) == "detecting");
	CHECK(ai_state_name(ai_state::stun) == "stunned");
	CHECK(ai_state_name(ai_state::invalid) == "invalid");
	CHECK(ai_state_name(11) == "?");
}
