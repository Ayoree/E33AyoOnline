// Network IDs, the registry, ownership, the channels and the decision points, over an in-memory host and clients.
#include "replication_harness.hpp"

#include "net_id.hpp"
#include "registry.hpp"
#include "wire.hpp"

#include <e33/net/serialize.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace e33::game;
using e33::tests::bytes_of;
using e33::tests::Peer;
using e33::tests::Recorder;
using e33::tests::Star;
namespace net = e33::net;

TEST_CASE("network IDs hash names without case and survive the wire", "[game][replication]")
{
	CHECK(placed_id(L"/Game/A.A.PersistentLevel.Chest_1") == placed_id(L"/Game/A.A.PersistentLevel.Chest_1"));
	// Each process spells a name as it first met it
	CHECK(placed_id(L"/Game/A.A.PersistentLevel.Chest_1") == placed_id(L"/game/a.a.persistentlevel.chest_1"));
	CHECK(placed_id(L"/Game/A.A.PersistentLevel.Chest_1") != placed_id(L"/Game/A.A.PersistentLevel.Chest_2"));
	CHECK(character_id(L"Maelle") == character_id(L"maelle"));
	CHECK(name_hash(L"/Game/Level.Level") == name_hash(L"/game/level.LEVEL"));
	CHECK(placed_id(L"x").kind == Kind::placed);
	CHECK(named_id("token") != placed_id(L"token"));
	CHECK(player_id(3) == NetId{ Kind::player, 3 });

	// A level's actors hashed from the level's path once: the same IDs as their full paths
	const PlacedIds level(L"/Game/A/_Generated_/CELL.Level_A.PersistentLevel");
	CHECK(level.child(L"Chest_1") == placed_id(L"/Game/A/_Generated_/CELL.Level_A.PersistentLevel.Chest_1"));
	CHECK(level.child(L"CHEST_1") == placed_id(L"/game/a/_generated_/cell.level_a.persistentlevel.chest_1"));
	CHECK(level.child(L"Chest_1") != level.child(L"Chest_2"));

	std::vector<std::byte> out;
	net::Writer writer(out);
	NetId id = character_id(L"Gustave");
	serialize(writer, id);
	CHECK(out.size() == net_id_size);
	net::Reader reader(out);
	NetId back;
	REQUIRE(serialize(reader, back));
	CHECK(back == id);
	out[0] = std::byte{ 99 };
	net::Reader bad(out);
	CHECK_FALSE(serialize(bad, back));
}

TEST_CASE("replication messages survive the codec and malformed ones are refused", "[game][replication]")
{
	const wire::Event event{ 5, 2, 9, 1, bytes_of({ 1, 2, 3 }) };
	const auto decoded_event = wire::decode(wire::encode(event));
	REQUIRE(decoded_event);
	CHECK(std::get<wire::Event>(*decoded_event) == event);

	const wire::Request request{ 9, 4, bytes_of({ 7 }) };
	const auto decoded_request = wire::decode(wire::encode(request));
	REQUIRE(decoded_request);
	CHECK(std::get<wire::Request>(*decoded_request) == request);

	const wire::Forwarded forwarded{ 2, request };
	const auto decoded_forwarded = wire::decode(wire::encode(forwarded));
	REQUIRE(decoded_forwarded);
	CHECK(std::get<wire::Forwarded>(*decoded_forwarded) == forwarded);
	// The host's network thread makes it from the encoded request alone
	CHECK(wire::forward(2, wire::encode(request)) == wire::encode(forwarded));
	CHECK(wire::forward(2, wire::encode(event)).empty());
	CHECK(wire::forward(2, bytes_of({ wire::request_type, 9 })).empty());

	const wire::State state{ 7, 6, 0x5u,
		{ { player_id(1), 1, 1000, bytes_of({ 1, 2 }) }, { named_id("a"), 2, 2000, {} } } };
	std::vector<std::byte> encoded = wire::encode(state);
	const auto decoded_state = wire::decode(encoded);
	REQUIRE(decoded_state);
	CHECK(std::get<wire::State>(*decoded_state) == state);

	CHECK(wire::is_replication(encoded));
	CHECK_FALSE(wire::is_replication(bytes_of({ 1 })));
	encoded.pop_back();
	CHECK_FALSE(wire::decode(encoded));
	CHECK_FALSE(wire::decode(bytes_of({ wire::state_type, 1 })));
	CHECK_FALSE(wire::decode(bytes_of({ 30 })));
	CHECK_FALSE(wire::decode({}));
}

