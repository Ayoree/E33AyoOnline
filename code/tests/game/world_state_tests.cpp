// The shared world state over an in-memory host and clients.
#include "replication_harness.hpp"

#include "world_index.hpp"
#include "world_state.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace e33::game;
using e33::tests::bytes_of;
using e33::tests::Peer;
using e33::tests::Star;
using e33::tests::Wires;
namespace net = e33::net;

namespace
{

using Key = std::pair<Container, std::string>;

// The GameInstance's containers and the objects loaded here. Its writers go through the hooks, as in the game: the
// subsystem hears the writes its own applies cause.
class FakeWorld final : public WorldGame
{
public:
	std::array<std::map<std::string, std::uint8_t>, 4> containers;
	std::set<std::string> loaded; // the keys of the objects loaded here
	std::vector<Key> shown; // the load steps run
	// A lever's doors: the entries its activations write, here as on every machine its load step runs
	std::map<std::string, std::vector<Key>> chains;
	std::vector<std::string> zones; // the trigger zones loaded here, which a rest resets
	std::map<std::string, std::set<std::string>> spawn_points;
	std::vector<std::uint8_t> sections;
	int rests = 0;
	std::array<int, 2> heals{};
	std::vector<HealShow> shows; // what another machine's heals played here
	std::vector<HealShow> shown_here; // what this machine's own sent heals played on the others' characters here
	bool world_controller = true;
	std::set<std::string> at_hand; // the chests the interaction system has active
	std::vector<std::string> opened;
	std::map<std::string, std::uint8_t> moving; // a platform's destination, by its key
	WorldState* world = nullptr;

	std::optional<std::uint8_t> entry(Container container, std::string_view key) override
	{
		const auto& map = containers[static_cast<std::size_t>(container)];
		const auto found = map.find(std::string(key));
		return found != map.end() ? std::optional(found->second) : std::nullopt;
	}
	Written write(Container container, std::string_view key, std::uint8_t value, bool on_object) override
	{
		const std::string name(key);
		containers[static_cast<std::size_t>(container)][name] = value;
		if (!on_object || !loaded.contains(name))
		{
			return Written::stored;
		}
		shown.emplace_back(container, name);
		if (container == Container::moving_platforms)
		{
			move(name, value, false);
		}
		else if (value == 1)
		{
			activate(name);
		}
		return Written::shown;
	}
	Added add_spawn_point(std::string_view level, std::string_view tag) override
	{
		return spawn_points[std::string(level)].insert(std::string(tag)).second ? Added::added : Added::present;
	}
	Added add_map_section(std::uint8_t section) override
	{
		return reveal(section) ? Added::added : Added::present;
	}
	bool rest() override
	{
		play_rest();
		return true;
	}
	bool controller() override
	{
		return world_controller;
	}
	bool heal(HealKind kind, HealShow show) override
	{
		play_heal(kind);
		shows.push_back(show);
		return true;
	}
	void healed_here(HealShow show) override
	{
		shown_here.push_back(show);
	}
	bool open(std::string_view chest) override
	{
		return at_hand.contains(std::string(chest)) && press(std::string(chest));
	}

	// The game itself: a writer's call, unless its pre hook skips it
	void play_write(Container container, const std::string& key, std::uint8_t value)
	{
		if (world->writer_started(Key{ container, key }))
		{
			containers[static_cast<std::size_t>(container)][key] = value;
		}
		world->writer_ended();
	}
	// A rope's end play (its area unloaded, a map change, the game quit): its default activation removed, which saves
	void end_play(const std::string& rope)
	{
		world->unload_started();
		play_write(Container::gpe_states, rope, 0);
		world->unload_ended();
	}
	// A lever pulled: its activations, then its own save
	void pull(const std::string& lever)
	{
		activate(lever);
		play_write(Container::interacted, lever, 1);
	}
	// The player's press on a chest: OnInteract's pre hook, then the opening's write
	bool press(const std::string& chest)
	{
		if (world->pressed(chest) != WorldState::Press::go)
		{
			return false;
		}
		opened.push_back(chest);
		play_write(Container::interacted, chest, 1);
		return true;
	}
	// MoveToDestination; its end saves the destination
	void move(const std::string& platform, std::uint8_t destination, bool instant)
	{
		world->move_started(platform, destination, instant);
		moving[platform] = destination;
		if (instant)
		{
			move_end(platform);
		}
	}
	void move_end(const std::string& platform)
	{
		play_write(Container::moving_platforms, platform, moving.at(platform));
	}
	void play_rest()
	{
		world->call_started(WorldCall::rest);
		for (const std::string& zone : zones)
		{
			play_write(Container::transient_interacted, zone, 0);
		}
		++rests;
		world->call_ended();
	}
	void play_heal(HealKind kind)
	{
		world->call_started(kind == HealKind::full ? WorldCall::heal_full : WorldCall::heal_party);
		// HealParty heals through the characters manager's full heal
		if (kind == HealKind::party)
		{
			play_heal(HealKind::full);
		}
		++heals[kind == HealKind::full ? 0 : 1];
		world->call_ended();
	}
	// UnlockSpawnPointForCurrentLevel at a rest point of the current level
	void unlock(const std::string& level, const std::string& tag)
	{
		if (spawn_points[level].insert(tag).second)
		{
			world->spawn_point_added(level, tag);
		}
	}
	// AddToUnlockedMapSections: a section only once
	bool reveal(std::uint8_t section)
	{
		if (std::ranges::contains(sections, section))
		{
			return false;
		}
		sections.push_back(section);
		world->map_section_added(section);
		return true;
	}
	// A snapshot's load: the other machine's world, no writer called
	void load(const FakeWorld& from)
	{
		containers = from.containers;
		spawn_points = from.spawn_points;
		sections = from.sections;
	}

private:
	void activate(const std::string& object)
	{
		if (const auto chain = chains.find(object); chain != chains.end())
		{
			for (const auto& [container, key] : chain->second)
			{
				play_write(container, key, 1);
			}
		}
	}
};

struct WorldPeer
{
	explicit WorldPeer(Peer& peer)
		: world(peer.replicator, game,
			  [this]
			  {
				  return in_copy;
			  })
	{
		game.world = &world;
		peer.replicator.add(world);
	}
	FakeWorld game;
	bool in_copy = false; // another machine's cinematic plays here
	WorldState world;
};

struct WorldStar
{
	WorldStar()
	{
		star.join(star.client(0));
		star.join(star.client(1));
	}
	std::array<WorldPeer*, 3> all()
	{
		return { &host, &first, &second };
	}
	Star star;
	WorldPeer host{ star.host };
	WorldPeer first{ star.client(0) };
	WorldPeer second{ star.client(1) };
};

std::uint64_t requests_in(Peer& host)
{
	for (const auto& row : host.replicator.view().subsystems)
	{
		if (row.name == "world")
		{
			return row.requests_in;
		}
	}
	return 0;
}

std::uint64_t events_out(Peer& host)
{
	for (const auto& row : host.replicator.view().subsystems)
	{
		if (row.name == "world")
		{
			return row.events_out;
		}
	}
	return 0;
}

std::uint8_t at(const WorldPeer& peer, Container container, const std::string& key)
{
	return peer.game.containers[static_cast<std::size_t>(container)].at(key);
}

bool has(const WorldPeer& peer, Container container, const std::string& key)
{
	return peer.game.containers[static_cast<std::size_t>(container)].contains(key);
}

} // namespace

