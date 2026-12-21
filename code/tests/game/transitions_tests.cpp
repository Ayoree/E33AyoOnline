// Any player's map change, carried out by the host, over an in-memory host and clients.
#include "replication_harness.hpp"

#include "transitions.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

using namespace e33::game;
using e33::tests::bytes_of;
using e33::tests::Peer;
using e33::tests::Star;
namespace net = e33::net;

namespace
{

using Notice = Transitions::Notice;

struct Call
{
	MapCall call = MapCall::by_name;
	std::string level;
	std::string tag;
	friend bool operator==(const Call&, const Call&) = default;
};

// The game and the host's flow as the transitions see them. The host's library call reaches its ChangeMap hook unless
// the game has no such level.
class FakeGame final : public TransitionGame
{
public:
	std::uint64_t map_hash = 1;
	std::optional<ReturnPoints> returns;
	TransitionWait waiting = TransitionWait::none;
	std::set<net::PlayerId> players_in_game;
	bool travel_under_way = false;
	bool travellers = true;
	std::set<std::string> unknown; // levels the game finds no row for
	std::vector<ReturnPoints> written;
	std::vector<Call> calls;
	int let_goes = 0;
	bool free_for_sleep = true;
	int sleeps_shown = 0;
	bool held = false;
	Transitions* transitions = nullptr;

	std::uint64_t map() override
	{
		return map_hash;
	}
	std::optional<ReturnPoints> return_points() override
	{
		return returns;
	}
	TransitionWait wait() override
	{
		return waiting;
	}
	bool in_game(net::PlayerId player) override
	{
		return players_in_game.contains(player);
	}
	bool traveling() override
	{
		return travel_under_way;
	}
	bool set_return_points(const ReturnPoints& points) override
	{
		written.push_back(points);
		return true;
	}
	void change_map(MapCall call, std::string_view level, std::string_view tag) override
	{
		calls.push_back({ call, std::string(level), std::string(tag) });
		if (!unknown.contains(std::string(level)))
		{
			transitions->map_changing(travellers);
		}
	}
	void let_go() override
	{
		++let_goes;
		held = false;
	}
	bool show_sleep() override
	{
		if (!free_for_sleep)
		{
			return false;
		}
		++sleeps_shown;
		held = true;
		return true;
	}
	bool holding() override
	{
		return held;
	}
};

struct TransitionPeer
{
	explicit TransitionPeer(Peer& peer) : transitions(peer.replicator, game)
	{
		game.transitions = &transitions;
		peer.replicator.add(transitions);
	}
	FakeGame game;
	Transitions transitions;
};

struct TransitionStar
{
	TransitionStar()
	{
		star.join(star.client(0));
		star.join(star.client(1));
		host.game.players_in_game = { 1, 2 };
	}
	std::vector<TransitionPeer*> all()
	{
		return { &host, &first, &second };
	}
	Star star;
	TransitionPeer host{ star.host };
	TransitionPeer first{ star.client(0) };
	TransitionPeer second{ star.client(1) };
};

ReturnPoints camp_returns()
{
	ReturnPoints points;
	points.tag = "Level.SpawnPoint.Generic.Return";
	points.world_map.rotation = { 0, 0, 0.6, 0.8 };
	points.world_map.location = { 100, -200, 300.5 };
	points.after_camp = "Level_WorldMap";
	points.manor_level = "Level_Manor";
	points.manor_tag = "Level.SpawnPoint.Manor.Door";
	return points;
}

std::uint64_t dropped(const TransitionPeer& peer, TransitionDrop reason)
{
	return peer.transitions.view().dropped[static_cast<std::size_t>(reason) - 1];
}

} // namespace