TEST_CASE("a tick's state too large for one packet is split", "[game][replication]")
{
	std::vector<wire::StateEntry> entries;
	for (int i = 0; i < 20; ++i)
	{
		entries.push_back({ player_id(static_cast<net::PlayerId>(i)), 1, 10, std::vector<std::byte>(200) });
	}
	const auto parts = wire::split_states(entries);
	CHECK(parts.size() > 1);
	std::size_t total = 0;
	for (const auto part : parts)
	{
		const std::vector<std::byte> message
			= wire::encode(wire::State{ 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, { part.begin(), part.end() } });
		CHECK(message.size() <= net::max_state_message);
		const auto decoded = wire::decode(message);
		REQUIRE(decoded);
		total += std::get<wire::State>(*decoded).entries.size();
	}
	CHECK(total == entries.size());
}

TEST_CASE("the registry follows levels, objects gone and ambiguous IDs", "[game][replication]")
{
	std::set<Registry::Ref> alive{ 1, 2, 3, 4 };
	Registry registry(
		[&](Registry::Ref ref)
		{
			return alive.contains(ref);
		});
	const NetId chest = placed_id(L"chest");
	const NetId door = placed_id(L"door");
	registry.level_shown(100, "Level_A", { { chest, 1 }, { door, 2 } }, 5);
	CHECK(registry.resolve(chest) == 1);
	CHECK(registry.view().placed == 2);

	alive.erase(1); // destroyed at run time
	CHECK(registry.resolve(chest) == 0);

	registry.level_shown(200, "Level_B", { { door, 3 } }, 5); // the same path in a second level
	CHECK(registry.resolve(door) == 0);
	CHECK(registry.view().ambiguous == 1);
	registry.level_hidden(200);
	CHECK(registry.resolve(door) == 2);
	CHECK(registry.view().ambiguous == 0);

	const NetId spawned{ Kind::dynamic, 1 };
	registry.bind(spawned, 4);
	CHECK(registry.resolve(spawned) == 4);
	registry.unbind(spawned);
	CHECK(registry.resolve(spawned) == 0);

	registry.world_changed();
	CHECK(registry.resolve(door) == 0);
	CHECK(registry.view().levels.empty());
}

TEST_CASE("a level's digest does not depend on the order of its actors", "[game][replication]")
{
	const auto always = [](Registry::Ref)
	{
		return true;
	};
	Registry a(always);
	Registry b(always);
	a.level_shown(1, "L", { { placed_id(L"x"), 1 }, { placed_id(L"y"), 2 } }, 0);
	b.level_shown(1, "L", { { placed_id(L"y"), 5 }, { placed_id(L"x"), 6 } }, 0);
	CHECK(a.digests() == b.digests());
	b.level_shown(1, "L", { { placed_id(L"y"), 5 } }, 0);
	CHECK(a.digests() != b.digests());
}

TEST_CASE("every client applies the host's events in host order", "[game][replication]")
{
	Star star;
	star.join(star.client(0));
	star.join(star.client(1));
	Peer& host = star.host;
	host.replicator.emit(host.recorder, 1, bytes_of({ 1 }));
	host.replicator.emit(host.recorder, 1, bytes_of({ 2 }));
	host.replicator.emit(host.recorder, 1, bytes_of({ 3 }), 2); // to player 2 only
	star.deliver();

	const auto& first = star.client(0).recorder.events;
	REQUIRE(first.size() == 2);
	CHECK(first[0].payload == bytes_of({ 1 }));
	CHECK(first[1].payload == bytes_of({ 2 }));
	const auto& second = star.client(1).recorder.events;
	REQUIRE(second.size() == 3);
	CHECK(second[2].seq == 3);
	CHECK(star.client(1).replicator.view().seq == 3);
}

TEST_CASE("a client's request reaches the host, and the host's answer everyone", "[game][replication]")
{
	Star star;
	star.join(star.client(0));
	star.join(star.client(1));
	star.host.recorder.echo = true;
	CHECK(star.client(0).replicator.request(star.client(0).recorder, 4, bytes_of({ 9 })));
	star.deliver();

	REQUIRE(star.host.recorder.requests.size() == 1);
	CHECK(star.host.recorder.requests[0].first == 1);
	for (int i = 0; i < 2; ++i)
	{
		const auto& events = star.client(i).recorder.events;
		REQUIRE(events.size() == 1);
		CHECK(events[0].origin == 1);
		CHECK(events[0].payload == bytes_of({ 9 }));
	}
}