TEST_CASE("an entry the host's game writes reaches every client once", "[game][world]")
{
	WorldStar world;
	world.first.game.loaded.insert("Lever_1");
	world.host.game.play_write(Container::interacted, "Lever_1", 1);
	world.star.deliver();
	CHECK(at(world.first, Container::interacted, "Lever_1") == 1);
	CHECK(at(world.second, Container::interacted, "Lever_1") == 1);
	CHECK(world.first.game.shown == std::vector{ Key{ Container::interacted, "Lever_1" } });
	CHECK(world.second.game.shown.empty());

	const WorldState::View first = world.first.world.view();
	CHECK(first.applied == 1);
	CHECK(first.sent == 0); // applying it sent nothing back
	REQUIRE(first.changes.size() == 1);
	CHECK(first.changes[0].origin == net::host_player);
	CHECK(first.changes[0].change == WorldChange(EntryWrite{ Container::interacted, "Lever_1", 1 }));
	CHECK(first.changes[0].state == WorldState::State::applied);
	const WorldState::View second = world.second.world.view();
	CHECK(second.stored == 1);
	CHECK(second.changes[0].state == WorldState::State::stored);
	CHECK(world.host.world.view().sent == 1);
	CHECK(requests_in(world.star.host) == 0);
}

TEST_CASE(
	"a client's entry reaches the host and the other client, and is not applied twice at its origin", "[game][world]")
{
	WorldStar world;
	for (WorldPeer* peer : world.all())
	{
		peer->game.loaded.insert("Door_3");
	}
	world.first.game.play_write(Container::gpe_states, "Door_3", 1);
	world.star.deliver();
	CHECK(at(world.host, Container::gpe_states, "Door_3") == 1);
	CHECK(at(world.second, Container::gpe_states, "Door_3") == 1);
	CHECK(world.host.game.shown.size() == 1);
	CHECK(world.second.game.shown.size() == 1);
	// Its echo was equal here
	CHECK(world.first.game.shown.empty());
	CHECK(world.first.world.view().equal == 1);
	CHECK(world.first.world.view().sent == 1);
	CHECK(world.host.world.view().changes[0].origin == 1);
	CHECK(world.second.world.view().changes[0].origin == 1);
}

TEST_CASE("only a change is sent, an entry added with false included", "[game][world]")
{
	WorldStar world;
	world.host.game.play_write(Container::transient_interacted, "Zone_7", 0);
	world.host.game.play_write(Container::transient_interacted, "Zone_7", 0);
	world.star.deliver();
	CHECK(world.host.world.view().sent == 1);
	CHECK(has(world.first, Container::transient_interacted, "Zone_7"));
	CHECK(at(world.second, Container::transient_interacted, "Zone_7") == 0);

	// A writer whose key could not be read sends nothing
	CHECK(world.host.world.writer_started(std::nullopt));
	world.host.game.containers[1]["Zone_8"] = 1;
	world.host.world.writer_ended();
	world.star.deliver();
	CHECK(world.host.world.view().sent == 1);
}

TEST_CASE("an entry equal on the host is counted and still sent on", "[game][world]")
{
	WorldStar world;
	world.host.game.containers[0]["Chest_2"] = 1;
	world.first.game.play_write(Container::interacted, "Chest_2", 1);
	world.star.deliver();
	CHECK(world.host.world.view().equal == 1);
	CHECK(world.host.game.shown.empty());
	CHECK(at(world.second, Container::interacted, "Chest_2") == 1);
}

TEST_CASE("a chained entry the host's load step wrote reaches a machine without the object", "[game][world]")
{
	WorldStar world;
	// A boulder that opens a gate once broken: it saves, then its completion opens the gate, which saves after it. The
	// host and the breaker have both loaded; the other client has neither
	for (WorldPeer* peer : { &world.host, &world.first })
	{
		peer->game.loaded.insert("Boulder_1");
		peer->game.chains["Boulder_1"] = { Key{ Container::gpe_states, "Gate_1" } };
	}
	world.first.game.play_write(Container::gpe_states, "Boulder_1", 1);
	world.first.game.play_write(Container::gpe_states, "Gate_1", 1);
	world.star.deliver();
	// The host's load step of the boulder opened the gate: the breaker's gate entry came equal there and went on
	CHECK(world.host.world.view().equal == 1);
	CHECK(world.host.world.view().sent == 0);
	CHECK(at(world.second, Container::gpe_states, "Boulder_1") == 1);
	CHECK(at(world.second, Container::gpe_states, "Gate_1") == 1);
}

TEST_CASE("the writes a receiver's load step makes are not sent", "[game][world]")
{
	WorldStar world;
	for (WorldPeer* peer : world.all())
	{
		peer->game.loaded.insert("Boulder_1");
		peer->game.chains["Boulder_1"] = { Key{ Container::gpe_states, "Gate_1" } };
	}
	world.host.game.play_write(Container::gpe_states, "Boulder_1", 1);
	world.host.game.play_write(Container::gpe_states, "Gate_1", 1);
	world.star.deliver();
	CHECK(world.host.world.view().sent == 2);
	CHECK(requests_in(world.star.host) == 0);
	for (const WorldPeer* client : { &world.first, &world.second })
	{
		CHECK(at(*client, Container::gpe_states, "Gate_1") == 1);
		CHECK(client->world.view().sent == 0);
		// The boulder's load step opened the gate, so the host's gate entry was equal
		CHECK(client->world.view().applied == 1);
		CHECK(client->world.view().equal == 1);
	}

	// A lever runs its activations, then saves: its door's entry comes first
	for (WorldPeer* peer : world.all())
	{
		peer->game.loaded.insert("Lever_1");
		peer->game.chains["Lever_1"] = { Key{ Container::gpe_states, "Door_1" } };
	}
	world.host.game.pull("Lever_1");
	world.star.deliver();
	CHECK(world.host.world.view().sent == 4);
	for (const WorldPeer* client : { &world.first, &world.second })
	{
		CHECK(at(*client, Container::gpe_states, "Door_1") == 1);
		CHECK(client->world.view().sent == 0);
	}
}