TEST_CASE("a client's map change goes to the host with its call, its map and its return points", "[game][transitions]")
{
	TransitionStar s;
	s.first.game.map_hash = 7;
	s.host.game.map_hash = 7;
	s.first.game.returns = camp_returns();
	s.host.game.waiting = TransitionWait::busy;

	s.first.transitions.requested(MapCall::by_asset_name, "Level_Camp", "Level.SpawnPoint.Camp");
	CHECK(s.first.transitions.view().requested);
	s.star.deliver();
	const auto pending = s.host.transitions.view().pending;
	REQUIRE(pending);
	CHECK(pending->requester == 1);
	CHECK(pending->request
		  == TransitionRequest{ MapCall::by_asset_name, "Level_Camp", "Level.SpawnPoint.Camp", 7, camp_returns() });

	// A second call while it waits sends nothing
	s.first.transitions.requested(MapCall::by_name, "Level_Lumiere", "");
	s.star.deliver();
	CHECK(s.first.transitions.view().requests == 1);
	CHECK(s.host.transitions.view().requests == 1);
	CHECK(s.host.transitions.view().pending == pending);
}

TEST_CASE("a client forgets its request at its travel, at the host's drop and when it leaves", "[game][transitions]")
{
	TransitionStar s;
	s.host.game.waiting = TransitionWait::busy;
	auto& first = s.star.client(0);

	// The travel's snapshot, made in the host's map change, which takes the request along
	s.first.transitions.requested(MapCall::by_name, "Level_A", "");
	s.star.deliver();
	s.host.transitions.map_changing(true);
	s.star.deliver();
	first.replicator.hold();
	first.replicator.cut_received(s.star.host.replicator.cut());
	first.replicator.in_game();
	CHECK_FALSE(s.first.transitions.view().requested);
	for (TransitionPeer* peer : s.all())
	{
		(void)peer->transitions.take_notices();
	}

	// The host's drop: another request is pending there
	s.first.transitions.requested(MapCall::by_name, "Level_A", "");
	s.second.transitions.requested(MapCall::by_name, "Level_B", "");
	s.star.deliver();
	CHECK_FALSE(s.second.transitions.view().requested);
	CHECK(s.second.transitions.take_notices()
		  == std::vector{ Notice{ Notice::Kind::dropped, net::host_player, TransitionDrop::busy } });
	CHECK(dropped(s.second, TransitionDrop::busy) == 1);

	// Leaving
	s.host.transitions.player_left(1);
	s.first.transitions.requested(MapCall::by_name, "Level_A", "");
	REQUIRE(s.first.transitions.view().requested);
	first.replicator.stop();
	CHECK_FALSE(s.first.transitions.view().requested);
}

TEST_CASE("a requester resynced while its request waits goes on waiting for it", "[game][transitions]")
{
	TransitionStar s;
	s.host.game.waiting = TransitionWait::flow;
	s.first.transitions.requested(MapCall::by_name, "Level_A", "Tag.A");
	s.star.deliver();
	REQUIRE(s.host.transitions.view().pending);

	for (const int client : { 0, 1 })
	{
		Peer& peer = s.star.client(client);
		peer.replicator.hold();
		peer.replicator.cut_received(s.star.host.replicator.cut());
		peer.replicator.in_game();
	}
	CHECK(s.first.transitions.view().requested);
	CHECK_FALSE(s.second.transitions.view().requested);

	// No second request; the first is carried out
	s.first.transitions.requested(MapCall::by_name, "Level_B", "");
	s.star.deliver();
	CHECK(s.host.transitions.view().requests == 1);
	s.host.game.waiting = TransitionWait::none;
	s.host.transitions.tick();
	CHECK(s.host.game.calls == std::vector{ Call{ MapCall::by_name, "Level_A", "Tag.A" } });

	// The travel's snapshot names no request
	CHECK(std::ranges::none_of(s.star.host.replicator.cut().subsystems,
		[](const SubsystemCut& state)
		{
			return state.subsystem == Transitions::subsystem_id;
		}));
}