TEST_CASE("a client's request of a forwarded type reaches the other clients in the game through the host's network "
		  "thread; the host still takes it",
	"[game][replication]")
{
	Star star(3);
	star.join(star.client(0));
	star.join(star.client(1)); // the third is not in the host's game
	Peer& sender = star.client(0);
	CHECK(sender.replicator.request(sender.recorder, Recorder::forwarded_type, bytes_of({ 7 })));
	CHECK(sender.replicator.request(sender.recorder, 4, bytes_of({ 8 }))); // not declared forwarded
	star.deliver();

	CHECK(star.forwarded_messages == 1);
	CHECK(star.host.recorder.requests.size() == 2);
	CHECK(sender.recorder.forwards.empty());
	const wire::Request forwarded{ Recorder::subsystem_id, Recorder::forwarded_type, bytes_of({ 7 }) };
	CHECK(star.client(1).recorder.forwards == std::vector{ std::pair{ net::PlayerId{ 1 }, forwarded } });
	CHECK(star.client(1).recorder.events.empty());
	CHECK(star.client(2).recorder.forwards.empty());
	const auto view = star.client(1).replicator.view();
	const auto recorder = std::ranges::find(view.subsystems, std::string("recorder"), &Replicator::SubsystemView::name);
	REQUIRE(recorder != view.subsystems.end());
	CHECK(recorder->forwarded_in == 1);

	const net::Forward forward = star.host.replicator.forwarder();
	CHECK(forward(1, wire::encode(wire::Request{ Recorder::subsystem_id, 4, {} })).empty());
	CHECK(forward(1, wire::encode(wire::Request{ core_subsystem, Recorder::forwarded_type, {} })).empty());
	CHECK(forward(1, wire::encode(wire::Event{ 1, 1, Recorder::subsystem_id, Recorder::forwarded_type, {} })).empty());

	// A client takes a forwarded message only from the host, and only of a type its subsystem declares
	star.client(1).replicator.message(
		net::host_player, wire::encode(wire::Forwarded{ 1, { Recorder::subsystem_id, 4, {} } }));
	star.client(1).replicator.message(2, wire::encode(wire::Forwarded{ 2, forwarded }));
	CHECK(star.client(1).recorder.forwards.size() == 1);
	CHECK(star.client(1).replicator.view().malformed == 2);
}

TEST_CASE("a client getting the host's game holds forwarded messages among the events in arrival order; the cut drops "
		  "those before its last event",
	"[game][replication]")
{
	Star star(2);
	star.join(star.client(0));
	Peer& host = star.host;
	Peer& sender = star.client(0);
	Peer& joiner = star.client(1);
	joiner.replicator.hold();
	host.replicator.emit(host.recorder, 1, bytes_of({ 1 }));
	star.deliver();
	sender.replicator.request(sender.recorder, Recorder::forwarded_type, bytes_of({ 10 }));
	star.deliver();
	host.replicator.emit(host.recorder, 1, bytes_of({ 2 }));
	star.deliver();
	sender.replicator.request(sender.recorder, Recorder::forwarded_type, bytes_of({ 11 }));
	star.deliver();
	CHECK(joiner.recorder.arrivals.empty());
	CHECK(joiner.replicator.view().held == 4);
	SnapshotCut cut = host.replicator.cut();

	SECTION("a snapshot through the first event: the rest in the order they came")
	{
		cut.events_through = 1;
		joiner.replicator.cut_received(cut);
		CHECK(joiner.replicator.view().held == 3);
		joiner.replicator.in_game();
		CHECK(joiner.recorder.arrivals == "fef");
		REQUIRE(joiner.recorder.forwards.size() == 2);
		CHECK(joiner.recorder.forwards[0].second.payload == bytes_of({ 10 }));
		CHECK(joiner.recorder.forwards[1].second.payload == bytes_of({ 11 }));
		CHECK(joiner.recorder.events[0].payload == bytes_of({ 2 }));
	}
	SECTION("through the second: only the forwarded one after it")
	{
		cut.events_through = 2;
		joiner.replicator.cut_received(cut);
		joiner.replicator.in_game();
		CHECK(joiner.recorder.arrivals == "f");
		CHECK(joiner.recorder.forwards[0].second.payload == bytes_of({ 11 }));
		CHECK(joiner.replicator.view().cut_dropped == 3);
	}
	SECTION("an event the snapshot has, coming after it, drops the forwarded ones held before it")
	{
		cut.events_through = 3;
		joiner.replicator.cut_received(cut);
		CHECK(joiner.replicator.view().held == 1);
		host.replicator.emit(host.recorder, 1, bytes_of({ 3 }));
		star.deliver();
		CHECK(joiner.replicator.view().held == 0);
		joiner.replicator.in_game();
		CHECK(joiner.recorder.arrivals.empty());
		CHECK(joiner.replicator.view().cut_dropped == 5);
	}
}

TEST_CASE(
	"a joining client drops what its snapshot holds and applies the rest after the verdict", "[game][replication]")
{
	Star star(1);
	Peer& host = star.host;
	Peer& client = star.client(0);
	client.replicator.hold();
	host.replicator.emit(host.recorder, 1, bytes_of({ 1 })); // in the snapshot
	const SnapshotCut cut = host.replicator.cut();
	host.replicator.emit(host.recorder, 1, bytes_of({ 2 })); // after it was made
	star.deliver();
	CHECK(client.recorder.events.empty());
	CHECK_FALSE(client.replicator.can_request()); // the host's game is not here yet

	client.replicator.cut_received(cut);
	CHECK(client.replicator.can_request());
	host.replicator.emit(host.recorder, 1, bytes_of({ 3 }));
	star.deliver();
	CHECK(client.recorder.events.empty());

	client.replicator.in_game();
	REQUIRE(client.recorder.events.size() == 2);
	CHECK(client.recorder.events[0].payload == bytes_of({ 2 }));
	CHECK(client.recorder.events[1].payload == bytes_of({ 3 }));
	CHECK(client.replicator.view().cut_dropped == 1);

	host.replicator.emit(host.recorder, 1, bytes_of({ 4 }));
	star.deliver();
	CHECK(client.recorder.events.size() == 3);
}