TEST_CASE(
	"a rope's end play in a session writes nothing: the others' rope stays on, every entry alike", "[game][world]")
{
	WorldStar world;
	// Each machine's begin play gives the rope its default activation, which saves
	for (WorldPeer* peer : world.all())
	{
		peer->game.loaded.insert("Rope_1");
		peer->game.play_write(Container::gpe_states, "Rope_1", 1);
	}
	world.star.deliver();
	const std::uint64_t events = events_out(world.star.host);
	const std::uint64_t requests = requests_in(world.star.host);

	// A client quits, or walks out of the rope's area; then the host's area unloads
	world.second.game.loaded.erase("Rope_1");
	world.second.game.end_play("Rope_1");
	world.host.game.loaded.erase("Rope_1");
	world.host.game.end_play("Rope_1");
	world.star.deliver();
	for (WorldPeer* peer : world.all())
	{
		CHECK(at(*peer, Container::gpe_states, "Rope_1") == 1);
		CHECK(peer->game.shown.empty());
	}
	CHECK(events_out(world.star.host) == events);
	CHECK(requests_in(world.star.host) == requests);
	CHECK(world.second.world.view().unloads == 1);
	CHECK(world.host.world.view().unloads == 1);
	CHECK(world.first.world.view().unloads == 0);

	// A client loading the host's game unloads its own areas: nothing written, so its check finds the host's entry
	Star loading(1);
	WorldPeer client(loading.client(0));
	loading.client(0).replicator.hold();
	client.game.containers[2]["Rope_2"] = 1;
	client.game.end_play("Rope_2");
	CHECK(at(client, Container::gpe_states, "Rope_2") == 1);
	CHECK(loading.wires.packets.empty());

	// Out of a session the game saves as it does
	Wires wires;
	Peer alone(wires, net::host_player);
	WorldPeer peer(alone);
	peer.game.containers[2]["Rope_1"] = 1;
	peer.game.end_play("Rope_1");
	CHECK(at(peer, Container::gpe_states, "Rope_1") == 0);
	CHECK(peer.world.view().unloads == 0);
	CHECK(wires.packets.empty());
}

TEST_CASE("under a race the host's last write wins everywhere, the client applying its echo", "[game][world]")
{
	WorldStar world;
	world.host.game.play_write(Container::gpe_states, "Switch_4", 1);
	world.first.game.play_write(Container::gpe_states, "Switch_4", 0);
	world.star.deliver();
	for (const WorldPeer* peer : world.all())
	{
		CHECK(at(*peer, Container::gpe_states, "Switch_4") == 0);
	}
	// The client took the host's true, then its own false back
	CHECK(world.first.world.view().applied == 0);
	CHECK(world.first.world.view().stored == 2);
}

TEST_CASE("an entry the host writes while a client loads its join snapshot reaches it after the cut", "[game][world]")
{
	Star star(1);
	WorldPeer host(star.host);
	WorldPeer client(star.client(0));
	star.client(0).replicator.hold();
	star.deliver();

	host.game.play_write(Container::interacted, "Before", 1);
	const SnapshotCut cut = star.host.replicator.cut();
	client.game.load(host.game);
	host.game.play_write(Container::interacted, "After", 1);
	star.deliver();
	star.client(0).replicator.cut_received(cut);
	star.deliver();
	star.client(0).replicator.in_game();

	CHECK(at(client, Container::interacted, "Before") == 1);
	CHECK(at(client, Container::interacted, "After") == 1);
	REQUIRE(client.world.view().changes.size() == 1);
	CHECK(client.world.view().changes[0].change == WorldChange(EntryWrite{ Container::interacted, "After", 1 }));
}

TEST_CASE("a platform's move sends its destination at its start, after the tick's other changes", "[game][world]")
{
	WorldStar world;
	for (WorldPeer* peer : world.all())
	{
		peer->game.loaded.insert("Elevator_1");
		peer->game.containers[3]["Elevator_1"] = 0;
		peer->game.moving["Elevator_1"] = 0;
	}
	// The lever moves the platform, then saves: the receivers see the lever first
	world.host.game.move("Elevator_1", 1, false);
	world.host.game.play_write(Container::interacted, "Lever_9", 1);
	world.star.deliver();
	CHECK(world.first.game.moving.at("Elevator_1") == 0);
	world.host.world.tick();
	world.star.deliver();
	const std::vector<WorldState::Record> changes = world.first.world.view().changes;
	REQUIRE(changes.size() == 2);
	CHECK(std::holds_alternative<EntryWrite>(changes[1].change));
	CHECK(std::get<EntryWrite>(changes[1].change).key == "Lever_9");
	CHECK(changes[0].change == WorldChange(EntryWrite{ Container::moving_platforms, "Elevator_1", 1 }));
	CHECK(world.first.game.moving.at("Elevator_1") == 1);
	CHECK(world.second.game.moving.at("Elevator_1") == 1);

	// The host's end arrives equal
	world.host.game.move_end("Elevator_1");
	world.star.deliver();
	CHECK(world.first.world.view().equal == 1);

	// A client's call: the host moves at its start; the client's own end, after its echo, sends nothing
	world.second.game.move("Elevator_1", 0, false);
	world.second.world.tick();
	world.star.deliver();
	CHECK(world.host.game.moving.at("Elevator_1") == 0);
	CHECK(at(world.second, Container::moving_platforms, "Elevator_1") == 0);
	const std::uint64_t sent = world.second.world.view().sent;
	world.second.game.move_end("Elevator_1");
	CHECK(world.second.world.view().sent == sent);
}

TEST_CASE("a move to where the entry is, an instant move and a move the subsystem made send nothing at the start",
	"[game][world]")
{
	WorldStar world;
	for (WorldPeer* peer : world.all())
	{
		peer->game.loaded.insert("Platform_2");
		peer->game.containers[3]["Platform_2"] = 1;
		peer->game.moving["Platform_2"] = 1;
	}
	world.host.game.move("Platform_2", 1, false);
	world.host.world.tick();
	CHECK(world.host.world.view().sent == 0);

	// An instant move saves at once: the end's write goes, the start does not
	world.host.game.move("Platform_2", 0, true);
	world.host.world.tick();
	world.star.deliver();
	CHECK(world.host.world.view().sent == 1);
	CHECK(world.first.game.moving.at("Platform_2") == 0);
	// The client's own move from the apply was not queued
	world.first.world.tick();
	CHECK(world.first.world.view().sent == 0);

	// Two starts of one platform before a tick: the last
	world.host.game.move("Platform_2", 1, false);
	world.host.game.move("Platform_2", 0, false);
	world.host.world.tick();
	CHECK(world.host.world.view().sent == 1);
}