TEST_CASE("a free host carries the request out and every player hears who led", "[game][transitions]")
{
	TransitionStar s;
	s.first.game.returns = camp_returns();
	s.first.transitions.requested(MapCall::by_name, "Level_Lumiere", "Level.SpawnPoint.Entrance");
	s.star.deliver();

	s.host.transitions.tick();
	CHECK(s.host.game.calls == std::vector{ Call{ MapCall::by_name, "Level_Lumiere", "Level.SpawnPoint.Entrance" } });
	CHECK(s.host.game.written == std::vector{ camp_returns() });
	CHECK_FALSE(s.host.transitions.view().pending);
	CHECK(s.host.transitions.view().carried_out == 1);
	s.star.deliver();
	for (TransitionPeer* peer : s.all())
	{
		CHECK(peer->transitions.take_notices() == std::vector{ Notice{ Notice::Kind::started, 1 } });
		CHECK(peer->transitions.view().last_started == net::PlayerId{ 1 });
	}

	// Carried out once
	s.host.transitions.tick();
	CHECK(s.host.game.calls.size() == 1);
}

TEST_CASE(
	"a busy host waits for each of its states and the requester, then carries the request out", "[game][transitions]")
{
	TransitionStar s;
	s.first.transitions.requested(MapCall::by_name, "Level_A", "Tag.A");
	s.star.deliver();
	for (const TransitionWait wait :
		{ TransitionWait::busy, TransitionWait::paused, TransitionWait::gameplay_paused, TransitionWait::flow })
	{
		s.host.game.waiting = wait;
		s.host.transitions.tick();
		CHECK(s.host.game.calls.empty());
		REQUIRE(s.host.transitions.view().pending);
		CHECK(s.host.transitions.view().pending->wait == wait);
	}
	s.host.game.waiting = TransitionWait::none;
	s.host.game.players_in_game.erase(1);
	s.host.transitions.tick();
	CHECK(s.host.game.calls.empty());
	CHECK(s.host.transitions.view().pending->wait == TransitionWait::requester);

	s.host.game.players_in_game.insert(1);
	s.host.transitions.tick();
	CHECK(s.host.game.calls.size() == 1);
}

TEST_CASE("a request whose map the host has left is dropped", "[game][transitions]")
{
	TransitionStar s;
	s.first.game.map_hash = 1;
	s.host.game.waiting = TransitionWait::busy;
	s.first.transitions.requested(MapCall::by_name, "Level_A", "");
	s.star.deliver();
	s.host.game.map_hash = 2;
	s.host.game.waiting = TransitionWait::none;

	s.host.transitions.tick();
	CHECK(s.host.game.calls.empty());
	CHECK_FALSE(s.host.transitions.view().pending);
	CHECK(dropped(s.host, TransitionDrop::left) == 1);
	s.star.deliver();
	CHECK(s.first.transitions.take_notices()
		  == std::vector{ Notice{ Notice::Kind::dropped, net::host_player, TransitionDrop::left } });
	CHECK(s.second.transitions.take_notices().empty());
	CHECK(dropped(s.second, TransitionDrop::left) == 0);
}

TEST_CASE("a request whose call takes no travel is dropped with nothing written", "[game][transitions]")
{
	TransitionStar s;
	s.first.game.returns = camp_returns();
	s.host.game.unknown = { "Level_Nowhere" };
	s.first.transitions.requested(MapCall::by_name, "Level_Nowhere", "");
	s.star.deliver();

	s.host.transitions.tick();
	CHECK(s.host.game.calls.size() == 1);
	CHECK(s.host.game.written.empty());
	CHECK(s.host.transitions.view().carried_out == 0);
	CHECK(dropped(s.host, TransitionDrop::destination) == 1);
	s.star.deliver();
	CHECK(s.first.transitions.take_notices()
		  == std::vector{ Notice{ Notice::Kind::dropped, net::host_player, TransitionDrop::destination } });
	CHECK(s.host.transitions.take_notices().empty());
}