TEST_CASE("a client out of the host's game applies and sends nothing", "[game][replication]")
{
	Star star(1);
	Peer& host = star.host;
	Peer& client = star.client(0);
	host.replicator.emit(host.recorder, 1, {});
	star.deliver();
	CHECK(client.recorder.events.empty());

	star.join(client);
	host.replicator.emit(host.recorder, 1, {});
	star.deliver();
	CHECK(client.recorder.events.size() == 1);

	client.replicator.out_of_game();
	host.replicator.emit(host.recorder, 1, {});
	star.deliver();
	CHECK(client.recorder.events.size() == 1);
	CHECK_FALSE(client.replicator.request(client.recorder, 1, {}));
}

TEST_CASE("too many held events are dropped and the client asks for a fresh snapshot", "[game][replication]")
{
	Star star(1);
	Peer& host = star.host;
	Peer& client = star.client(0);
	client.replicator.hold();
	const SnapshotCut cut = host.replicator.cut();
	for (std::size_t i = 0; i <= max_held_events; ++i)
	{
		host.replicator.emit(host.recorder, 1, {});
	}
	star.deliver();
	client.replicator.cut_received(cut);
	client.replicator.in_game();
	CHECK(client.recorder.events.empty());
	CHECK(client.replicator.view().overflows == 1);
	CHECK(client.replicator.take_resync_request());
	CHECK_FALSE(client.replicator.take_resync_request());
}

namespace
{

void write(Peer& peer, std::initializer_list<int> value)
{
	peer.recorder.to_write = { { player_id(peer.id), Recorder::stream, 0, bytes_of(value) } };
}

void run(Star& star, std::uint64_t from, std::uint64_t to)
{
	for (std::uint64_t time = from; time <= to; time += 1000)
	{
		star.tick(time);
		star.deliver();
	}
}

std::size_t state_packets(const Star& star)
{
	return static_cast<std::size_t>(std::ranges::count_if(star.wires.packets,
		[](const e33::tests::Packet& packet)
		{
			return packet.channel == net::Channel::state;
		}));
}

} // namespace

TEST_CASE("the newest state wins and the host relays it with its owner's stamp", "[game][replication]")
{
	Star star;
	star.join(star.client(0));
	star.join(star.client(1));
	Peer& owner = star.client(0);
	Peer& other = star.client(1);
	write(owner, { 1 });
	run(star, 1000, 2000);
	write(owner, { 2 });
	run(star, 3000, 4000);

	// Each value reaches the other client in order, with its owner's stamp; an older stamp is never taken
	const auto& seen = other.recorder.states;
	REQUIRE(!seen.empty());
	CHECK(seen.front().id == player_id(1));
	CHECK(seen.front().bytes == bytes_of({ 1 }));
	CHECK(seen.back().bytes == bytes_of({ 2 }));
	CHECK(seen.back().host_time_us >= 3000);
	for (std::size_t i = 1; i < seen.size(); ++i)
	{
		CHECK(seen[i].host_time_us > seen[i - 1].host_time_us);
	}
	CHECK(owner.recorder.states.empty()); // its own does not come back
	CHECK(star.host.recorder.states.back().bytes == bytes_of({ 2 }));
}

TEST_CASE("an unchanged stream is not sent once acknowledged, and a quiet player sends nothing", "[game][replication]")
{
	Star star;
	star.join(star.client(0));
	star.join(star.client(1));
	write(star.client(0), { 1 });
	run(star, 1000, 6000);
	const std::size_t seen = star.client(1).recorder.states.size();

	// Everyone has the value: no message at all while nothing changes
	star.tick(7000);
	CHECK(state_packets(star) == 0);
	star.deliver();
	run(star, 8000, 9000);
	CHECK(star.client(1).recorder.states.size() == seen);
	CHECK(star.host.replicator.view().state_bytes == 0);
	const auto links = star.host.replicator.view().links;
	REQUIRE(links.size() == 2);
	CHECK(links[0].acknowledged == 0); // its owner is not sent its own stream
	CHECK(links[1].acknowledged == 1);
}

TEST_CASE("a changed value is sent until acknowledged, through loss", "[game][replication]")
{
	Star star;
	star.join(star.client(0));
	star.join(star.client(1));
	write(star.client(0), { 1 });
	run(star, 1000, 5000);
	write(star.client(0), { 2 });
	star.wires.drop_state = true;
	run(star, 6000, 8000);
	star.wires.drop_state = false;
	run(star, 9000, 12000);
	CHECK(star.client(1).recorder.states.back().bytes == bytes_of({ 2 }));
	star.tick(13000);
	CHECK(state_packets(star) == 0);
}