TEST_CASE("a rest runs on every machine, and the writes its resets make are sent", "[game][world]")
{
	WorldStar world;
	// Each machine has its own trigger zones loaded, each used
	world.host.game.zones = { "Zone_A" };
	world.first.game.zones = { "Zone_B" };
	world.second.game.zones = { "Zone_C" };
	for (WorldPeer* peer : world.all())
	{
		for (const char* zone : { "Zone_A", "Zone_B", "Zone_C" })
		{
			peer->game.containers[1][zone] = 1;
		}
	}
	world.first.game.play_rest();
	world.star.deliver();
	for (const WorldPeer* peer : world.all())
	{
		CHECK(peer->game.rests == 1);
		for (const char* zone : { "Zone_A", "Zone_B", "Zone_C" })
		{
			CHECK(at(*peer, Container::transient_interacted, zone) == 0);
		}
	}
	CHECK(world.first.world.view().echoes == 1);
	// The resting client sent its zone and the rest; the host and the other client their own zones only
	CHECK(world.first.world.view().sent == 2);
	CHECK(world.host.world.view().sent == 1);
	CHECK(world.second.world.view().sent == 1);
}

TEST_CASE("a heal runs on every machine once, the outermost call only", "[game][world]")
{
	WorldStar world;
	world.second.game.play_heal(HealKind::party);
	world.star.deliver();
	for (const WorldPeer* peer : world.all())
	{
		CHECK(peer->game.heals == std::array{ 1, 1 });
	}
	CHECK(world.second.world.view().sent == 1);
	CHECK(world.second.world.view().changes[0].change == WorldChange(HealCall{ HealKind::party }));
	CHECK(world.host.world.view().sent == 0);
	CHECK(world.first.world.view().sent == 0);
	CHECK(world.second.world.view().echoes == 1);

	world.host.game.play_heal(HealKind::full);
	world.star.deliver();
	CHECK(world.first.game.heals == std::array{ 2, 1 });
	CHECK(world.first.world.view().changes[0].change == WorldChange(HealCall{ HealKind::full }));
}

TEST_CASE("a heal with no world controller waits, and two of a kind heal once", "[game][world]")
{
	WorldStar world;
	world.first.game.world_controller = false;
	world.host.game.play_heal(HealKind::full);
	world.host.game.play_heal(HealKind::full);
	world.star.deliver();
	CHECK(world.first.game.heals == std::array{ 0, 0 });
	CHECK(world.first.world.view().waiting == 1);
	CHECK(world.first.world.view().changes[0].state == WorldState::State::waiting);
	world.first.world.tick();
	CHECK(world.first.game.heals == std::array{ 0, 0 });

	world.first.game.world_controller = true;
	world.first.world.tick();
	CHECK(world.first.game.heals == std::array{ 1, 0 });
	CHECK(world.first.world.view().waiting == 0);
	CHECK(world.first.world.view().changes[0].state == WorldState::State::applied);
	CHECK(world.first.world.view().changes[1].state == WorldState::State::applied);
	CHECK(world.first.world.view().sent == 0);

	// The host sends a client's heal on when it runs it
	world.host.game.world_controller = false;
	world.second.game.play_heal(HealKind::party);
	world.star.deliver();
	CHECK(world.first.game.heals == std::array{ 1, 0 });
	world.host.game.world_controller = true;
	world.host.world.tick();
	world.star.deliver();
	CHECK(world.host.game.heals == std::array{ 3, 1 });
	CHECK(world.first.game.heals == std::array{ 2, 1 });
	CHECK(world.second.game.heals == std::array{ 3, 1 });
}

TEST_CASE("another player's rest and party heal leave a notice where they run, none at their origin", "[game][world]")
{
	using Notice = WorldState::Notice;
	WorldStar world;
	const net::PlayerId second = world.star.client(1).id;
	world.second.game.play_rest();
	world.star.deliver();
	CHECK(world.host.world.take_notices() == std::vector{ Notice{ Notice::Kind::rest, second } });
	CHECK(world.first.world.take_notices() == std::vector{ Notice{ Notice::Kind::rest, second } });
	CHECK(world.second.world.take_notices().empty());
	CHECK(world.first.world.take_notices().empty());

	// A full heal (a rest's, a game action's) says nothing of its own; a party heal waiting says it when it runs
	const net::PlayerId first = world.star.client(0).id;
	world.host.game.world_controller = false;
	world.second.game.play_heal(HealKind::full);
	world.first.game.play_heal(HealKind::party);
	world.star.deliver();
	CHECK(world.host.world.take_notices().empty());
	CHECK(world.second.world.take_notices().empty());
	world.host.game.world_controller = true;
	world.host.world.tick();
	world.star.deliver();
	CHECK(world.host.world.take_notices() == std::vector{ Notice{ Notice::Kind::heal, first } });
	CHECK(world.second.world.take_notices() == std::vector{ Notice{ Notice::Kind::heal, first } });
	CHECK(world.first.world.take_notices().empty());
}

TEST_CASE("a rest's full heal and a party heal play the heal's effects on every machine, a full heal alone none",
	"[game][world]")
{
	WorldStar world;
	// A rest point's menu: the rest at its black screen, then its full heal as its animation ends
	world.second.game.play_rest();
	world.second.game.play_heal(HealKind::full);
	world.star.deliver();
	CHECK(world.host.game.shows == std::vector{ HealShow::rest });
	CHECK(world.first.game.shows == std::vector{ HealShow::rest });
	CHECK(world.second.game.shows.empty()); // its echo is skipped
	CHECK(world.second.game.shown_here == std::vector{ HealShow::rest });

	// A full heal with no rest before it (a game action's) shows nothing; the rest's mark went with its heal
	world.second.game.play_heal(HealKind::full);
	world.star.deliver();
	CHECK(world.host.game.shows == std::vector{ HealShow::rest, HealShow::none });
	CHECK(world.second.game.shown_here == std::vector{ HealShow::rest });

	// Another player's rest does not mark this machine's own full heal
	world.first.game.play_rest();
	world.star.deliver();
	world.host.game.play_heal(HealKind::full);
	world.star.deliver();
	CHECK(world.host.game.shown_here == std::vector<HealShow>{});
	CHECK(world.first.game.shows.back() == HealShow::none);

	// A party heal waiting for a world controller shows when it runs
	world.host.game.world_controller = false;
	world.first.game.play_heal(HealKind::party);
	world.star.deliver();
	CHECK(world.host.game.shows.size() == 2);
	world.host.game.world_controller = true;
	world.host.world.tick();
	world.star.deliver();
	CHECK(world.host.game.shows.back() == HealShow::heal);
	CHECK(world.second.game.shows.back() == HealShow::heal);
	CHECK(world.first.game.shown_here == std::vector{ HealShow::heal });
}