TEST_CASE("the host keeps its own return points when the requester could not read them", "[game][transitions]")
{
	TransitionStar s;
	s.first.transitions.requested(MapCall::by_asset_name, "Level_WorldMap", "Level.SpawnPoint.WorldMap.Dynamic");
	s.star.deliver();
	REQUIRE(s.host.transitions.view().pending);
	CHECK_FALSE(s.host.transitions.view().pending->request.returns);

	s.host.transitions.tick();
	CHECK(s.host.game.calls.size() == 1);
	CHECK(s.host.game.written.empty());
	CHECK(s.host.transitions.view().carried_out == 1);
}

TEST_CASE("a second request while one is pending, or while the host travels, is dropped busy", "[game][transitions]")
{
	TransitionStar s;
	s.host.game.waiting = TransitionWait::busy;
	s.first.transitions.requested(MapCall::by_name, "Level_A", "");
	s.second.transitions.requested(MapCall::by_name, "Level_B", "");
	s.star.deliver();
	REQUIRE(s.host.transitions.view().pending);
	CHECK(s.host.transitions.view().pending->requester == 1);
	CHECK(s.first.transitions.take_notices().empty());
	CHECK(s.second.transitions.take_notices()
		  == std::vector{ Notice{ Notice::Kind::dropped, net::host_player, TransitionDrop::busy } });

	// The first is carried out; then the host's travel is under way
	s.host.game.waiting = TransitionWait::none;
	s.host.transitions.tick();
	s.host.game.travel_under_way = true;
	s.second.transitions.requested(MapCall::by_name, "Level_B", "");
	s.star.deliver();
	CHECK_FALSE(s.host.transitions.view().pending);
	CHECK(dropped(s.host, TransitionDrop::busy) == 2);
	CHECK(s.host.game.calls.size() == 1);
}

TEST_CASE("the host's own map change takes a pending request along and names the host", "[game][transitions]")
{
	TransitionStar s;
	s.host.game.waiting = TransitionWait::busy;
	s.first.transitions.requested(MapCall::by_name, "Level_A", "");
	s.star.deliver();

	s.host.transitions.map_changing(true);
	CHECK_FALSE(s.host.transitions.view().pending);
	CHECK(s.host.transitions.view().taken_along == 1);
	CHECK(s.host.game.written.empty());
	s.star.deliver();
	for (TransitionPeer* peer : s.all())
	{
		CHECK(peer->transitions.take_notices() == std::vector{ Notice{ Notice::Kind::started, net::host_player } });
	}
	s.host.game.waiting = TransitionWait::none;
	s.host.transitions.tick();
	CHECK(s.host.game.calls.empty());

	// With no client in its game, the host's change tells nobody
	s.host.transitions.map_changing(false);
	s.star.deliver();
	for (TransitionPeer* peer : s.all())
	{
		CHECK(peer->transitions.take_notices().empty());
	}
}

TEST_CASE("a requester that leaves drops its request with no event", "[game][transitions]")
{
	TransitionStar s;
	s.host.game.waiting = TransitionWait::busy;
	s.first.transitions.requested(MapCall::by_name, "Level_A", "");
	s.star.deliver();
	s.star.host.replicator.player_left(1);
	CHECK_FALSE(s.host.transitions.view().pending);
	s.star.deliver();
	CHECK(s.first.transitions.take_notices().empty());
	CHECK(s.host.transitions.view().dropped == std::array<std::uint64_t, 4>{});
}

TEST_CASE("a request from a client not in the host's game is dropped", "[game][transitions]")
{
	TransitionStar s;
	s.host.game.players_in_game = { 2 };
	s.first.transitions.requested(MapCall::by_name, "Level_A", "");
	s.star.deliver();
	CHECK_FALSE(s.host.transitions.view().pending);
	CHECK(s.first.transitions.take_notices()
		  == std::vector{ Notice{ Notice::Kind::dropped, net::host_player, TransitionDrop::not_in_game } });
	CHECK_FALSE(s.first.transitions.view().requested);
}