TEST_CASE("a stream resuming after a quiet time first repeats its held value", "[game][replication]")
{
	Star star;
	star.join(star.client(0));
	star.join(star.client(1));
	write(star.client(0), { 1 });
	run(star, 1000, 10000);
	auto& seen = star.client(1).recorder.states;
	const std::uint64_t quiet_from = seen.back().host_time_us;
	REQUIRE(quiet_from < 9000);
	write(star.client(0), { 2 });
	run(star, 11000, 13000);

	// The other client learns the old value held until the last tick before the change, then the new one
	REQUIRE(seen.size() >= 3);
	const auto changed = std::ranges::find_if(seen,
		[](const Recorder::Seen& entry)
		{
			return entry.bytes == bytes_of({ 2 });
		});
	REQUIRE(changed != seen.end());
	REQUIRE(changed != seen.begin());
	const Recorder::Seen& held = *(changed - 1);
	CHECK(held.bytes == bytes_of({ 1 }));
	CHECK(held.host_time_us == 10000);
	CHECK(changed->host_time_us == 11000);
}

TEST_CASE("a client entering the game gets every stream, quiet ones included", "[game][replication]")
{
	Star star;
	star.join(star.client(0));
	write(star.client(0), { 4 });
	write(star.host, { 5 });
	run(star, 1000, 6000);
	star.tick(7000);
	CHECK(state_packets(star) == 0);
	star.deliver();

	star.join(star.client(1));
	run(star, 8000, 10000);
	const auto& seen = star.client(1).recorder.states;
	CHECK(std::ranges::any_of(seen,
		[](const Recorder::Seen& entry)
		{
			return entry.id == player_id(1) && entry.bytes == bytes_of({ 4 });
		}));
	CHECK(std::ranges::any_of(seen,
		[](const Recorder::Seen& entry)
		{
			return entry.id == player_id(0) && entry.bytes == bytes_of({ 5 });
		}));

	// A client starting over (a resync) gets them again
	const std::size_t before = seen.size();
	star.join(star.client(1));
	run(star, 11000, 13000);
	CHECK(seen.size() >= before + 2);
}

TEST_CASE("a stream held back from a client goes to it once it may, and again once both sides forget it",
	"[game][replication]")
{
	Star star;
	star.join(star.client(0));
	star.join(star.client(1));
	const auto& seen = star.client(1).recorder.states;
	star.host.recorder.held_back.insert({ player_id(1), 2 });
	write(star.client(0), { 1 });
	run(star, 1000, 5000);
	CHECK(seen.empty());
	CHECK(star.host.recorder.states.back().bytes == bytes_of({ 1 }));

	star.host.recorder.held_back.clear();
	run(star, 6000, 6000);
	REQUIRE(seen.size() == 1);
	CHECK(seen.back().bytes == bytes_of({ 1 }));
	run(star, 7000, 9000);
	CHECK(seen.size() == 1);

	// The client drops it while held back; the value, unchanged, keeps the stamp it was received with
	star.host.recorder.held_back.insert({ player_id(1), 2 });
	star.client(1).replicator.forget_received(player_id(1), Recorder::stream);
	star.host.replicator.forget_sent(player_id(1), Recorder::stream, 2);
	run(star, 10000, 12000);
	star.host.recorder.held_back.clear();
	run(star, 13000, 15000);
	REQUIRE(seen.size() == 2);
	CHECK(seen.back().bytes == bytes_of({ 1 }));
	CHECK(seen.back().host_time_us == seen.front().host_time_us);
}

TEST_CASE("the host takes state only from the stream's owner", "[game][replication]")
{
	Star star;
	star.join(star.client(0));
	star.join(star.client(1));
	const wire::State forged{ 1, 0, 0, { { player_id(2), Recorder::stream, 5, bytes_of({ 1 }) } } };
	star.host.replicator.message(1, wire::encode(forged));
	CHECK(star.host.recorder.states.empty());
	bool counted = false;
	for (const auto& row : star.host.replicator.view().subsystems)
	{
		counted = counted || (row.name == "recorder" && row.dropped == 1);
	}
	CHECK(counted);

	// Its own writer refuses it too
	star.client(0).recorder.to_write = { { player_id(2), Recorder::stream, 0, bytes_of({ 1 }) } };
	star.tick(1000);
	star.deliver();
	CHECK(star.host.recorder.states.empty());
}

namespace
{

// The recorder's events and requests, or its stream's entries
Replicator::Traffic traffic_of(const Peer& peer, std::optional<std::uint8_t> stream)
{
	const Replicator::View view = peer.replicator.view();
	const auto found = std::ranges::find_if(view.traffic,
		[&](const Replicator::TrafficView& row)
		{
			return row.subsystem == "recorder" && row.stream == stream;
		});
	REQUIRE(found != view.traffic.end());
	return found->traffic;
}

std::size_t bytes_on(
	const std::map<e33::tests::Wires::Way, std::size_t>& counts, const Peer& peer, net::Channel channel)
{
	const auto found = counts.find({ peer.id, channel });
	return found != counts.end() ? found->second : 0;
}

} // namespace