TEST_CASE("out of a session a rest and a heal play nothing on the others' characters", "[game][world]")
{
	Wires wires;
	Peer alone(wires, net::host_player);
	WorldPeer peer(alone);
	peer.game.play_rest();
	peer.game.play_heal(HealKind::full);
	peer.game.play_heal(HealKind::party);
	CHECK(peer.game.shown_here.empty());
}

TEST_CASE("starting over from a snapshot drops the heals waiting: the snapshot holds them", "[game][world]")
{
	WorldStar world;
	world.first.game.world_controller = false;
	world.host.game.play_heal(HealKind::party);
	world.star.deliver();
	Peer& client = world.star.client(0);
	client.replicator.hold();
	client.replicator.cut_received(world.star.host.replicator.cut());
	client.replicator.in_game();
	world.first.game.world_controller = true;
	world.first.world.tick();
	CHECK(world.first.game.heals == std::array{ 0, 0 });
	CHECK(world.first.world.view().changes[0].state == WorldState::State::dropped);
}

TEST_CASE("a rest point and a map section reach every machine, whatever level it is in", "[game][world]")
{
	WorldStar world;
	world.second.game.spawn_points["Lumiere"] = { "SpawnPoint.Lumiere.Square" };
	world.first.game.unlock("Lumiere", "SpawnPoint.Lumiere.Square");
	world.first.game.reveal(12);
	world.first.game.reveal(12);
	world.star.deliver();
	for (const WorldPeer* peer : world.all())
	{
		CHECK(peer->game.spawn_points.at("Lumiere") == std::set<std::string>{ "SpawnPoint.Lumiere.Square" });
		CHECK(peer->game.sections == std::vector<std::uint8_t>{ 12 });
	}
	CHECK(world.first.world.view().sent == 2);
	CHECK(world.second.world.view().equal == 1);
	CHECK(world.second.world.view().applied == 1);
	// The echoes were there already
	CHECK(world.first.world.view().equal == 2);

	// A set the host has is not sent on
	world.host.game.sections.push_back(40);
	world.second.game.reveal(40);
	world.star.deliver();
	CHECK(world.host.world.view().equal == 1);
	CHECK(world.first.game.sections == std::vector<std::uint8_t>{ 12 });
}

TEST_CASE("nothing a machine writes while another machine's cinematic plays there is sent; the origin's applies",
	"[game][world]")
{
	WorldStar world;
	for (WorldPeer* peer : world.all())
	{
		peer->game.loaded.insert("Elevator_1");
		peer->game.containers[3]["Elevator_1"] = 0;
		peer->game.moving["Elevator_1"] = 0;
	}
	world.first.in_copy = true;
	world.first.game.play_write(Container::interacted, "Lever_9", 1);
	world.first.game.move("Elevator_1", 1, false);
	world.first.game.unlock("Lumiere", "SpawnPoint.Lumiere.Square");
	world.first.game.reveal(12);
	world.first.game.play_heal(HealKind::party);
	world.first.world.tick();
	world.star.deliver();
	CHECK(world.first.world.view().sent == 0);
	CHECK(world.host.world.view().changes.empty());
	CHECK_FALSE(has(world.second, Container::interacted, "Lever_9"));
	CHECK(world.second.game.moving.at("Elevator_1") == 0);
	CHECK_FALSE(world.second.game.spawn_points.contains("Lumiere"));
	CHECK(world.second.game.sections.empty());
	CHECK(world.second.game.heals == std::array{ 0, 0 });

	// The origin's writes are applied in the copy
	world.host.game.play_write(Container::interacted, "Chest_3", 1);
	world.host.game.play_heal(HealKind::full);
	world.star.deliver();
	CHECK(at(world.first, Container::interacted, "Chest_3") == 1);
	CHECK(world.first.game.heals == std::array{ 2, 1 });

	// The copy over, its writes go again
	world.first.in_copy = false;
	world.first.game.play_write(Container::interacted, "Lever_10", 1);
	world.star.deliver();
	CHECK(at(world.second, Container::interacted, "Lever_10") == 1);
}

TEST_CASE("a client's press on a chest is claimed from the host first, then runs", "[game][world]")
{
	WorldStar world;
	world.first.game.at_hand.insert("Chest_1");
	CHECK_FALSE(world.first.game.press("Chest_1"));
	CHECK(world.first.game.opened.empty());
	// A second press while the claim is out sends nothing more
	CHECK_FALSE(world.first.game.press("Chest_1"));
	CHECK(requests_in(world.star.host) == 0);
	world.star.deliver();
	CHECK(world.first.game.opened == std::vector<std::string>{ "Chest_1" });
	CHECK(at(world.host, Container::interacted, "Chest_1") == 1);
	CHECK(at(world.second, Container::interacted, "Chest_1") == 1);
	// The claim, the opening's entry and the release
	CHECK(requests_in(world.star.host) == 3);
	CHECK(world.host.world.view().claims.empty());
	CHECK(world.host.world.view().granted == 1);

	// Opened, it is refused to the next
	world.second.game.at_hand.insert("Chest_1");
	CHECK_FALSE(world.second.game.press("Chest_1"));
	world.star.deliver();
	CHECK(world.second.game.opened.empty());
	CHECK(world.host.world.view().refused == 1);
}

TEST_CASE("two clients at one chest: one is granted, the other refused", "[game][world]")
{
	WorldStar world;
	for (WorldPeer* client : { &world.first, &world.second })
	{
		client->game.at_hand.insert("Chest_5");
		CHECK_FALSE(client->game.press("Chest_5"));
	}
	world.star.deliver();
	CHECK(world.first.game.opened == std::vector<std::string>{ "Chest_5" });
	CHECK(world.second.game.opened.empty());
	CHECK(world.host.world.view().granted == 1);
	CHECK(world.host.world.view().refused == 1);
	for (const WorldPeer* peer : world.all())
	{
		CHECK(at(*peer, Container::interacted, "Chest_5") == 1);
	}
}