TEST_CASE("a malformed request or event is counted and dropped", "[game][transitions]")
{
	TransitionStar s;
	s.host.transitions.on_request(1, wire::Request{ Transitions::subsystem_id, 1, bytes_of({ 3 }) });
	s.host.transitions.on_request(1, wire::Request{ Transitions::subsystem_id, 9, {} });
	CHECK(s.host.transitions.view().malformed == 2);
	CHECK_FALSE(s.host.transitions.view().pending);

	s.first.transitions.on_event(wire::Event{ 1, net::host_player, Transitions::subsystem_id, 3, bytes_of({ 5 }) });
	s.first.transitions.on_event(wire::Event{ 2, net::host_player, Transitions::subsystem_id, 2, {} });
	CHECK(s.first.transitions.view().malformed == 2);
	CHECK(s.first.transitions.take_notices().empty());
}

TEST_CASE("a map change with a name over the limit is not sent", "[game][transitions]")
{
	TransitionStar s;
	s.first.transitions.requested(MapCall::by_name, std::string(max_transition_name + 1, 'L'), "");
	s.star.deliver();
	CHECK_FALSE(s.first.transitions.view().requested);
	CHECK(s.host.transitions.view().requests == 0);
}

TEST_CASE("what the host waits for names its busy state", "[game][transitions]")
{
	CHECK(wait_text(TransitionWait::busy, Busy::dialogue) == "busy: in a dialogue");
	CHECK(wait_text(TransitionWait::gameplay_paused, Busy::none) == "gameplay paused");
	CHECK(wait_text(TransitionWait::requester, Busy::menu) == "the requester");
	CHECK(to_string(TransitionDrop::left) == "the host left that map");
}

TEST_CASE("a client's map change that no travel carries out lets its held screen go", "[game][transitions]")
{
	TransitionStar s;
	// The campfire's sleep: a request the host carries out, so the travel's load ends the hold
	s.second.transitions.requested(MapCall::by_name, "WorldMap", "Level.SpawnPoint.WorldMap.Dynamic");
	s.star.deliver();
	s.host.transitions.tick();
	s.star.deliver();
	CHECK(s.host.game.calls.size() == 1);
	CHECK(s.second.game.let_goes == 0);

	// Skipped with nothing sent, or not sent: let go at once
	s.first.transitions.skipped();
	CHECK(s.first.game.let_goes == 1);
	s.first.transitions.requested(MapCall::by_name, std::string(max_transition_name + 1, 'L'), "");
	CHECK(s.first.game.let_goes == 2);

	// Dropped: let go once the drop comes, not at a second call while it is pending
	s.host.game.unknown = { "Level_Nowhere" };
	s.first.transitions.requested(MapCall::by_name, "Level_Nowhere", "");
	s.first.transitions.requested(MapCall::by_name, "Level_Nowhere", "");
	CHECK(s.first.game.let_goes == 2);
	s.star.deliver();
	s.host.transitions.tick();
	s.star.deliver();
	CHECK(dropped(s.host, TransitionDrop::destination) == 1);
	CHECK(s.first.game.let_goes == 3);

	// Dropped busy while the host travels: the load comes later, so the screen comes back for that moment
	s.host.game.travel_under_way = true;
	s.first.transitions.requested(MapCall::by_name, "Level_A", "");
	s.star.deliver();
	CHECK(dropped(s.host, TransitionDrop::busy) == 1);
	CHECK(s.first.game.let_goes == 4);

	// The link lost while a request waits for the host: let go once; with none waiting, not
	s.host.game.travel_under_way = false;
	s.first.transitions.requested(MapCall::by_name, "Level_A", "");
	s.first.transitions.link_lost();
	CHECK(s.first.game.let_goes == 5);
	s.first.transitions.link_lost();
	CHECK(s.first.game.let_goes == 5);
	CHECK(s.second.game.let_goes == 0);
	CHECK(s.host.game.let_goes == 0);
}