TEST_CASE(
	"the replicator counts the bytes it hands the session and receives, by subsystem and stream", "[game][replication]")
{
	Star star;
	star.join(star.client(0));
	star.join(star.client(1));
	star.host.recorder.echo = true;
	REQUIRE(star.client(0).replicator.request(star.client(0).recorder, 4, bytes_of({ 9 })));
	star.host.replicator.emit(star.host.recorder, 1, bytes_of({ 1, 2, 3 }), 2);
	write(star.client(0), { 5, 6 });
	run(star, 1000, 6000);

	// Every byte of every message, once per handing and once per delivery
	for (const Peer* peer : { &star.host, &star.client(0), &star.client(1) })
	{
		const Replicator::View view = peer->replicator.view();
		Replicator::Bytes reliable;
		for (const Replicator::TrafficView& row : view.traffic)
		{
			if (!row.stream)
			{
				reliable.out += row.traffic.total.out;
				reliable.in += row.traffic.total.in;
			}
		}
		CHECK(reliable.out == bytes_on(star.wires.handed, *peer, net::Channel::reliable));
		CHECK(reliable.in == bytes_on(star.wires.delivered, *peer, net::Channel::reliable));
		CHECK(view.state.total.out == bytes_on(star.wires.handed, *peer, net::Channel::state));
		CHECK(view.state.total.in == bytes_on(star.wires.delivered, *peer, net::Channel::state));
	}

	// The request's echo to everyone is handed over once and reaches each client; the event to player 2 only it
	const Replicator::Traffic host_events = traffic_of(star.host, std::nullopt);
	const Replicator::Traffic asker = traffic_of(star.client(0), std::nullopt);
	const Replicator::Traffic other = traffic_of(star.client(1), std::nullopt);
	CHECK(host_events.total.in == asker.total.out);
	CHECK(host_events.total.out == other.total.in);
	CHECK(other.total.in - asker.total.in
		  == wire::encode(wire::Event{ 2, net::host_player, Recorder::subsystem_id, 1, bytes_of({ 1, 2, 3 }) }).size());

	// The stream's entry, each time it went out, received by the host and relayed to the other client
	const std::size_t entry = wire::encoded_size({ player_id(1), Recorder::stream, 0, bytes_of({ 5, 6 }) });
	const Replicator::Traffic owner = traffic_of(star.client(0), Recorder::stream);
	CHECK(owner.total.out >= entry);
	CHECK(owner.total.out % entry == 0);
	CHECK(traffic_of(star.host, Recorder::stream).total.in == owner.total.out);
	CHECK(traffic_of(star.client(1), Recorder::stream).total.in == traffic_of(star.host, Recorder::stream).total.out);
	CHECK(traffic_of(star.client(1), Recorder::stream).total.out == 0);
}

TEST_CASE("the replicator's rates are the bytes of its last whole second, per second", "[game][replication]")
{
	Star star(1);
	star.join(star.client(0));
	Peer& host = star.host;
	Peer& client = star.client(0);
	star.tick(10'000'000); // the first second starts
	star.deliver();
	const std::size_t before = bytes_on(star.wires.handed, host, net::Channel::reliable);
	host.replicator.emit(host.recorder, 1, bytes_of({ 1, 2, 3 }));
	const std::size_t event = bytes_on(star.wires.handed, host, net::Channel::reliable) - before;
	star.deliver();
	star.tick(10'500'000);
	star.deliver();
	CHECK(traffic_of(host, std::nullopt).rate.out == 0); // not a whole second yet
	star.tick(11'000'000);
	star.deliver();
	CHECK(traffic_of(host, std::nullopt).rate.out == event);
	CHECK(traffic_of(client, std::nullopt).rate.in == event);

	// A second and a half with a stream and no event: the stream's bytes over that time
	write(client, { 5, 6 });
	star.tick(11'400'000);
	star.deliver();
	star.tick(11'800'000);
	star.deliver();
	const std::uint64_t sent = traffic_of(client, Recorder::stream).total.out;
	REQUIRE(sent > 0);
	star.tick(12'500'000);
	star.deliver();
	CHECK(traffic_of(host, std::nullopt).rate.out == 0);
	CHECK(traffic_of(client, std::nullopt).rate.in == 0);
	CHECK(traffic_of(client, Recorder::stream).rate.out == sent * 2 / 3);
	CHECK(traffic_of(host, Recorder::stream).rate.in == sent * 2 / 3);
	CHECK(traffic_of(host, Recorder::stream).total.in == sent);
}