TEST_CASE("the host's own press is skipped while a client holds the chest", "[game][world]")
{
	WorldStar world;
	world.first.game.at_hand.insert("Chest_6");
	CHECK_FALSE(world.first.game.press("Chest_6"));
	// The claim reaches the host, not yet its answer
	auto& packets = world.star.wires.packets;
	REQUIRE(packets.size() == 1);
	const e33::tests::Packet claim = packets.front();
	packets.pop_front();
	world.star.host.replicator.message(claim.from, claim.data);
	CHECK(world.host.world.view().claims == std::vector{ WorldState::Claim{ "Chest_6", 1 } });
	CHECK(world.host.world.pressed("Chest_6") == WorldState::Press::held);
	CHECK(world.host.world.pressed("Chest_7") == WorldState::Press::go);
	world.star.deliver();
	CHECK(world.host.world.view().claims.empty());
	CHECK(world.first.game.opened == std::vector<std::string>{ "Chest_6" });
}

TEST_CASE("a grant for a chest no longer at hand is released at once", "[game][world]")
{
	WorldStar world;
	world.first.game.at_hand.insert("Chest_8");
	CHECK_FALSE(world.first.game.press("Chest_8"));
	world.first.game.at_hand.clear();
	world.star.deliver();
	CHECK(world.first.game.opened.empty());
	CHECK_FALSE(has(world.host, Container::interacted, "Chest_8"));
	CHECK(world.host.world.view().claims.empty());
	// The next press claims again
	world.first.game.at_hand.insert("Chest_8");
	CHECK_FALSE(world.first.game.press("Chest_8"));
	world.star.deliver();
	CHECK(world.first.game.opened == std::vector<std::string>{ "Chest_8" });
}

TEST_CASE("a leaving player's claim is released", "[game][world]")
{
	WorldStar world;
	world.first.game.at_hand.insert("Chest_9");
	CHECK_FALSE(world.first.game.press("Chest_9"));
	auto& packets = world.star.wires.packets;
	const e33::tests::Packet claim = packets.front();
	packets.clear();
	world.star.host.replicator.message(claim.from, claim.data);
	REQUIRE(world.host.world.view().claims.size() == 1);
	world.star.host.replicator.player_left(1);
	CHECK(world.host.world.view().claims.empty());
	CHECK(world.host.world.pressed("Chest_9") == WorldState::Press::go);
}

TEST_CASE("a client whose grant a snapshot overtook releases its claim from the snapshot", "[game][world]")
{
	WorldStar world;
	Peer& client = world.star.client(0);
	world.first.game.at_hand.insert("Chest_10");
	CHECK_FALSE(world.first.game.press("Chest_10"));
	// The host grants it; the client starts over from a snapshot that holds the grant, dropping it
	client.replicator.hold();
	world.star.deliver();
	REQUIRE(world.host.world.view().claims.size() == 1);
	client.replicator.cut_received(world.star.host.replicator.cut());
	client.replicator.in_game();
	world.star.deliver();
	CHECK(world.first.game.opened.empty());
	CHECK(world.host.world.view().claims.empty());
	CHECK(world.host.world.pressed("Chest_10") == WorldState::Press::go);
}

TEST_CASE("outside the host's game a press runs, and nothing is sent", "[game][world]")
{
	Wires wires;
	Peer alone(wires, net::host_player);
	WorldPeer peer(alone);
	CHECK(peer.game.press("Chest_1"));
	peer.game.play_rest();
	peer.game.move("Platform_1", 1, false);
	peer.world.tick();
	CHECK(wires.packets.empty());
	CHECK(peer.world.view().sent == 0);

	// A client holding with no snapshot yet: its own game, which the snapshot replaces
	Star star(1);
	WorldPeer client(star.client(0));
	star.client(0).replicator.hold();
	CHECK(client.game.press("Chest_1"));
	CHECK(star.wires.packets.empty());
}

TEST_CASE(
	"another player's read of a document this player reads is stored, not shown, until its put away", "[game][world]")
{
	WorldStar world;
	for (WorldPeer* peer : world.all())
	{
		peer->game.loaded.insert("Cube_1");
		peer->game.loaded.insert("Lever_1");
	}
	// Both clients open the same reading cube; the second puts it away first
	world.first.world.reading_started("Cube_1");
	world.second.world.reading_started("Cube_1");
	CHECK_FALSE(world.second.world.read_elsewhere());
	world.second.game.play_write(Container::interacted, "Cube_1", 1);
	world.second.world.reading_ended();
	world.star.deliver();
	CHECK(world.host.game.shown == std::vector{ Key{ Container::interacted, "Cube_1" } });
	// Its load step would destroy the cube under the first reader's open document
	CHECK(at(world.first, Container::interacted, "Cube_1") == 1);
	CHECK(world.first.game.shown.empty());
	CHECK(world.first.world.view().changes[0].state == WorldState::State::stored);
	CHECK(world.first.world.read_elsewhere());

	// Other entries still show meanwhile
	world.host.game.play_write(Container::interacted, "Lever_1", 1);
	world.host.game.play_write(Container::gpe_states, "Cube_1", 1);
	world.star.deliver();
	CHECK(world.first.game.shown
		  == std::vector{ Key{ Container::interacted, "Lever_1" }, Key{ Container::gpe_states, "Cube_1" } });
	CHECK(world.first.world.read_elsewhere());

	// The first reader's own put away writes the same entry: nothing goes out
	world.first.game.play_write(Container::interacted, "Cube_1", 1);
	world.first.world.reading_ended();
	CHECK_FALSE(world.first.world.read_elsewhere());
	world.star.deliver();
	CHECK(world.first.world.view().sent == 0);
	CHECK(world.host.game.shown.size() == 1);

	// A snapshot to start over from ends a reading
	world.first.world.reading_started("Cube_2");
	world.first.world.reset();
	world.first.game.loaded.insert("Cube_2");
	world.host.game.play_write(Container::interacted, "Cube_2", 1);
	world.star.deliver();
	CHECK(world.first.game.shown.back() == Key{ Container::interacted, "Cube_2" });
	CHECK_FALSE(world.first.world.read_elsewhere());
}

