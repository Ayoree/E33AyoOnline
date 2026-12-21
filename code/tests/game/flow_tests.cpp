// The join and leave flows of host and client over fake games and a hand-carried link, and the game messages.
#include "flow.hpp"
#include "gvas_builder.hpp"
#include "messages.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <deque>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace e33::game;
using e33::tests::GvasBuilder;

namespace
{

std::vector<std::byte> save(std::int32_t gold, const std::string& map = "Level_Lumiere",
	const std::vector<std::pair<std::string, std::int32_t>>& interacted = { { "a", 1 } })
{
	GvasBuilder builder;
	builder.int_property("Gold", gold).name_property("MapToLoad", map).map_property("InteractedObjects", interacted);
	return builder.finish();
}

class FakeGame final : public Game
{
public:
	Busy busy_value = Busy::none;
	bool paused = false;
	int pause_calls = 0;
	std::vector<std::byte> state = save(100);
	std::optional<std::string> snapshot_error;
	int snapshots = 0;
	std::optional<gvas::Header> header = gvas::read(save(0))->header;
	bool isolated = false;
	LoadResult load_result = LoadResult::ok;
	std::vector<std::vector<std::byte>> loads;
	std::vector<std::optional<Destination>> travels;
	std::optional<Place> where = Place{ { 0, 0, 0, 1 }, { 100, 200, 300 }, { 1, 1, 1 } };
	std::optional<bool> rides = false;
	std::vector<Kept> kept; // of each load
	int title_calls = 0;
	std::function<void()> loading; // called as the game's own load starts
	bool settled = false;
	int slot_reloads = 0;

	Busy busy() override
	{
		return busy_value;
	}
	void set_paused(bool value) override
	{
		paused = value;
		++pause_calls;
	}
	std::expected<std::vector<std::byte>, std::string> snapshot() override
	{
		++snapshots;
		if (snapshot_error)
		{
			return std::unexpected(*snapshot_error);
		}
		return state;
	}
	std::optional<gvas::Header> own_header() override
	{
		return header;
	}
	void set_isolation(bool on) override
	{
		isolated = on;
	}
	LoadResult load(std::span<const std::byte> gvas, const std::optional<Destination>& travel, const Kept& own) override
	{
		CHECK_FALSE(paused); // a paused world never finishes a map change
		if (loading)
		{
			loading();
		}
		loads.emplace_back(gvas.begin(), gvas.end());
		travels.push_back(travel);
		kept.push_back(own);
		if (load_result == LoadResult::ok)
		{
			state.assign(gvas.begin(), gvas.end()); // what a faithful load gives
		}
		return load_result;
	}
	std::optional<Place> place() override
	{
		return where;
	}
	std::optional<bool> riding() override
	{
		return rides;
	}
	void go_to_title() override
	{
		++title_calls;
	}
	bool settled_at_title() override
	{
		return settled;
	}
	void reload_slot_list() override
	{
		++slot_reloads;
	}
};

class FakeLink final : public Link
{
public:
	explicit FakeLink(const FakeGame* game = nullptr) : m_game(game)
	{}

	struct Sent
	{
		e33::net::PlayerId to = 0;
		Message message;
		bool isolated = false; // the sender's isolation when it went out
	};
	std::deque<Sent> messages;
	std::deque<std::pair<e33::net::PlayerId, std::vector<std::byte>>> snapshots;
	int leaves = 0;

	void send(e33::net::PlayerId to, const Message& message) override
	{
		// Every message goes through the codec, as on the wire
		const auto decoded = decode(encode(message));
		REQUIRE(decoded);
		messages.push_back({ to, *decoded, m_game != nullptr && m_game->isolated });
	}
	void send_snapshot(e33::net::PlayerId to, std::span<const std::byte> blob) override
	{
		snapshots.emplace_back(to, std::vector<std::byte>(blob.begin(), blob.end()));
	}
	void leave() override
	{
		++leaves;
	}

private:
	const FakeGame* m_game;
};

// What the flows tell the replication, recorded.
class FakeReplication final : public Replication
{
public:
	SnapshotCut next_cut;
	std::uint32_t seq = 0;
	int holds = 0;
	std::vector<SnapshotCut> cuts;
	int in_games = 0;
	int out_of_games = 0;

	SnapshotCut cut() override
	{
		SnapshotCut cut = next_cut;
		cut.events_through = seq;
		return cut;
	}
	std::uint32_t events_through() const override
	{
		return seq;
	}
	void hold() override
	{
		++holds;
	}
	void cut_received(const SnapshotCut& cut) override
	{
		cuts.push_back(cut);
	}
	void in_game() override
	{
		++in_games;
	}
	void out_of_game() override
	{
		++out_of_games;
	}
};

// A host and its clients, the messages carried by hand between them.
struct World
{
	struct Client
	{
		explicit Client(e33::net::PlayerId id) : id(id), link(&game), flow(game, link, replication)
		{}
		e33::net::PlayerId id;
		FakeGame game;
		FakeLink link;
		FakeReplication replication;
		ClientFlow flow;
	};

	FakeGame host_game;
	FakeLink host_link;
	FakeReplication host_replication;
	std::set<e33::net::PlayerId> watchers; // the players with no character
	HostFlow host{ host_game, host_link, host_replication, [this](e33::net::PlayerId id)
		{
			return watchers.contains(id);
		} };
	std::deque<Client> clients;
	std::uint64_t now = 1'000'000;

	Client& join(e33::net::PlayerId id)
	{
		Client& client = clients.emplace_back(id);
		client.game.state = save(0, "Level_Title");
		host.player_joined(id);
		client.flow.start();
		return client;
	}

	Client* find(e33::net::PlayerId id)
	{
		for (Client& client : clients)
		{
			if (client.id == id)
			{
				return &client;
			}
		}
		return nullptr;
	}

	void deliver()
	{
		for (bool moved = true; moved;)
		{
			moved = false;
			while (!host_link.messages.empty())
			{
				const FakeLink::Sent sent = host_link.messages.front();
				host_link.messages.pop_front();
				if (Client* client = find(sent.to))
				{
					client->flow.message(sent.message);
				}
				moved = true;
			}
			while (!host_link.snapshots.empty())
			{
				const auto [to, blob] = host_link.snapshots.front();
				host_link.snapshots.pop_front();
				if (Client* client = find(to))
				{
					client->flow.snapshot(blob, now);
				}
				moved = true;
			}
			for (Client& client : clients)
			{
				while (!client.link.messages.empty())
				{
					const FakeLink::Sent sent = client.link.messages.front();
					client.link.messages.pop_front();
					host.message(client.id, sent.message);
					moved = true;
				}
			}
		}
	}