TEST_CASE("a sleep at the campfire is shown on every other machine until its travel", "[game][transitions]")
{
	TransitionStar s;
	s.first.transitions.slept();
	s.star.deliver();
	CHECK(s.host.game.sleeps_shown == 1);
	CHECK(s.second.game.sleeps_shown == 1);
	CHECK(s.first.game.sleeps_shown == 0);
	CHECK(s.second.transitions.view().sleeping == std::vector<net::PlayerId>{ 1 });
	CHECK(s.second.transitions.view().faded);
	CHECK(s.second.transitions.holds_shown_fade());
	CHECK_FALSE(s.first.transitions.holds_shown_fade());

	// A forced camp's cutscene lets the held fade go on the second as it starts there: no longer held
	s.second.game.held = false;
	CHECK_FALSE(s.second.transitions.holds_shown_fade());

	// The fade pauses the host's gameplay; the sleeper's map change is carried out all the same
	s.host.game.waiting = TransitionWait::gameplay_paused;
	s.first.transitions.requested(MapCall::by_name, "WorldMap", "Level.SpawnPoint.WorldMap.Dynamic");
	s.star.deliver();
	s.host.transitions.tick();
	CHECK(s.host.game.calls.size() == 1);
	CHECK(s.host.transitions.view().sleeping.empty());
	CHECK_FALSE(s.host.transitions.view().faded);

	// The client's load of the travel ends its fade: its snapshot resets the subsystem, nothing let go
	s.star.deliver();
	s.second.transitions.reset();
	CHECK(s.second.transitions.view().sleeping.empty());
	for (TransitionPeer* peer : s.all())
	{
		CHECK(peer->game.let_goes == 0);
	}

	// Another gameplay pause still holds a request
	s.host.game.held = false;
	s.second.transitions.requested(MapCall::by_name, "Level_A", "");
	s.star.deliver();
	s.host.transitions.tick();
	CHECK(s.host.game.calls.size() == 1);
	CHECK(s.host.transitions.view().pending);
}

TEST_CASE("the host's sleep is shown on its clients", "[game][transitions]")
{
	TransitionStar s;
	s.host.transitions.slept();
	s.star.deliver();
	CHECK(s.host.game.sleeps_shown == 0);
	CHECK(s.first.game.sleeps_shown == 1);
	CHECK(s.second.game.sleeps_shown == 1);
	CHECK(s.first.transitions.view().sleeping == std::vector<net::PlayerId>{ net::host_player });

	// A client whose link is lost before the travel plays on alone, its fade let go
	s.first.transitions.link_lost();
	CHECK(s.first.game.let_goes == 1);
	CHECK(s.first.transitions.view().sleeping.empty());
}

TEST_CASE("a sleep that leads to no travel is let go on every machine", "[game][transitions]")
{
	TransitionStar s;
	const auto sleep_and_ask = [&](TransitionPeer& sleeper, std::string level)
	{
		sleeper.transitions.slept();
		sleeper.transitions.requested(MapCall::by_name, std::move(level), "");
		s.star.deliver();
		s.host.transitions.tick();
		s.star.deliver();
	};

	// The host's game has no such level
	s.host.game.unknown = { "Level_Nowhere" };
	sleep_and_ask(s.first, "Level_Nowhere");
	CHECK(s.host.game.let_goes == 1);
	CHECK(s.second.game.let_goes == 1);
	CHECK(s.first.game.let_goes == 1); // its own fade
	CHECK(s.second.transitions.view().sleeping.empty());

	// Its map change could not be sent: it tells the host
	s.first.transitions.slept();
	s.first.transitions.requested(MapCall::by_name, std::string(max_transition_name + 1, 'L'), "");
	s.star.deliver();
	CHECK(s.host.game.let_goes == 2);
	CHECK(s.second.game.let_goes == 2);

	// Dropped busy behind another's request: none of its own follows, so it is let go
	s.host.game.waiting = TransitionWait::busy;
	s.second.transitions.requested(MapCall::by_name, "Level_A", "");
	s.star.deliver();
	s.first.transitions.slept();
	s.first.transitions.requested(MapCall::by_name, "Level_B", "");
	s.star.deliver();
	CHECK(dropped(s.host, TransitionDrop::busy) == 1);
	CHECK(s.host.game.let_goes == 3);
	CHECK(s.second.game.let_goes == 3);

	// A sleep while the host travels is not shown: its event would come after the travellers' load, on the new map; its
	// map change is dropped busy and the travel takes the sleeper along
	s.host.game.travel_under_way = true;
	const auto shown = s.second.game.sleeps_shown;
	s.first.transitions.slept();
	s.first.transitions.requested(MapCall::by_name, "Level_B", "");
	s.star.deliver();
	CHECK(dropped(s.host, TransitionDrop::busy) == 2);
	CHECK(s.second.game.sleeps_shown == shown);
	CHECK(s.host.transitions.view().sleeping.empty());
	CHECK(s.second.transitions.view().sleeping.empty());
	CHECK(s.host.game.let_goes == 3);
	CHECK(s.second.game.let_goes == 3);
	s.host.game.travel_under_way = false;

	// Shown again, then the sleeper leaves before any travel
	s.first.transitions.slept();
	s.star.deliver();
	CHECK(s.second.transitions.view().sleeping == std::vector<net::PlayerId>{ 1 });

	s.star.host.replicator.player_left(1);
	s.star.deliver();
	CHECK(s.host.game.let_goes == 4);
	CHECK(s.second.game.let_goes == 4);
}