TEST_CASE("a trigger zone in play on one machine is held on the others until it ends there", "[game][world]")
{
	WorldStar world;
	world.first.world.zone_started("Zone_1");
	world.star.deliver();
	CHECK_FALSE(world.first.world.zone_held("Zone_1"));
	CHECK(world.host.world.zone_held("Zone_1"));
	CHECK(world.second.world.zone_held("Zone_1"));
	CHECK_FALSE(world.host.world.zone_held("Zone_2"));
	CHECK(world.host.world.view().zones == std::vector{ WorldState::Zone{ "Zone_1", 1 } });
	CHECK(world.second.world.view().zones == std::vector{ WorldState::Zone{ "Zone_1", 1 } });
	CHECK(world.host.world.view().zones_held == 1);
	CHECK(world.first.world.view().zones_held == 0);

	// Started again while it plays, nothing more goes
	world.first.world.zone_started("Zone_1");
	CHECK(world.star.wires.packets.empty());
	world.first.world.zone_ended("Zone_1");
	world.star.deliver();
	for (WorldPeer* peer : world.all())
	{
		CHECK_FALSE(peer->world.zone_held("Zone_1"));
		CHECK(peer->world.view().zones.empty());
	}
	// An end with no start sends nothing
	world.first.world.zone_ended("Zone_1");
	CHECK(world.star.wires.packets.empty());

	world.host.world.zone_started("Zone_3");
	world.star.deliver();
	CHECK_FALSE(world.host.world.zone_held("Zone_3"));
	CHECK(world.first.world.zone_held("Zone_3"));
	CHECK(world.second.world.view().zones == std::vector{ WorldState::Zone{ "Zone_3", net::host_player } });
}

TEST_CASE("two players' runs of one zone are each held until each ends", "[game][world]")
{
	WorldStar world;
	world.host.world.zone_started("Zone_1");
	world.first.world.zone_started("Zone_1");
	world.star.deliver();
	CHECK(world.second.world.view().zones
		  == std::vector{ WorldState::Zone{ "Zone_1", net::host_player }, WorldState::Zone{ "Zone_1", 1 } });
	CHECK(world.first.world.view().zones == std::vector{ WorldState::Zone{ "Zone_1", net::host_player } });

	world.host.world.zone_ended("Zone_1");
	world.star.deliver();
	CHECK(world.second.world.zone_held("Zone_1"));
	CHECK(world.host.world.zone_held("Zone_1"));
	CHECK_FALSE(world.first.world.zone_held("Zone_1"));

	world.first.world.zone_ended("Zone_1");
	world.star.deliver();
	for (WorldPeer* peer : world.all())
	{
		CHECK_FALSE(peer->world.zone_held("Zone_1"));
	}
}

TEST_CASE("a leaving client's zones end on every machine", "[game][world]")
{
	WorldStar world;
	world.first.world.zone_started("Zone_1");
	world.star.deliver();
	REQUIRE(world.second.world.zone_held("Zone_1"));
	world.star.host.replicator.player_left(1);
	world.star.deliver();
	CHECK_FALSE(world.host.world.zone_held("Zone_1"));
	CHECK_FALSE(world.second.world.zone_held("Zone_1"));
}

TEST_CASE(
	"a client starting over from a snapshot ends its own zones and takes the others' from the cut", "[game][world]")
{
	WorldStar world;
	world.host.world.zone_started("Zone_H");
	world.second.world.zone_started("Zone_S");
	world.first.world.zone_started("Zone_F");
	world.star.deliver();

	// Its game goes as the snapshot loads: the zone's end play cannot be sent while it holds
	Peer& client = world.star.client(0);
	client.replicator.hold();
	world.first.world.zone_ended("Zone_F");
	CHECK(world.star.wires.packets.empty());
	client.replicator.cut_received(world.star.host.replicator.cut());
	client.replicator.in_game();
	world.star.deliver();
	CHECK(world.first.world.view().zones
		  == std::vector{ WorldState::Zone{ "Zone_H", net::host_player }, WorldState::Zone{ "Zone_S", 2 } });
	CHECK_FALSE(world.host.world.zone_held("Zone_F"));
	CHECK_FALSE(world.second.world.zone_held("Zone_F"));
	CHECK(world.second.world.zone_held("Zone_H"));

	// Started anew, it goes again
	world.first.world.zone_started("Zone_F");
	world.star.deliver();
	CHECK(world.host.world.zone_held("Zone_F"));
}

TEST_CASE(
	"a client loading the host's game holds its zones' runs, the host's arrival running the zone", "[game][world]")
{
	WorldStar world;
	// A travel: the client holds before the snapshot's cut is known, and its pawn spawns into the arrival's zone
	Peer& client = world.star.client(0);
	client.replicator.hold();
	CHECK(world.first.world.zone_held("Zone_A"));
	client.replicator.cut_received(world.star.host.replicator.cut());

	// The host arrives first: its start waits among the client's held events, past the cut
	world.host.world.zone_started("Zone_A");
	world.star.deliver();
	CHECK(world.first.world.view().zones.empty());
	CHECK(world.first.world.zone_held("Zone_A"));
	CHECK(world.first.world.view().zones_held == 2);
	CHECK(world.host.world.view().zones.empty());

	// In the host's game the host's run holds it, until it ends there
	client.replicator.in_game();
	CHECK(world.first.world.view().zones == std::vector{ WorldState::Zone{ "Zone_A", net::host_player } });
	CHECK(world.first.world.zone_held("Zone_A"));
	world.host.world.zone_ended("Zone_A");
	world.star.deliver();
	CHECK_FALSE(world.first.world.zone_held("Zone_A"));
	CHECK_FALSE(world.first.world.zone_held("Zone_B"));
}

TEST_CASE("out of a session a zone's start sends nothing and holds nothing", "[game][world]")
{
	Wires wires;
	Peer alone(wires, net::host_player);
	WorldPeer peer(alone);
	peer.world.zone_started("Zone_1");
	peer.world.zone_ended("Zone_1");
	CHECK(wires.packets.empty());
	CHECK_FALSE(peer.world.zone_held("Zone_1"));
}