TEST_CASE("ownership: a policy grants, no policy refuses, a leaving player's IDs go back", "[game][replication]")
{
	Star star;
	star.join(star.client(0));
	star.join(star.client(1));
	const NetId token = named_id("token");
	const NetId other = named_id("other");
	star.host.replicator.allow_ownership(token,
		[](NetId, net::PlayerId)
		{
			return true;
		});
	star.client(0).replicator.ask_ownership(token);
	star.client(0).replicator.ask_ownership(other);
	star.deliver();

	CHECK(star.host.replicator.authority().owner(token) == 1);
	CHECK(star.client(1).replicator.authority().owner(token) == 1);
	CHECK(star.host.replicator.authority().owner(other) == net::host_player);
	CHECK(star.client(0).replicator.view().refused == 1);
	CHECK(star.host.replicator.cut().owners == std::vector<Owner>{ Owner{ token, 1 } });

	star.host.replicator.player_left(1);
	star.deliver();
	CHECK(star.host.replicator.authority().owner(token) == net::host_player);
	CHECK(star.client(1).replicator.authority().owner(token) == net::host_player);
}

namespace
{

Point declare(Peer& peer, Decider decider)
{
	return peer.replicator.decisions().declare("test.point", decider);
}

Decisions::PointView point_view(Peer& peer)
{
	return peer.replicator.decisions().view().front();
}

} // namespace

TEST_CASE("a host point: the clients take the host's outcomes in call order", "[game][replication]")
{
	Star star;
	star.join(star.client(0));
	star.join(star.client(1));
	const Point point = declare(star.host, Decider::host);
	declare(star.client(0), Decider::host);
	declare(star.client(1), Decider::host);

	Decisions& host = star.host.replicator.decisions();
	CHECK(host.decide<std::uint32_t>(point, NetId{}, 10) == 10);
	CHECK(host.decide<std::uint32_t>(point, NetId{}, 20) == 20);
	// The event that makes the clients decide goes after the outcomes
	star.host.replicator.emit(star.host.recorder, 1, {});
	star.deliver();

	for (int i = 0; i < 2; ++i)
	{
		Decisions& client = star.client(i).replicator.decisions();
		CHECK(client.decide<std::uint32_t>(point, NetId{}, 99) == 10);
		CHECK(client.decide<std::uint32_t>(point, NetId{}, 99) == 20);
		CHECK(client.decide<std::uint32_t>(point, NetId{}, 99) == 99); // nothing decided: a miss
		CHECK(point_view(star.client(i)).hits == 2);
		CHECK(point_view(star.client(i)).misses == 1);
	}
	CHECK(point_view(star.host).decided == 2);
}

TEST_CASE("an outcome after its call passed is late; a reset starts the counts over", "[game][replication]")
{
	Star star(1);
	star.join(star.client(0));
	const Point point = declare(star.host, Decider::host);
	declare(star.client(0), Decider::host);
	Decisions& host = star.host.replicator.decisions();
	Decisions& client = star.client(0).replicator.decisions();

	CHECK(client.decide<std::uint32_t>(point, NetId{}, 1) == 1); // before the host: a miss
	CHECK(host.decide<std::uint32_t>(point, NetId{}, 5) == 5);
	star.host.replicator.tick(0, 0);
	star.deliver();
	CHECK(point_view(star.client(0)).late == 1);

	host.reset(point);
	CHECK(host.decide<std::uint32_t>(point, NetId{}, 6) == 6);
	star.host.replicator.tick(0, 0);
	star.deliver();
	CHECK(client.decide<std::uint32_t>(point, NetId{}, 0) == 6);
	CHECK(point_view(star.client(0)).epoch == 1);
}

TEST_CASE("an owner point is decided by the owner, through the host", "[game][replication]")
{
	Star star;
	star.join(star.client(0));
	star.join(star.client(1));
	const NetId hero = named_id("hero");
	star.host.replicator.grant(hero, 1);
	star.deliver();
	const Point point = declare(star.host, Decider::owner);
	declare(star.client(0), Decider::owner);
	declare(star.client(1), Decider::owner);

	CHECK(star.client(0).replicator.decisions().decide<std::uint32_t>(point, hero, 7) == 7);
	star.client(0).replicator.tick(0, 0);
	star.deliver();
	CHECK(star.host.replicator.decisions().decide<std::uint32_t>(point, hero, 0) == 7);
	CHECK(star.client(1).replicator.decisions().decide<std::uint32_t>(point, hero, 0) == 7);

	// Player 2 does not own the hero: what it claims to have decided is dropped
	std::vector<std::byte> forged;
	net::Writer writer(forged);
	writer.u16(1);
	writer.u32(point.id);
	writer.u16(0);
	NetId context = hero;
	serialize(writer, context);
	writer.u32(1);
	writer.u8(4);
	writer.u32(9);
	star.host.replicator.message(2, wire::encode(wire::Request{ core_subsystem, 4, forged }));
	CHECK(point_view(star.host).late == 1);
	CHECK(star.host.replicator.decisions().decide<std::uint32_t>(point, hero, 0) == 0);
	CHECK(point_view(star.host).hits == 1);
}