	void step(std::uint64_t advance_us = 16'000)
	{
		now += advance_us;
		host.tick(now);
		for (Client& client : clients)
		{
			client.flow.tick(now);
		}
		deliver();
	}

	// The client's map change finishes after its load started.
	void finish_load(Client& client)
	{
		client.flow.map_ready();
		deliver();
		step();
	}

	[[nodiscard]] HostState host_state(e33::net::PlayerId id) const
	{
		for (const HostFlow::Player& player : host.view().players)
		{
			if (player.id == id)
			{
				return player.state;
			}
		}
		return HostState::count;
	}
};

} // namespace

TEST_CASE("the game messages survive the codec and malformed ones are refused", "[game][messages]")
{
	const Hashes hashes{ 1, 2, 3, 0xFFFFFFFFFFFFFFFF };
	const std::vector<Message> messages{ Prepared{}, Status{ HostState::waiting_safe, Busy::dialogue, true },
		Loaded{ 7, LoadResult::content_missing, hashes }, Verdict{ 7, 0x05, true }, Resync{}, Travel{ 9 },
		Check{ 11, 40, true }, Checked{ 12, hashes, 41 } };
	for (const Message& message : messages)
	{
		const std::vector<std::byte> bytes = encode(message);
		const auto decoded = decode(bytes);
		REQUIRE(decoded);
		CHECK(decoded->index() == message.index());
		std::vector<std::byte> longer = bytes;
		longer.push_back(std::byte{ 0 });
		CHECK_FALSE(decode(longer));
		if (bytes.size() > 1)
		{
			CHECK_FALSE(decode(std::span(bytes).first(bytes.size() - 1)));
		}
	}
	CHECK(std::get<Status>(*decode(encode(messages[1]))).held);
	const auto loaded = std::get<Loaded>(*decode(encode(messages[2])));
	CHECK(loaded.hashes == hashes);
	CHECK(loaded.result == LoadResult::content_missing);
	const auto check = std::get<Check>(*decode(encode(messages[6])));
	CHECK(check.events_through == 40);
	CHECK(check.whole);
	const auto checked = std::get<Checked>(*decode(encode(messages[7])));
	CHECK(checked.hashes == hashes);
	CHECK(checked.events_through == 41);

	CHECK_FALSE(decode(std::vector<std::byte>{ std::byte{ 99 } }));
	CHECK_FALSE(decode(
		std::vector<std::byte>{ std::byte{ 2 }, std::byte{ 200 }, std::byte{ 0 }, std::byte{ 0 } })); // a bad state
	CHECK_FALSE(decode(
		std::vector<std::byte>{ std::byte{ 2 }, std::byte{ 1 }, std::byte{ 0 }, std::byte{ 2 } })); // held: 0 or 1
	CHECK_FALSE(decode(std::vector<std::byte>{ std::byte{ 4 }, std::byte{ 1 }, std::byte{ 0 }, std::byte{ 0 },
		std::byte{ 0 }, std::byte{ 0 }, std::byte{ 2 } })); // out_of_sync must be 0 or 1
	std::vector<std::byte> bad_whole = encode(messages[6]);
	bad_whole.back() = std::byte{ 2 };
	CHECK_FALSE(decode(bad_whole)); // whole must be 0 or 1
	CHECK_FALSE(decode({}));
}

TEST_CASE("the snapshot blob carries its header and the GVAS bytes", "[game][messages]")
{
	const std::vector<std::byte> gvas = save(5);
	const SnapshotHeader header{ 3, { 9, 8, 7, 6 }, "Level_Lumiere",
		SnapshotCut{ 41, 0x1234, { Owner{ named_id("token"), 2 }, Owner{ player_id(1), 1 } },
			{ SubsystemCut{ 3, { std::byte{ 1 }, std::byte{ 2 } } } } },
		std::nullopt };
	const std::vector<std::byte> blob = encode_snapshot(header, gvas);
	const auto view = decode_snapshot(blob);
	REQUIRE(view);
	CHECK(view->header.id == 3);
	CHECK(view->header.hashes == header.hashes);
	CHECK(view->header.cut == header.cut);
	CHECK(view->header.map == "Level_Lumiere");
	CHECK(std::vector<std::byte>(view->gvas.begin(), view->gvas.end()) == gvas);
	CHECK_FALSE(decode_snapshot(std::span(blob).first(blob.size() - 1)));
	std::vector<std::byte> longer = blob;
	longer.push_back(std::byte{ 1 });
	CHECK_FALSE(decode_snapshot(longer));
	CHECK_FALSE(decode_snapshot(std::vector<std::byte>(max_snapshot_bytes + 1)));
	CHECK_FALSE(view->header.travel);

	SnapshotHeader travel = header;
	travel.travel = Destination{ "Level_Camp_Main", "Level.SpawnPoint.Camp.Entrance", GENERATE(false, true) };
	const auto travelling = decode_snapshot(encode_snapshot(travel, gvas));
	REQUIRE(travelling);
	CHECK(travelling->header.travel == travel.travel);
}

TEST_CASE("a client joins from the title screen and ends up in sync", "[game][flow]")
{
	World world;
	world.host_game.state = save(100);
	world.host_replication.seq = 7;
	world.host_replication.next_cut = SnapshotCut{ 7, 99, {}, {} };
	World::Client& client = world.join(1);
	CHECK(client.replication.holds == 1);

	// Isolation comes before the host hears of the client
	REQUIRE(client.link.messages.size() == 1);
	CHECK(std::holds_alternative<Prepared>(client.link.messages.front().message));
	CHECK(client.link.messages.front().isolated);
	CHECK(client.flow.view().state == ClientState::waiting);

	world.deliver();
	world.step();
	CHECK(world.host_game.paused);
	CHECK(world.host_game.snapshots == 1);
	REQUIRE(client.game.loads.size() == 1);
	CHECK(client.game.loads[0] == world.host_game.state);
	CHECK(client.flow.view().state == ClientState::loading);
	CHECK(world.host_state(1) == HostState::loading);

	// The replication hears the snapshot's cut before the load, and the verdict after it
	REQUIRE(client.replication.cuts.size() == 1);
	CHECK(client.replication.cuts[0] == world.host_replication.next_cut);
	CHECK(client.replication.in_games == 0);

	world.finish_load(client);
	CHECK(client.flow.view().state == ClientState::in_game);
	CHECK(client.replication.in_games == 1);
	CHECK_FALSE(client.flow.view().out_of_sync);
	CHECK(world.host_state(1) == HostState::in_game);
	CHECK_FALSE(world.host_game.paused);
	CHECK(world.host_game.pause_calls == 2);
	CHECK(client.game.isolated);
	CHECK(client.flow.view().local == client.flow.view().remote);
}

TEST_CASE("the host waits for a safe moment and the client hears why", "[game][flow]")
{
	World world;
	world.host_game.busy_value = Busy::battle;
	World::Client& client = world.join(1);
	world.deliver();
	world.step();
	world.step();
	CHECK(world.host_game.snapshots == 0);
	CHECK_FALSE(world.host_game.paused);
	CHECK(client.flow.view().host_state == HostState::waiting_safe);
	CHECK(client.flow.view().busy == Busy::battle);

	world.host_game.busy_value = Busy::menu;
	world.step();
	CHECK(client.flow.view().busy == Busy::menu);

	world.host_game.busy_value = Busy::none;
	world.step();
	CHECK(world.host_game.snapshots == 1);
	CHECK(client.flow.view().state == ClientState::loading);
}

TEST_CASE("two clients ready during one pause share one snapshot", "[game][flow]")
{
	World world;
	World::Client& first = world.join(1);
	World::Client& second = world.join(2);
	world.deliver();
	world.step();
	CHECK(world.host_game.snapshots == 1);
	CHECK(first.game.loads.size() == 1);
	CHECK(second.game.loads.size() == 1);

	world.finish_load(first);
	CHECK(world.host_game.paused); // the second still loads
	CHECK(first.flow.view().state == ClientState::in_game);
	CHECK(first.game.paused); // and the first waits for it with the host
	CHECK(first.flow.view().paused);
	CHECK_FALSE(second.game.paused); // loading
	world.finish_load(second);
	CHECK_FALSE(world.host_game.paused);
	CHECK(world.host_state(1) == HostState::in_game);
	CHECK(world.host_state(2) == HostState::in_game);
	CHECK_FALSE(first.game.paused); // all go on together
	CHECK_FALSE(second.game.paused);
	CHECK_FALSE(first.flow.view().paused);
}

TEST_CASE("a client that drops while loading releases the pause", "[game][flow]")
{
	World world;
	world.join(1);
	world.deliver();
	world.step();
	REQUIRE(world.host_game.paused);
	world.host.player_left(1);
	world.step();
	CHECK_FALSE(world.host_game.paused);
	CHECK(world.host.view().players.empty());
}

TEST_CASE("the host stops waiting for a client that does not load in time", "[game][flow]")
{
	World world;
	world.join(1);
	world.deliver();
	world.step();
	REQUIRE(world.host_game.paused);
	world.step(host_wait_timeout_us);
	CHECK_FALSE(world.host_game.paused);
	CHECK(world.host_state(1) == HostState::out_of_sync);
	CHECK(world.host.view().players[0].failure == LoadResult::timeout);
}

TEST_CASE("a failed snapshot is retried and keeps the game unpaused", "[game][flow]")
{
	World world;
	world.host_game.snapshot_error = "no save manager";
	world.join(1);
	world.deliver();
	world.step();
	CHECK(world.host_game.snapshots == 1);
	CHECK_FALSE(world.host_game.paused);
	CHECK(world.host.view().error == "no save manager");
	world.step();
	CHECK(world.host_game.snapshots == 1); // not before the retry delay
	world.host_game.snapshot_error.reset();
	world.step(snapshot_retry_us);
	CHECK(world.host_game.snapshots == 2);
	CHECK(world.host_game.paused);
	CHECK(world.host.view().error.empty());
}

TEST_CASE("a load the client cannot start reports why, leaves and returns to the title screen", "[game][flow]")
{
	for (const LoadResult result : { LoadResult::rejected, LoadResult::failed })
	{
		World world;
		World::Client& client = world.join(1);
		client.game.load_result = result;
		world.deliver();
		world.step();
		CHECK(client.link.leaves == 1);
		CHECK(world.host_state(1) == HostState::out_of_sync);
		CHECK(world.host.view().players[0].failure == result);
		CHECK(client.flow.view().state == ClientState::leaving);
		CHECK(client.game.isolated);

		world.step();
		CHECK_FALSE(world.host_game.paused);
		CHECK(client.game.title_calls == 1);
		CHECK(client.game.isolated); // until the title screen is there
		client.game.settled = true;
		world.step();
		CHECK(client.flow.view().state == ClientState::idle);
		CHECK_FALSE(client.game.isolated);
		CHECK(client.game.slot_reloads == 1);
		CHECK(client.flow.view().failure == result);
	}
}

TEST_CASE("a host save in another format is refused before the engine sees it", "[game][flow]")
{
	World world;
	World::Client& client = world.join(1);
	client.game.header->engine_changelist += 1;
	world.deliver();
	world.step();
	CHECK(client.game.loads.empty());
	CHECK(client.flow.view().failure == LoadResult::bad_header);
	CHECK(world.host.view().players[0].failure == LoadResult::bad_header);
}

TEST_CASE("the game's own load failure and a load that never finishes end the join", "[game][flow]")
{
	{
		World world;
		World::Client& client = world.join(1);
		world.deliver();
		world.step();
		client.flow.load_failed(LoadResult::content_missing);
		world.deliver();
		CHECK(world.host.view().players[0].failure == LoadResult::content_missing);
		CHECK(client.flow.view().state == ClientState::leaving);
	}
	{
		World world;
		World::Client& client = world.join(1);
		world.deliver();
		world.step();
		world.step(client_load_timeout_us);
		CHECK(client.flow.view().failure == LoadResult::timeout);
		CHECK(client.link.leaves == 1);
		world.step();
		CHECK(client.game.title_calls == 1); // it does not wait for the load any longer
	}
}

TEST_CASE("a mismatch gets one resync, then the client is out of sync but stays", "[game][flow]")
{
	World world;
	World::Client& client = world.join(1);
	world.deliver();
	world.step();
	client.game.state = save(99); // the loaded game differs from what the host sent
	client.flow.map_ready();
	world.deliver();
	CHECK(client.flow.view().state == ClientState::waiting);
	// Both sides are kept for the desync dump
	CHECK(client.flow.view().mismatches == 1);
	CHECK(client.flow.view().desyncs == 1);
	CHECK(client.flow.desync_here() == save(99));
	CHECK(client.flow.desync_host() == world.host_game.state);
	CHECK(world.host_state(1) == HostState::waiting_safe);
	CHECK(world.host_game.paused);

	world.step();
	REQUIRE(client.game.loads.size() == 2);
	CHECK(world.host_game.snapshots == 1); // the paused game is the same: the held snapshot goes again
	client.game.state = save(98);
	client.flow.map_ready();
	world.deliver();
	world.step();
	CHECK(client.flow.view().state == ClientState::in_game);
	CHECK(client.flow.view().out_of_sync);
	CHECK(client.flow.view().differing == 1u << static_cast<int>(Domain::inventory));
	CHECK(client.flow.view().mismatches == 2);
	CHECK(world.host_state(1) == HostState::out_of_sync);
	CHECK_FALSE(world.host_game.paused);
	CHECK(client.link.leaves == 0);
}

TEST_CASE("a resync on request and after the host loads another save", "[game][flow]")
{
	World world;
	World::Client& client = world.join(1);
	world.deliver();
	world.step();
	world.finish_load(client);
	REQUIRE(client.flow.view().state == ClientState::in_game);

	// The game's own load changes map: the client is loading by then, not refused as its own map change
	std::vector<ClientState> at_load;
	client.game.loading = [&]
	{
		at_load.push_back(client.flow.view().state);
	};
	client.flow.request_resync();
	CHECK(client.replication.holds == 2); // the host's events wait for the fresh snapshot
	world.deliver();
	world.step();
	CHECK(at_load == std::vector{ ClientState::loading });
	CHECK(world.host_game.snapshots == 2);
	world.finish_load(client);
	CHECK(client.flow.view().state == ClientState::in_game);
	CHECK(client.replication.in_games == 2);
	// The join loads where the host stands, a resync on the same map where the client stands
	REQUIRE(client.game.kept.size() == 2);
	CHECK_FALSE(client.game.kept[0].place);
	CHECK(client.game.kept[1].place == client.game.where);

	world.host_game.state = save(500, "Level_Camp");
	world.host.resync_all();
	world.step();
	CHECK(client.replication.cuts.size() == 3);
	REQUIRE(client.game.loads.size() == 3);
	CHECK(client.game.loads[2] == world.host_game.state);
	CHECK_FALSE(client.game.kept[2].place); // another map: the host's place
	world.finish_load(client);
	CHECK(client.flow.view().state == ClientState::in_game);
	CHECK(world.host_state(1) == HostState::in_game);
}

TEST_CASE("the host gives one client its game unasked; the client waits for it as for a resync", "[game][flow]")
{
	World world;
	World::Client& client = world.join(1);
	World::Client& other = world.join(2);
	world.deliver();
	world.step();
	world.finish_load(client);
	world.finish_load(other);
	REQUIRE(world.host_state(1) == HostState::in_game);
	REQUIRE(world.host_state(2) == HostState::in_game);

	client.flow.await_game();
	CHECK(client.replication.holds == 2);
	CHECK(world.host.resync(1));
	CHECK(world.host_state(1) == HostState::waiting_safe);
	CHECK(world.host_state(2) == HostState::in_game);
	world.deliver();
	world.step();
	CHECK(client.flow.view().state == ClientState::loading);
	world.finish_load(client);
	CHECK(client.flow.view().state == ClientState::in_game);
	CHECK(world.host_state(1) == HostState::in_game);
	CHECK_FALSE(world.host.resync(3));
}

namespace
{

const Destination camp{ "Level_Camp_Main", "Level.SpawnPoint.Camp.Entrance" };

World::Client& in_game(World& world, e33::net::PlayerId id)
{
	World::Client& client = world.join(id);
	world.deliver();
	world.step();
	world.finish_load(client);
	REQUIRE(client.flow.view().state == ClientState::in_game);
	return client;
}

} // namespace

TEST_CASE(
	"a client in the host's game waits paused through another player's join, and lets go before a load of its own",
	"[game][flow]")
{
	World world;
	World::Client& first = in_game(world, 1);
	REQUIRE_FALSE(first.game.paused);
	SECTION("a player's join holds it")
	{
		World::Client& second = world.join(2);
		world.deliver();
		world.step();
		REQUIRE(world.host_game.paused);
		CHECK(first.game.paused);

		// The second in game: held until the host's tick that resumes it
		second.flow.map_ready();
		world.deliver();
		CHECK(second.flow.view().state == ClientState::in_game);
		CHECK(second.game.paused);
		world.step();
		CHECK_FALSE(world.host_game.paused);
		CHECK_FALSE(first.game.paused);
		CHECK_FALSE(second.game.paused);
	}
	SECTION("its own resync lets it go before the load")
	{
		world.join(2);
		world.deliver();
		world.step();
		REQUIRE(first.game.paused);
		first.flow.request_resync();
		CHECK_FALSE(first.game.paused);
		world.deliver();
		world.step();
		world.step();
		CHECK(first.flow.view().state == ClientState::loading); // FakeGame::load checks it is not paused
	}
	SECTION("a lost link lets it go")
	{
		world.join(2);
		world.deliver();
		world.step();
		REQUIRE(first.game.paused);
		first.flow.link_lost();
		CHECK_FALSE(first.game.paused);
		CHECK_FALSE(first.flow.view().paused);
	}
	SECTION("leaving lets it go")
	{
		world.join(2);
		world.deliver();
		world.step();
		REQUIRE(first.game.paused);
		first.flow.quit_to_title();
		CHECK_FALSE(first.game.paused);
		CHECK_FALSE(first.flow.view().paused);
	}
	SECTION("a watcher's join holds nobody")
	{
		world.watchers.insert(2);
		world.join(2);
		world.deliver();
		world.step();
		CHECK_FALSE(world.host_game.paused);
		CHECK_FALSE(first.game.paused);
	}
}

TEST_CASE(
	"a travel: the client loads the destination while the host loads, checked once the host arrives", "[game][flow]")
{
	World world;
	World::Client& client = in_game(world, 1);
	REQUIRE(world.host.has_travellers());
	world.host_game.state = save(300);

	world.host.travel(camp, world.now);
	CHECK(world.host.traveling());
	CHECK_FALSE(world.host_game.paused); // the host itself is loading
	world.deliver();
	CHECK(client.replication.holds == 2); // the host's events wait for the travel snapshot
	REQUIRE(client.game.loads.size() == 2);
	CHECK(client.game.loads.back() == save(300));
	CHECK(client.game.travels.back() == camp);
	CHECK(client.flow.view().state == ClientState::loading);

	// The client is there first; the host's map change resets the same state on both sides
	client.game.state = save(301);
	client.flow.map_ready();
	world.deliver();
	world.step();
	CHECK(client.flow.view().state == ClientState::checking);
	CHECK(world.host_state(1) == HostState::loading);

	world.host_game.state = save(301);
	world.host.arrived();
	world.step();
	world.deliver();
	CHECK(client.flow.view().state == ClientState::in_game);
	CHECK(world.host_state(1) == HostState::in_game);
	CHECK_FALSE(world.host.traveling());
	CHECK_FALSE(world.host_game.paused);
	CHECK(world.host_game.snapshots == 3); // the join, the travel, the host on arrival: no second load
}

TEST_CASE("a check the client had not answered when the host travelled does not keep the host unsettled after it",
	"[game][flow]")
{
	World world;
	World::Client& client = in_game(world, 1);
	client.game.busy_value = Busy::battle; // still on its victory screen
	world.host.check();
	world.step();
	REQUIRE_FALSE(world.host.settled());

	world.host.travel(camp, world.now);
	world.deliver();
	client.game.busy_value = Busy::none;
	client.game.state = world.host_game.state;
	world.finish_load(client);
	world.host.arrived();
	world.step();
	world.step();
	CHECK(client.flow.view().state == ClientState::in_game);
	CHECK(world.host_state(1) == HostState::in_game);
	CHECK(world.host.settled());
}

TEST_CASE("a travelling client whose host emitted events after the travel snapshot is let in, then checked with the "
		  "whole game at both machines' next safe moments",
	"[game][flow]")
{
	World world;
	World::Client& client = in_game(world, 1);
	world.host_game.state = save(300);
	world.host_replication.seq = 10;
	world.host.travel(camp, world.now);
	world.deliver();
	client.game.state = save(301);
	client.flow.map_ready();
	world.deliver();
	world.step();

	// While loading, the host's old level reset its ropes and the new one revealed a map section: two events the
	// client holds until it is in the game
	world.host_game.state = save(302);
	world.host_replication.seq = 12;
	world.host.arrived();
	world.step();
	world.deliver();
	CHECK(client.flow.view().state == ClientState::in_game);
	CHECK(world.host_state(1) == HostState::in_game);
	CHECK_FALSE(world.host.settled());
	CHECK(client.replication.in_games == 2); // the held events are applied
	client.replication.seq = 12;

	SECTION("the same game then: in sync, no second load")
	{
		client.game.state = save(302);
		world.step();
		world.step();
		CHECK(world.host.settled());
		CHECK(world.host_state(1) == HostState::in_game);
		CHECK(client.game.loads.size() == 2);
	}
	SECTION("a difference a battle's check leaves out is one after a travel")
	{
		client.game.state = save(302, "Level_Lumiere", { { "a", 0 } });
		world.step(); // the check went with the verdict
		CHECK(world.host_state(1) == HostState::waiting_safe);
		world.step();
		REQUIRE(client.game.loads.size() == 3);
		CHECK(client.game.loads.back() == save(302));
		CHECK(client.flow.desync_here() == save(302, "Level_Lumiere", { { "a", 0 } }));
	}
}

TEST_CASE("the client's riding goes with its place over a resync, and over a travel", "[game][flow]")
{
	World world;
	World::Client& client = in_game(world, 1);
	const auto resync = [&]
	{
		client.flow.request_resync();
		world.deliver();
		world.step();
		world.finish_load(client);
		REQUIRE(client.flow.view().state == ClientState::in_game);
	};
	client.game.rides = true;
	const Place stands = *client.game.where;

	resync();
	client.game.where.reset();
	resync(); // no place to keep: the host's place, and the host's riding with it
	client.game.where = Place{ { 0, 0, 0, 1 }, { 5, 6, 7 }, { 1, 1, 1 } };
	client.game.rides.reset();
	resync();
	client.game.rides = true;
	REQUIRE(client.game.kept.size() == 4);
	CHECK(client.game.kept[0] == Kept{}); // the join's first load takes the host's
	CHECK(client.game.kept[1] == Kept{ stands, true });
	CHECK(client.game.kept[2] == Kept{});
	CHECK(client.game.kept[3] == Kept{ client.game.where, std::nullopt });

	// The host loaded another save: its place, its riding
	world.host_game.state = save(500, "Level_Camp");
	world.host.resync_all();
	world.step();
	world.finish_load(client);
	REQUIRE(client.game.kept.size() == 5);
	CHECK(client.game.kept[4] == Kept{});

	// A travel arrives at the host's spawn point, riding as the client rode
	world.host.travel(camp, world.now);
	world.deliver();
	REQUIRE(client.game.kept.size() == 6);
	CHECK(client.game.travels.back() == camp);
	CHECK(client.game.kept[5] == Kept{ std::nullopt, true });
	client.flow.map_ready();
	world.deliver();
	world.step();
	world.host.arrived();
	world.step();
	world.deliver();
	CHECK(client.flow.view().state == ClientState::in_game);
	CHECK(client.game.kept.size() == 6); // arrived equal: no second load

	// The host loaded another save with the client in game: a travel to the save's place, with the save's riding
	const Destination loaded{ "Level_WorldMap", "Level.SpawnPoint.Generic.Dynamic", true };
	world.host.travel(loaded, world.now);
	world.deliver();
	REQUIRE(client.game.kept.size() == 7);
	CHECK(client.game.travels.back() == loaded);
	CHECK(client.game.kept[6] == Kept{});
}

TEST_CASE("a host there first waits paused for the travelling client", "[game][flow]")
{
	World world;
	World::Client& client = in_game(world, 1);
	world.host.travel(camp, world.now);
	world.deliver();
	world.host.arrived();
	world.step();
	CHECK(world.host_game.paused);
	CHECK(world.host_state(1) == HostState::loading);

	world.finish_load(client);
	world.step();
	CHECK(client.flow.view().state == ClientState::in_game);
	CHECK_FALSE(world.host_game.paused);
}

TEST_CASE("the first of two travelling clients waits paused for the host and the second, then all go on together",
	"[game][flow]")
{
	World world;
	World::Client& first = in_game(world, 1);
	World::Client& second = in_game(world, 2);
	REQUIRE_FALSE(first.game.paused);
	world.host.travel(camp, world.now);
	world.deliver();
	world.step();
	CHECK_FALSE(first.game.paused); // loading

	// The first is there before the host
	first.flow.map_ready();
	world.deliver();
	world.step();
	CHECK(first.flow.view().state == ClientState::checking);
	CHECK(first.game.paused);
	CHECK_FALSE(world.host_game.paused); // the host itself is loading

	world.host.arrived();
	world.step();
	world.deliver();
	CHECK(first.flow.view().state == ClientState::in_game);
	CHECK(world.host_game.paused); // the second still loads
	CHECK(first.game.paused);
	CHECK_FALSE(second.game.paused);

	world.finish_load(second);
	CHECK(second.flow.view().state == ClientState::in_game);
	CHECK_FALSE(world.host_game.paused);
	CHECK_FALSE(first.game.paused);
	CHECK_FALSE(second.game.paused);
}

TEST_CASE("a host that arrives in the air pauses for the travelling client only once it has landed", "[game][flow]")
{
	World world;
	World::Client& client = in_game(world, 1);
	world.host.travel(camp, world.now);
	world.deliver();
	world.host.arrived();
	world.host_game.busy_value = Busy::not_on_ground;
	world.step();
	CHECK_FALSE(world.host_game.paused);

	world.host_game.busy_value = Busy::none;
	world.step();
	CHECK(world.host_game.paused);
	world.finish_load(client);
	world.step();
	CHECK(client.flow.view().state == ClientState::in_game);
	CHECK_FALSE(world.host_game.paused);
}

TEST_CASE("a host that arrives with a game action or a dialogue running judges the travelling client and waits for it",
	"[game][flow]")
{
	World world;
	World::Client& client = in_game(world, 1);
	world.host.travel(camp, world.now);
	world.deliver();
	world.host.arrived();
	// A trigger zone's game action run again after a retry's reload: busy until after the battle it starts
	world.host_game.busy_value = GENERATE(Busy::game_action, Busy::dialogue);
	world.step();
	CHECK(world.host_game.paused);

	SECTION("in sync: in game while it still runs")
	{
		world.finish_load(client);
		CHECK(client.flow.view().state == ClientState::in_game);
		CHECK_FALSE(world.host_game.paused);
	}
	SECTION("apart: it goes on unpaused; the fresh snapshot comes at the host's next safe moment")
	{
		client.game.state = save(7);
		world.finish_load(client);
		world.step();
		CHECK(world.host_state(1) == HostState::waiting_safe);
		CHECK_FALSE(world.host_game.paused);
		world.host_game.busy_value = Busy::none;
		world.step();
		CHECK(world.host_game.paused);
		CHECK(world.host_state(1) == HostState::loading);
	}
}

TEST_CASE("a host that arrives in a battle judges the travelling client after it", "[game][flow]")
{
	World world;
	World::Client& client = in_game(world, 1);
	world.host.travel(camp, world.now);
	world.deliver();
	world.host.arrived();
	world.host_game.busy_value = Busy::battle;
	world.finish_load(client);
	world.step();
	CHECK_FALSE(world.host_game.paused);
	CHECK(world.host_state(1) == HostState::loading);
	CHECK_FALSE(client.game.paused); // nobody loads: the client is not held through the host's battle

	world.host_game.busy_value = Busy::none;
	world.step();
	CHECK(world.host_state(1) == HostState::in_game);
}

TEST_CASE("a travelling client that differs from the host on arrival gets a full snapshot", "[game][flow]")
{
	World world;
	World::Client& client = in_game(world, 1);
	world.host.travel(camp, world.now);
	world.deliver();
	world.host_game.state = save(8); // the host's game at its arrival, not its travel snapshot's from before
	client.game.state = save(7);
	client.flow.map_ready();
	world.deliver();
	world.host.arrived();
	world.step();
	world.deliver();
	CHECK(client.flow.view().state == ClientState::waiting);
	// Not compared with the travel's snapshot: the host's game at its arrival comes next
	CHECK(client.flow.view().desyncs == 0);

	world.step(); // the travel snapshot is gone; a fresh one at a safe moment
	world.step();
	REQUIRE(client.game.loads.size() == 3);
	CHECK_FALSE(client.game.travels.back());
	CHECK(client.game.loads.back() == world.host_game.state);
	CHECK(client.flow.view().desyncs == 1);
	CHECK(client.flow.desync_host() == save(8));
	CHECK(client.flow.desync_here() == save(7));
	world.finish_load(client);
	CHECK(client.flow.view().state == ClientState::in_game);
	CHECK(world.host_state(1) == HostState::in_game);
}

TEST_CASE(
	"after a battle each client is checked at its safe moment; one that differs gets the game again", "[game][flow]")
{
	World world;
	World::Client& client = in_game(world, 1);
	world.host_game.state = save(500);
	client.game.state = save(500);
	client.game.busy_value = Busy::battle; // still on its victory screen

	world.host.check();
	world.step();
	world.step();
	CHECK(world.host_state(1) == HostState::in_game);
	client.game.busy_value = Busy::none;
	world.step();
	CHECK(world.host_state(1) == HostState::in_game);
	CHECK(client.game.loads.size() == 1); // the join's only

	// The post-battle check excludes interacted objects
	client.game.state = save(500, "Level_Lumiere", { { "a", 1 }, { "b", 0 } });
	world.host.check();
	world.step();
	world.step();
	CHECK(world.host_state(1) == HostState::in_game);
	CHECK(client.game.loads.size() == 1);

	client.game.state = save(7);
	world.host.check();
	world.step();
	world.step();
	CHECK(world.host_state(1) == HostState::waiting_safe);
	world.step();
	CHECK(client.game.loads.size() == 2);
	CHECK(client.game.loads.back() == world.host_game.state);
}

TEST_CASE("a client that answers the check after a battle past the host's events is checked again, not resynced",
	"[game][flow]")
{
	World world;
	World::Client& client = in_game(world, 1);
	world.host_game.state = save(500);
	client.game.state = save(500);
	world.host_replication.seq = 10;
	client.replication.seq = 10;
	client.game.busy_value = Busy::battle; // still on its victory screen

	world.host.check();
	world.step();
	// Out of its battle, the host walks into a trigger zone: its game action writes the story and runs on
	world.host_game.state = save(600);
	world.host_replication.seq = 11;
	world.host_game.busy_value = Busy::game_action;
	client.game.state = save(600);
	client.replication.seq = 11;
	client.game.busy_value = Busy::none;
	world.step();
	world.step();
	CHECK(world.host_state(1) == HostState::in_game);
	CHECK_FALSE(world.host.settled());

	world.host_game.busy_value = Busy::none;
	world.step();
	world.step();
	CHECK(world.host_state(1) == HostState::in_game);
	CHECK(world.host.settled());
	CHECK(client.game.loads.size() == 1); // the join's only

	// A difference at the check's own events is one
	client.game.state = save(7);
	world.host.check();
	world.step();
	world.step();
	CHECK(world.host_state(1) == HostState::waiting_safe);
}

TEST_CASE("the check after a client's dialogue battle waits for that client's dialogue to end, or for it to leave the "
		  "host's game",
	"[game][flow]")
{
	World world;
	World::Client& talker = in_game(world, 1);
	World::Client& other = in_game(world, 2);
	world.host_game.state = save(500);
	talker.game.state = save(500);
	other.game.state = save(500);
	talker.game.busy_value = Busy::dialogue; // its dialogue goes on after the battle

	const std::set<e33::net::PlayerId> held{ 1 };
	world.host.check(1);
	CHECK(world.host.check_held_for() == held);
	for (int i = 0; i < 10; ++i)
	{
		world.step();
	}
	// A battle after it that no dialogue asked for still waits for that dialogue, which goes on
	world.host.check();
	world.step();
	CHECK(world.host.check_held_for() == held);
	CHECK_FALSE(world.host.settled());

	SECTION("its dialogue ends, its last writes applied on every machine before")
	{
		talker.game.state = save(600);
		world.host_game.state = save(600);
		other.game.state = save(600);
		talker.game.busy_value = Busy::none;
		world.host.release_check(2);
		CHECK(world.host.check_held_for() == held);
		world.host.release_check(1);
		CHECK(world.host.check_held_for().empty());
		world.step();
		world.step();
		CHECK(world.host.settled());
		CHECK(world.host_state(1) == HostState::in_game);
		CHECK(world.host_state(2) == HostState::in_game);
		CHECK(talker.game.loads.size() == 1); // the join's only
	}
	SECTION("it is given the host's game again")
	{
		REQUIRE(world.host.resync(1));
		world.step();
		CHECK(world.host.check_held_for().empty());
	}
	SECTION("it leaves the session")
	{
		world.host.player_left(1);
		world.step();
		CHECK(world.host.check_held_for().empty());
		world.step();
		CHECK(world.host.settled());
	}
}

TEST_CASE("the host is settled with no snapshot held, no check and nobody joining", "[game][flow]")
{
	World world;
	CHECK(world.host.settled());
	World::Client& client = world.join(1);
	world.deliver();
	CHECK_FALSE(world.host.settled()); // the client waits for a safe moment
	world.step();
	CHECK_FALSE(world.host.settled()); // it loads the snapshot held for it
	world.finish_load(client);
	REQUIRE(client.flow.view().state == ClientState::in_game);
	CHECK(world.host.settled());

	// The check after a battle: due, then waiting for the client's safe moment
	client.game.busy_value = Busy::battle;
	world.host.check();
	CHECK_FALSE(world.host.settled());
	world.step();
	world.step();
	CHECK_FALSE(world.host.settled());
	client.game.busy_value = Busy::none;
	world.step();
	CHECK(world.host.settled());

	// A travel's snapshot is held until its travellers are checked
	world.host.travel(camp, world.now);
	world.deliver();
	CHECK_FALSE(world.host.settled());
	world.finish_load(client);
	world.host.arrived();
	world.step();
	world.step();
	REQUIRE(client.flow.view().state == ClientState::in_game);
	CHECK(world.host.settled());
}

TEST_CASE("a client follows the host from its join to its leaving, but while it loads a snapshot", "[game][flow]")
{
	World world;
	const World::Client idle(2);
	CHECK_FALSE(idle.flow.follows_host());
	World::Client& client = world.join(1);
	CHECK(client.flow.follows_host()); // waiting for its first snapshot
	world.deliver();
	world.step();
	REQUIRE(client.flow.view().state == ClientState::loading);
	CHECK_FALSE(client.flow.follows_host()); // the load's own map change
	world.finish_load(client);
	REQUIRE(client.flow.view().state == ClientState::in_game);
	CHECK(client.flow.follows_host());

	// A travel: the client, there first, walks while it waits for the host's verdict
	world.host.travel(camp, world.now);
	world.deliver();
	CHECK_FALSE(client.flow.follows_host());
	client.flow.map_ready();
	world.deliver();
	REQUIRE(client.flow.view().state == ClientState::checking);
	CHECK(client.flow.follows_host());

	client.flow.quit_to_title();
	CHECK_FALSE(client.flow.follows_host());
}

TEST_CASE("with nobody in the host's game there is no travel", "[game][flow]")
{
	World world;
	world.join(1);
	CHECK_FALSE(world.host.has_travellers());
	world.host.travel(camp, world.now);
	CHECK_FALSE(world.host.traveling());
}

TEST_CASE("the client leaves for the title screen through the game's menus", "[game][flow]")
{
	World world;
	World::Client& client = world.join(1);
	world.deliver();
	world.step();
	world.finish_load(client);

	client.flow.quit_to_title();
	CHECK(client.link.leaves == 1);
	CHECK(client.replication.out_of_games == 1);
	world.step();
	CHECK(client.game.title_calls == 0); // the game is on its way already
	CHECK(client.game.isolated);
	client.game.settled = true;
	world.step();
	CHECK(client.flow.view().state == ClientState::idle);
	CHECK_FALSE(client.game.isolated);
}

TEST_CASE("the host closing sends the client to the title screen, and it can join again", "[game][flow]")
{
	World world;
	World::Client& client = world.join(1);
	world.deliver();
	world.step();
	world.finish_load(client);

	world.host.stop();
	client.flow.session_ended();
	world.step();
	CHECK(client.game.title_calls == 1);
	CHECK(client.link.leaves == 0);

	// The next session connects before the title screen is there: the start waits for it
	client.flow.start();
	CHECK(client.link.messages.empty());
	client.game.settled = true;
	world.host.player_joined(1);
	world.step();
	CHECK(client.flow.view().state == ClientState::waiting);
	CHECK(client.game.isolated);
	world.step();
	world.finish_load(client);
	CHECK(client.flow.view().state == ClientState::in_game);
}

TEST_CASE("a check passed before leaving is not compared with the next session's snapshot", "[game][flow]")
{
	World world;
	World::Client& client = in_game(world, 1);
	world.host_game.state = save(500);
	client.game.state = save(500);
	world.host.check();
	world.step();
	world.step();
	REQUIRE(world.host_state(1) == HostState::in_game);

	// The host's game moves on, the client leaves and joins again
	world.host_game.state = save(501);
	client.flow.session_ended();
	world.step();
	client.game.settled = true;
	world.step();
	REQUIRE(client.flow.view().state == ClientState::idle);
	world.host.player_left(1);
	world.host.player_joined(1);
	client.flow.start();
	world.deliver();
	world.step();
	world.finish_load(client);
	CHECK(client.flow.view().state == ClientState::in_game);
	CHECK(client.flow.view().desyncs == 0);
}

TEST_CASE("a session that ends during the load waits for the map change before the title screen", "[game][flow]")
{
	World world;
	World::Client& client = world.join(1);
	world.deliver();
	world.step();
	REQUIRE(client.flow.view().state == ClientState::loading);
	client.flow.session_ended();
	world.step();
	CHECK(client.game.title_calls == 0);
	client.flow.map_ready();
	world.step();
	CHECK(client.game.title_calls == 1);
}

TEST_CASE("a client whose link drops stays in the host's world and, back, loads it where it stands", "[game][flow]")
{
	World world;
	World::Client& client = in_game(world, 1);
	client.flow.link_lost();
	CHECK(client.flow.view().state == ClientState::waiting);
	CHECK(client.flow.isolated());
	CHECK(client.flow.follows_host()); // its own map changes stay refused

	// The host drops the player at its timeout and takes it back as any join
	world.host.player_left(1);
	world.host.player_joined(1);
	client.flow.link_back();
	world.deliver();
	world.step();
	REQUIRE(client.game.loads.size() == 2);
	CHECK(client.game.kept[1].place == client.game.where); // its own map: where it stands
	world.finish_load(client);
	CHECK(client.flow.view().state == ClientState::in_game);
	CHECK(world.host_state(1) == HostState::in_game);
}

TEST_CASE("a client back from a drop while loading asks for the host's game once that load is over", "[game][flow]")
{
	World world;
	World::Client& client = in_game(world, 1);
	client.flow.request_resync();
	world.deliver();
	world.step();
	REQUIRE(client.flow.view().state == ClientState::loading);

	client.flow.link_lost();
	CHECK(client.flow.view().state == ClientState::loading); // the game's load goes on
	world.host.player_left(1);
	world.host.player_joined(1);
	client.flow.link_back();
	CHECK(client.link.messages.empty()); // nothing asked while it loads

	client.flow.map_ready();
	CHECK(client.flow.view().state == ClientState::waiting);
	world.deliver();
	world.step();
	REQUIRE(client.game.loads.size() == 3);
	world.finish_load(client);
	CHECK(client.flow.view().state == ClientState::in_game);
}

TEST_CASE("the host plays on while a watcher loads its game and pauses for a player's load alone", "[game][flow]")
{
	World world;
	world.watchers = { 1 };
	World::Client& watcher = world.join(1);
	world.deliver();
	world.step();
	CHECK(world.host_game.snapshots == 1);
	CHECK(watcher.flow.view().state == ClientState::loading);
	CHECK_FALSE(world.host_game.paused);
	CHECK(world.host.settled()); // a client's map change waits for no watcher

	// A player that joins meanwhile gets the same snapshot, the host's game held for it
	World::Client& player = world.join(2);
	world.deliver();
	world.step();
	CHECK(world.host_game.snapshots == 1);
	CHECK(player.game.loads.size() == 1);
	CHECK(world.host_game.paused);
	CHECK_FALSE(world.host.settled());
	world.finish_load(player);
	CHECK(world.host_state(2) == HostState::in_game);
	CHECK_FALSE(world.host_game.paused);
	CHECK(world.host.settled());
	CHECK(world.host_state(1) == HostState::loading);

	// What the host emits meanwhile comes after the snapshot's cut, which the watcher holds until it is in
	world.host_replication.seq = 3;
	world.finish_load(watcher);
	CHECK(watcher.flow.view().state == ClientState::in_game);
	CHECK(world.host_state(1) == HostState::in_game);
	CHECK(world.host_game.pause_calls == 2);
}

TEST_CASE("a watcher given a character while it loads is waited for from then on, and one left with none is not",
	"[game][flow]")
{
	World world;
	world.watchers = { 1 };
	World::Client& client = world.join(1);
	world.deliver();
	world.step();
	REQUIRE_FALSE(world.host_game.paused);
	world.watchers.clear();
	world.step();
	CHECK(world.host_game.paused);
	CHECK_FALSE(world.host.settled());
	world.finish_load(client);
	CHECK(world.host_state(1) == HostState::in_game);
	CHECK_FALSE(world.host_game.paused);

	client.flow.request_resync();
	world.deliver();
	world.step();
	REQUIRE(world.host_game.paused);
	world.watchers = { 1 };
	world.step();
	CHECK_FALSE(world.host_game.paused);
	CHECK(world.host_state(1) == HostState::loading);
	CHECK(world.host.settled());
}

TEST_CASE("a host there first waits paused for the travelling players, not for a watcher, judged once its load ends",
	"[game][flow]")
{
	World world;
	World::Client& player = in_game(world, 1);
	world.watchers = { 2 };
	World::Client& watcher = in_game(world, 2);
	world.host.map_changing();
	world.host.travel(camp, world.now);
	world.deliver();
	REQUIRE(player.game.travels.back() == camp);
	REQUIRE(watcher.game.travels.back() == camp);
	world.host.arrived();
	world.step();
	CHECK(world.host_game.paused);

	world.finish_load(player);
	CHECK(world.host_state(1) == HostState::in_game);
	CHECK_FALSE(world.host_game.paused);
	CHECK(world.host_state(2) == HostState::loading);
	CHECK(world.host.settled());

	world.finish_load(watcher);
	CHECK(watcher.flow.view().state == ClientState::in_game);
	CHECK(world.host_state(2) == HostState::in_game);
	CHECK(watcher.game.loads.size() == 2); // the travel's alone
	CHECK_FALSE(world.host_game.paused);
}

TEST_CASE("the host's map change drops a snapshot kept for a watcher alone and takes its players along", "[game][flow]")
{
	World world;
	World::Client& player = in_game(world, 1);
	world.watchers = { 2 };
	World::Client& watcher = world.join(2);
	world.deliver();
	world.step();
	REQUIRE(world.host_state(2) == HostState::loading);

	world.host_game.state = save(300);
	world.host.map_changing();
	world.host.travel(camp, world.now);
	world.deliver();
	CHECK(world.host.traveling());
	REQUIRE(player.game.travels.back() == camp);
	CHECK(watcher.game.loads.size() == 1);

	// The watcher's answer for the dropped snapshot: it waits for the host's game on the new map
	watcher.flow.map_ready();
	world.deliver();
	CHECK(world.host_state(2) == HostState::waiting_safe);
	world.finish_load(player);
	world.host.arrived();
	world.step();
	CHECK(world.host_state(1) == HostState::in_game);
	world.step();
	REQUIRE(watcher.game.loads.size() == 2);
	CHECK(watcher.game.loads.back() == save(300));
	world.finish_load(watcher);
	CHECK(world.host_state(2) == HostState::in_game);
}

TEST_CASE("the host's battle drops a snapshot kept for a watcher alone; the watcher gets the game after the battle",
	"[game][flow]")
{
	World world;
	world.watchers = { 1 };
	World::Client& watcher = world.join(1);
	world.deliver();
	world.step();
	REQUIRE(world.host_state(1) == HostState::loading);

	world.host.battle_starting();
	world.host_game.busy_value = Busy::battle;
	world.host_game.state = save(400);
	world.finish_load(watcher);
	CHECK(world.host_state(1) == HostState::waiting_safe);
	CHECK(watcher.flow.view().busy == Busy::battle);
	world.step();
	CHECK(watcher.game.loads.size() == 1);

	world.host_game.busy_value = Busy::none;
	world.step();
	REQUIRE(watcher.game.loads.size() == 2);
	CHECK(watcher.game.loads.back() == save(400));
	world.finish_load(watcher);
	CHECK(world.host_state(1) == HostState::in_game);

	// A snapshot a player loads is not the watchers' alone: it stays
	World::Client& player = world.join(2);
	world.deliver();
	world.step();
	world.host.battle_starting();
	world.finish_load(player);
	CHECK(world.host_state(2) == HostState::in_game);
	CHECK(player.game.loads.size() == 1);
}

TEST_CASE("a player waits for no watcher's load of a travel: the travel's snapshot goes and a fresh one comes",
	"[game][flow]")
{
	World world;
	world.watchers = { 1 };
	World::Client& watcher = in_game(world, 1);
	world.host_game.state = save(300);
	world.host.map_changing();
	world.host.travel(camp, world.now);
	world.deliver();
	REQUIRE(watcher.game.travels.back() == camp);

	SECTION("the watcher still loads: its answer comes late")
	{
		world.host.arrived();
		world.step();
		CHECK_FALSE(world.host_game.paused);
		World::Client& player = world.join(2);
		world.deliver();
		world.step();
		world.step();
		REQUIRE(player.game.loads.size() == 1);
		CHECK(player.game.loads[0] == save(300));
		CHECK(world.host_game.paused);
		world.finish_load(player);
		CHECK(world.host_state(2) == HostState::in_game);

		world.finish_load(watcher);
		REQUIRE(watcher.game.loads.size() == 3);
		world.finish_load(watcher);
		CHECK(world.host_state(1) == HostState::in_game);
	}
	SECTION("the watcher answered before the host's arrival was hashed: it waits again at once")
	{
		watcher.flow.map_ready();
		world.deliver();
		world.host_game.busy_value = Busy::menu;
		world.host.arrived();
		World::Client& player = world.join(2);
		world.deliver();
		world.step();
		CHECK(world.host_state(1) == HostState::waiting_safe);
		world.host_game.busy_value = Busy::none;
		world.step();
		CHECK(world.host_game.snapshots == 3); // the join, the travel, the fresh one
		REQUIRE(player.game.loads.size() == 1);
		REQUIRE(watcher.game.loads.size() == 3);
		world.finish_load(player);
		world.finish_load(watcher);
		CHECK(world.host_state(1) == HostState::in_game);
		CHECK(world.host_state(2) == HostState::in_game);
	}
}

TEST_CASE("a snapshot the host's events have passed goes to no client that starts waiting after them", "[game][flow]")
{
	World world;
	world.watchers = { 1, 2 };
	World::Client& first = world.join(1);
	world.deliver();
	world.step();
	REQUIRE(first.game.loads.size() == 1);
	world.host_replication.seq = 5; // the host plays on while the watcher loads
	world.host_game.state = save(500);

	SECTION("a watcher waits for the first one's load, then gets a fresh snapshot")
	{
		World::Client& second = world.join(2);
		world.deliver();
		world.step();
		CHECK(second.game.loads.empty());
		world.finish_load(first);
		CHECK(world.host_state(1) == HostState::in_game);
		world.step();
		REQUIRE(second.game.loads.size() == 1);
		CHECK(second.game.loads[0] == save(500));
		world.finish_load(second);
		CHECK(world.host_state(2) == HostState::in_game);
		CHECK(world.host_game.pause_calls == 0);
	}
	SECTION("a player waits for no watcher: the snapshot goes, and a fresh one comes for both")
	{
		world.watchers = { 1 };
		World::Client& player = world.join(2);
		world.deliver();
		world.step();
		CHECK(player.game.loads.empty());
		world.step();
		REQUIRE(player.game.loads.size() == 1);
		CHECK(player.game.loads[0] == save(500));
		CHECK(world.host_game.paused);
		world.finish_load(first);
		REQUIRE(first.game.loads.size() == 2);
		CHECK(first.game.loads[1] == save(500));
		world.finish_load(first);
		world.finish_load(player);
		CHECK(world.host_state(1) == HostState::in_game);
		CHECK(world.host_state(2) == HostState::in_game);
		CHECK_FALSE(world.host_game.paused);
	}
	SECTION("one that waits behind a player's load waits for it")
	{
		world.watchers.clear();
		world.step();
		REQUIRE(world.host_game.paused);
		World::Client& second = world.join(2);
		world.deliver();
		world.step();
		CHECK(second.game.loads.empty());
		CHECK(world.host_state(1) == HostState::loading);
		world.finish_load(first);
		world.step();
		REQUIRE(second.game.loads.size() == 1);
		world.finish_load(second);
		CHECK(world.host_state(2) == HostState::in_game);
		CHECK_FALSE(world.host_game.paused);
	}
}