TEST_CASE("a malformed world request or event is dropped", "[game][world]")
{
	WorldStar world;
	Peer& client = world.star.client(0);
	CHECK(client.replicator.request(world.first.world, 1, bytes_of({ 4, 1, 'A', 1 }))); // no such container
	CHECK(client.replicator.request(world.first.world, 1, bytes_of({ 0, 1, 'A', 2 }))); // a bool of 2
	CHECK(client.replicator.request(world.first.world, 1, bytes_of({ 0, 1, 'A' }))); // cut short
	CHECK(client.replicator.request(world.first.world, 4, bytes_of({ 0 }))); // a rest with more after it
	CHECK(client.replicator.request(world.first.world, 5, bytes_of({ 3 }))); // no such heal
	CHECK(client.replicator.request(world.first.world, 7, bytes_of({ 1, 'A', 1 }))); // an answer is an event
	CHECK(client.replicator.request(world.first.world, 9, bytes_of({}))); // a zone with no key
	CHECK(client.replicator.request(world.first.world, 10, bytes_of({ 1, 'Z', 0 }))); // a zone with more after it
	CHECK(client.replicator.request(world.first.world, 11, bytes_of({}))); // no such type
	world.star.deliver();
	CHECK(world.host.world.view().malformed == 9);
	CHECK(world.host.world.view().zones.empty());
	CHECK(world.host.world.view().changes.empty());
	CHECK(events_out(world.star.host) == 0);

	world.star.host.replicator.emit(world.host.world, 6, bytes_of({ 1, 'A' })); // a claim is a request
	world.star.deliver();
	CHECK(world.first.world.view().malformed == 1);
	CHECK(world.second.world.view().malformed == 1);

	// A platform's destination is any byte
	CHECK(client.replicator.request(world.first.world, 1, bytes_of({ 3, 1, 'P', 2 })));
	world.star.deliver();
	CHECK(at(world.host, Container::moving_platforms, "P") == 2);
}

TEST_CASE("the world index finds the live object loaded with an entry", "[game][world]")
{
	std::set<WorldIndex::Ref> alive{ 1, 2, 3 };
	WorldIndex index(
		[&](WorldIndex::Ref ref)
		{
			return alive.contains(ref);
		});
	using Kind = WorldIndex::Kind;
	index.record(Container::interacted, 10, { Kind::old_base, 1 });
	// The same name in another container is another entry
	index.record(Container::gpe_states, 10, { Kind::gpe, 2 });
	index.record(Container::moving_platforms, 11, { Kind::platform, 0 }); // no object
	CHECK(index.size() == 2);
	CHECK(index.find(Container::interacted, 10) == WorldIndex::Object{ Kind::old_base, 1 });
	CHECK(index.find(Container::gpe_states, 10) == WorldIndex::Object{ Kind::gpe, 2 });
	CHECK_FALSE(index.find(Container::transient_interacted, 10));
	CHECK_FALSE(index.find(Container::moving_platforms, 11));

	// The object loaded last with the key is the one
	index.record(Container::interacted, 10, { Kind::old_base, 3 });
	CHECK(index.find(Container::interacted, 10) == WorldIndex::Object{ Kind::old_base, 3 });
	CHECK(index.size() == 2);
}

TEST_CASE("the world index drops an object gone, when it is looked up and at a map change", "[game][world]")
{
	std::set<WorldIndex::Ref> alive{ 1, 2, 3 };
	WorldIndex index(
		[&](WorldIndex::Ref ref)
		{
			return alive.contains(ref);
		});
	using Kind = WorldIndex::Kind;
	index.record(Container::interacted, 1, { Kind::interaction, 1 });
	index.record(Container::gpe_states, 2, { Kind::destructible, 2 });
	index.record(Container::gpe_states, 3, { Kind::flip_flop, 3 });
	alive.erase(1);
	CHECK_FALSE(index.find(Container::interacted, 1));
	CHECK(index.size() == 2);

	alive.erase(2);
	index.prune();
	CHECK(index.size() == 1);
	CHECK(index.find(Container::gpe_states, 3) == WorldIndex::Object{ Kind::flip_flop, 3 });
	CHECK(to_string(Kind::platform) == "moving platform");
	CHECK(to_string(Kind::enviro) == "breakable");
}

TEST_CASE("a ride's end is told once whether this machine applied its move", "[game][world]")
{
	AppliedMoves moves(
		[](AppliedMoves::Ref)
		{
			return true;
		});
	moves.started(1, true);
	moves.started(2, false);
	CHECK(moves.ended(1));
	CHECK_FALSE(moves.ended(1));
	CHECK_FALSE(moves.ended(2));

	// The platform's latest move decides: this machine's own replaces an applied one, and the other way round
	moves.started(1, true);
	moves.started(1, false);
	CHECK_FALSE(moves.ended(1));
	moves.started(2, false);
	moves.started(2, true);
	moves.started(2, true);
	CHECK(moves.size() == 1);
	CHECK(moves.ended(2));

	moves.started(0, true); // no platform
	CHECK(moves.size() == 0);
}

TEST_CASE("a ride's start played here keeps its end, whichever move ends it", "[game][world]")
{
	AppliedMoves moves(
		[](AppliedMoves::Ref)
		{
			return true;
		});
	// This machine's own start and move, then another machine's move of the platform before the end
	moves.begun(1);
	moves.started(1, false);
	moves.started(1, true);
	CHECK_FALSE(moves.ended(1));
	// That end undid the start: the next applied move's end is skipped again
	moves.started(1, true);
	CHECK(moves.ended(1));

	// An applied move overtaken by this machine's own start
	moves.started(2, true);
	moves.begun(2);
	moves.started(2, false);
	CHECK(moves.size() == 1);
	CHECK_FALSE(moves.ended(2));
	CHECK(moves.size() == 0);

	moves.begun(0); // no platform
	CHECK(moves.size() == 0);
}

TEST_CASE("the applied moves drop a platform gone at a map change", "[game][world]")
{
	std::set<AppliedMoves::Ref> alive{ 1, 2 };
	AppliedMoves moves(
		[&](AppliedMoves::Ref ref)
		{
			return alive.contains(ref);
		});
	moves.started(1, true);
	moves.started(2, true);
	alive.erase(1);
	moves.prune();
	CHECK(moves.size() == 1);
	CHECK_FALSE(moves.ended(1));
	CHECK(moves.ended(2));
}

TEST_CASE("a change reads as the logs and the dev window show it", "[game][world]")
{
	CHECK(describe(EntryWrite{ Container::interacted, "Chest_12", 1 }) == "InteractedObjects Chest_12 = 1");
	CHECK(describe(EntryWrite{ Container::moving_platforms, "Elevator", 2 }) == "MovingPlatformsStates Elevator = 2");
	CHECK(describe(SpawnPointAdd{ "Lumiere", "SpawnPoint.A" }) == "spawn point SpawnPoint.A in Lumiere");
	CHECK(describe(MapSectionAdd{ 12 }) == "map section 12");
	CHECK(describe(RestCall{}) == "rest");
	CHECK(describe(HealCall{ HealKind::party }) == "heal party");
	CHECK(to_string(Container::transient_interacted) == "TransientInteractedObjects");
	CHECK(to_string(Container::gpe_states) == "GPE_States");
	CHECK(to_string(WorldState::State::stored) == "no object");
}