TEST_CASE("sleeps shown at once fade once, and a machine not free shows none", "[game][transitions]")
{
	TransitionStar s;
	s.second.game.free_for_sleep = false;
	s.first.transitions.slept();
	s.star.deliver();
	CHECK(s.host.game.sleeps_shown == 1);
	CHECK(s.second.game.sleeps_shown == 0);
	CHECK_FALSE(s.second.transitions.view().faded);

	// The host's own sleep with the client's: one fade on the other client; the first's own is under way
	s.first.game.free_for_sleep = false;
	s.second.game.free_for_sleep = true;
	s.host.transitions.slept();
	s.star.deliver();
	CHECK(s.first.game.sleeps_shown == 0);
	CHECK(s.second.game.sleeps_shown == 1);
	CHECK(s.second.transitions.view().sleeping == std::vector<net::PlayerId>{ 1, net::host_player });

	// The first's sleep led nowhere: the host's still stands there, so the fade stays
	s.star.host.replicator.player_left(1);
	s.star.deliver();
	CHECK(s.second.game.let_goes == 0);
	CHECK(s.second.transitions.view().sleeping == std::vector<net::PlayerId>{ net::host_player });
	CHECK(s.host.game.let_goes == 1);

	// The host's travel: the GameInstance's ChangeMap lets its own fade go, nothing more
	s.host.transitions.map_changing(true);
	CHECK(s.host.game.let_goes == 1);
}

TEST_CASE("a host that stops its session lets its shown sleep go", "[game][transitions]")
{
	TransitionStar s;
	s.first.transitions.slept();
	s.star.deliver();
	CHECK(s.host.transitions.view().faded);
	s.star.host.replicator.stop();
	CHECK(s.host.game.let_goes == 1);
	CHECK_FALSE(s.host.transitions.view().faded);
}

TEST_CASE("a malformed sleep is counted and dropped", "[game][transitions]")
{
	TransitionStar s;
	s.host.transitions.on_request(1, wire::Request{ Transitions::subsystem_id, 4, bytes_of({ 1 }) });
	s.first.transitions.on_event(wire::Event{ 1, net::host_player, Transitions::subsystem_id, 4, {} });
	s.first.transitions.on_event(wire::Event{ 2, net::host_player, Transitions::subsystem_id, 5, bytes_of({ 1, 2 }) });
	CHECK(s.host.transitions.view().malformed == 1);
	CHECK(s.first.transitions.view().malformed == 2);
	CHECK(s.host.game.sleeps_shown == 0);
	CHECK(s.first.game.sleeps_shown == 0);
}