TEST_CASE("the outcomes waiting at a point are bounded", "[game][replication]")
{
	Star star(1);
	star.join(star.client(0));
	const Point point = declare(star.host, Decider::host);
	declare(star.client(0), Decider::host);
	for (std::size_t i = 0; i < max_waiting + 10; ++i)
	{
		(void)star.host.replicator.decisions().decide<std::uint32_t>(point, NetId{}, 1);
	}
	star.host.replicator.tick(0, 0);
	star.deliver();
	CHECK(point_view(star.client(0)).waiting == max_waiting);
	CHECK(point_view(star.client(0)).late == 10);
}

TEST_CASE("a seeded point draws the same values everywhere with nothing sent", "[game][replication]")
{
	Star star;
	star.join(star.client(0));
	star.join(star.client(1));
	const Point point = declare(star.host, Decider::seeded);
	declare(star.client(0), Decider::seeded);
	declare(star.client(1), Decider::seeded);
	Decisions& host = star.host.replicator.decisions();
	Decisions& first = star.client(0).replicator.decisions();
	Decisions& second = star.client(1).replicator.decisions();

	const std::uint64_t value = host.draw(point, NetId{});
	CHECK(star.wires.packets.empty());
	CHECK(first.draw(point, NetId{}) == value);
	CHECK(host.draw(point, NetId{}) == first.draw(point, NetId{}));
	CHECK(host.draw(point, named_id("other")) != host.draw(point, NetId{}));

	host.reset(point);
	star.deliver();
	const std::uint64_t fresh = host.draw(point, NetId{});
	CHECK(fresh != value);
	CHECK(first.draw(point, NetId{}) == fresh);
	(void)second.draw(point, NetId{}); // a call the host did not make
	CHECK(second.draw(point, NetId{}) != fresh); // drifted
}

TEST_CASE("a joining client starts with no counts until the next scope", "[game][replication]")
{
	Star star(1);
	const Point point = declare(star.host, Decider::host);
	declare(star.client(0), Decider::host);
	Decisions& host = star.host.replicator.decisions();
	(void)host.decide<std::uint32_t>(point, NetId{}, 1);
	(void)host.decide<std::uint32_t>(point, NetId{}, 2);
	star.host.replicator.tick(0, 0);
	star.join(star.client(0));

	Decisions& client = star.client(0).replicator.decisions();
	CHECK(host.decide<std::uint32_t>(point, NetId{}, 3) == 3);
	star.host.replicator.tick(0, 0);
	star.deliver();
	CHECK(client.decide<std::uint32_t>(point, NetId{}, 0) == 0); // the host's third call, the client's first

	host.reset(point);
	CHECK(host.decide<std::uint32_t>(point, NetId{}, 4) == 4);
	star.host.replicator.tick(0, 0);
	star.deliver();
	CHECK(client.decide<std::uint32_t>(point, NetId{}, 0) == 4);
}

// The host's tick with a level's streams, sixty world enemies standing (their bytes unchanged once acknowledged) and
// four moving, to two clients: run by hand in Debug and Release (e33_game_tests "[perf]"), it prints the figures.
TEST_CASE("The host replicator's tick with a level's streams", "[.][perf]")
{
	Star star;
	star.join(star.client(0));
	star.join(star.client(1));
	constexpr std::size_t standing = 60;
	constexpr std::size_t moving = 4;
	std::vector<wire::StateEntry>& entries = star.host.recorder.to_write;
	for (std::size_t i = 0; i < standing + moving; ++i)
	{
		entries.push_back({ placed_id(L"/Game/Levels/Bench.Bench:PersistentLevel.Enemy_" + std::to_wstring(i)),
			Recorder::stream, 0, std::vector<std::byte>(i < standing ? 36 : 44, std::byte{ 1 }) });
	}

	constexpr int ticks = 2'000;
	std::chrono::steady_clock::duration time{};
	for (int tick = 1; tick <= ticks; ++tick)
	{
		for (std::size_t i = standing; i < entries.size(); ++i)
		{
			entries[i].bytes[0] = static_cast<std::byte>(tick);
		}
		const auto now = static_cast<std::uint64_t>(tick) * 16'000;
		const auto start = std::chrono::steady_clock::now();
		star.host.replicator.tick(now, now);
		time += std::chrono::steady_clock::now() - start;
		for (int client = 0; client < 2; ++client)
		{
			star.client(client).replicator.tick(now, now);
		}
		star.deliver();
	}
	CHECK(star.client(0).recorder.states.size() >= standing + moving * ticks);
	std::printf("replicator: %.1f us a host tick (%zu streams, %zu changing, 2 clients)\n",
		static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(time).count()) / ticks / 1000.0,
		entries.size(), moving);
}
