// The shared story state over an in-memory host and clients.
#include "replication_harness.hpp"

#include "story_state.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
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

using Key = std::pair<StoryKind, std::string>;

Key key_of(const StoryKey& key)
{
	return { key.kind, key_text(key) };
}

Guid guid(std::uint8_t seed)
{
	Guid out{};
	for (std::size_t i = 0; i < out.size(); ++i)
	{
		out[i] = static_cast<std::byte>(seed + i);
	}
	return out;
}

StoryWrite quest(const std::string& name, std::int32_t status)
{
	return { quest_key(name), status };
}

// The GameInstance's story containers. Its writers go through the hooks, as in the game: the subsystem hears the
// writes its own applies cause.
class FakeStory final : public StoryGame
{
public:
	std::map<Key, std::int32_t> entries;
	std::set<Key> refused; // a writer leaves these as they are: a quest its table lacks
	std::map<Key, StoryWrite> inner; // a writer that calls another inside its call, before its own write
	bool dispatching = true;
	bool owner = true;
	int writes = 0; // the writers' calls the subsystem made
	StoryState* story = nullptr;

	std::optional<std::int32_t> entry(const StoryKey& key) override
	{
		if (!owner)
		{
			return std::nullopt;
		}
		if (const auto found = entries.find(key_of(key)); found != entries.end())
		{
			return found->second;
		}
		// A capacity not in its list, and free aim's level, always read
		if (key.kind == StoryKind::exploration_capacity || key.kind == StoryKind::world_map_capacity
			|| key.kind == StoryKind::free_aim_damage)
		{
			return 0;
		}
		return std::nullopt;
	}
	bool write(const StoryWrite& write) override
	{
		if (!owner)
		{
			return false;
		}
		++writes;
		play({ write });
		return true;
	}

	// The game itself: a writer's call with its entries (UnlockWorldMapCapacities takes several)
	void play(const std::vector<StoryWrite>& writes)
	{
		std::vector<StoryKey> keys;
		for (const StoryWrite& write : writes)
		{
			keys.push_back(write.key);
		}
		story->writer_started(keys, dispatching);
		for (const StoryWrite& write : writes)
		{
			if (const auto call = inner.find(key_of(write.key)); call != inner.end())
			{
				play({ call->second });
			}
			store(write);
		}
		story->writer_ended();
	}
	void play(const StoryWrite& write)
	{
		play(std::vector{ write });
	}

private:
	void store(const StoryWrite& write)
	{
		const Key key = key_of(write.key);
		if (refused.contains(key))
		{
			return;
		}
		if (write.key.kind == StoryKind::free_aim_damage)
		{
			std::int32_t& level = entries[key];
			level = std::max(level, write.value);
		}
		else if (write.key.kind == StoryKind::exploration_capacity && write.value == 0)
		{
			entries.erase(key);
		}
		else
		{
			entries[key] = write.value;
		}
	}
};

struct StoryPeer
{
	explicit StoryPeer(Peer& peer)
		: story(
			  peer.replicator, game,
			  [this]
			  {
				  return in_battle;
			  },
			  [this]
			  {
				  return in_copy;
			  })
	{
		game.story = &story;
		peer.replicator.add(story);
	}
	bool in_battle = false;
	bool in_copy = false; // another machine's cinematic plays here
	FakeStory game;
	StoryState story;
};

struct StoryStar
{
	StoryStar()
	{
		star.join(star.client(0));
		star.join(star.client(1));
	}
	std::array<StoryPeer*, 3> all()
	{
		return { &host, &first, &second };
	}
	Star star;
	StoryPeer host{ star.host };
	StoryPeer first{ star.client(0) };
	StoryPeer second{ star.client(1) };
};

std::uint64_t events_out(Peer& host)
{
	for (const auto& row : host.replicator.view().subsystems)
	{
		if (row.name == "story")
		{
			return row.events_out;
		}
	}
	return 0;
}

std::optional<std::int32_t> at(StoryPeer& peer, const StoryKey& key)
{
	return peer.game.entry(key);
}

// One write of each kind
const std::vector<StoryWrite> every_kind{
	quest("Main_Act1", 2),
	{ objective_key("Main_Act1", "ReachLumiere"), 3 },
	{ dialogue_key(guid(7)), 2 },
	{ cinematic_key("Cine_Prologue"), 1 },
	{ tutorial_key("Tuto_Parry"), 1 },
	{ relationship_key(3), 4 },
	{ exploration_capacity_key(1), 1 },
	{ world_map_capacity_key(3), 1 },
	{ free_aim_damage_key(), 2 },
};

} // namespace

TEST_CASE("each kind of story write the host's game makes reaches every client once", "[game][story]")
{
	StoryStar story;
	for (const StoryWrite& write : every_kind)
	{
		story.host.game.play(write);
	}
	story.star.deliver();
	CHECK(story.host.story.view().sent == every_kind.size());
	for (StoryPeer* client : { &story.first, &story.second })
	{
		for (const StoryWrite& write : every_kind)
		{
			CHECK(at(*client, write.key) == write.value);
		}
		CHECK(client->game.writes == static_cast<int>(every_kind.size()));
		const StoryState::View view = client->story.view();
		CHECK(view.applied == every_kind.size());
		CHECK(view.sent == 0); // applying them sent nothing back
		CHECK(view.malformed == 0);
		// Each came through the codec as it was made, newest first
		REQUIRE(view.changes.size() == every_kind.size());
		for (std::size_t i = 0; i < every_kind.size(); ++i)
		{
			const StoryState::Record& record = view.changes[every_kind.size() - 1 - i];
			CHECK(record.change == every_kind[i]);
			CHECK(record.origin == net::host_player);
			CHECK(record.state == StoryState::State::applied);
		}
	}
}

TEST_CASE("a client's story write reaches the host and the other client, and is not applied twice at its origin",
	"[game][story]")
{
	StoryStar story;
	const StoryWrite objective{ objective_key("Side_Gestral", "FindBall"), 2 };
	story.first.game.play(objective);
	story.star.deliver();
	CHECK(at(story.host, objective.key) == 2);
	CHECK(at(story.second, objective.key) == 2);
	CHECK(story.host.game.writes == 1);
	CHECK(story.second.game.writes == 1);
	// Its echo was equal here
	CHECK(story.first.game.writes == 0);
	CHECK(story.first.story.view().equal == 1);
	CHECK(story.first.story.view().sent == 1);
	CHECK(story.host.story.view().changes[0].origin == 1);
	CHECK(story.second.story.view().changes[0].origin == 1);
	CHECK(story.host.story.view().sent == 0);
}

TEST_CASE(
	"a story write the host makes while a client loads its join snapshot reaches it after the cut", "[game][story]")
{
	Star star(1);
	StoryPeer host(star.host);
	StoryPeer client(star.client(0));
	star.client(0).replicator.hold();
	star.deliver();

	host.game.play(quest("Before", 2));
	const SnapshotCut cut = star.host.replicator.cut();
	client.game.entries = host.game.entries;
	host.game.play(quest("After", 3));
	star.deliver();
	star.client(0).replicator.cut_received(cut);
	star.deliver();
	star.client(0).replicator.in_game();

	CHECK(at(client, quest("Before", 0).key) == 2);
	CHECK(at(client, quest("After", 0).key) == 3);
	REQUIRE(client.story.view().changes.size() == 1);
	CHECK(client.story.view().changes[0].change == quest("After", 3));
}

TEST_CASE("only a story change is sent, and the host does not send on what it holds", "[game][story]")
{
	StoryStar story;
	// A quest set to the status it has
	story.host.game.entries[key_of(quest_key("Main_Act1"))] = 2;
	story.host.game.play(quest("Main_Act1", 2));
	// A world map capacity array with one new member
	story.host.game.entries[key_of(world_map_capacity_key(1))] = 1;
	story.host.game.play(
		std::vector{ StoryWrite{ world_map_capacity_key(1), 1 }, StoryWrite{ world_map_capacity_key(3), 1 } });
	// A lower free aim damage level
	story.host.game.entries[key_of(free_aim_damage_key())] = 3;
	story.host.game.play(StoryWrite{ free_aim_damage_key(), 2 });
	story.star.deliver();
	REQUIRE(story.host.story.view().sent == 1);
	CHECK(story.host.story.view().changes[0].change == StoryWrite{ world_map_capacity_key(3), 1 });
	CHECK(story.first.story.view().applied == 1);

	// A request equal on the host is counted and not emitted
	const std::uint64_t emitted = events_out(story.star.host);
	story.host.game.entries[key_of(tutorial_key("Tuto_Dodge"))] = 1;
	story.first.game.play(StoryWrite{ tutorial_key("Tuto_Dodge"), 1 });
	story.star.deliver();
	CHECK(story.host.story.view().equal == 1);
	CHECK(story.host.game.writes == 0);
	CHECK(events_out(story.star.host) == emitted);
	CHECK_FALSE(at(story.second, tutorial_key("Tuto_Dodge")));

	// A lower free aim damage level from another machine is equal
	story.second.game.entries[key_of(free_aim_damage_key())] = 6;
	story.first.game.play(StoryWrite{ free_aim_damage_key(), 5 });
	story.star.deliver();
	CHECK(at(story.host, free_aim_damage_key()) == 5);
	CHECK(at(story.second, free_aim_damage_key()) == 6);
	CHECK(story.second.story.view().equal == 1);
	CHECK(story.second.game.writes == 1);
}

TEST_CASE("a load's writes, an apply's and a shared battle's are not sent, but a battle's tutorials", "[game][story]")
{
	StoryStar story;
	// The owner not dispatching: a save's load
	story.host.game.dispatching = false;
	story.host.game.play(quest("Main_Act1", 2));
	story.host.game.dispatching = true;
	CHECK(story.host.story.view().sent == 0);

	// In a shared battle, every machine in it writes for itself
	story.host.in_battle = true;
	story.host.game.play(StoryWrite{ cinematic_key("Cine_Boss"), 1 });
	story.host.game.play(StoryWrite{ tutorial_key("Tuto_Stun"), 1 });
	story.host.in_battle = false;
	story.star.deliver();
	REQUIRE(story.host.story.view().sent == 1);
	CHECK(story.host.story.view().changes[0].change == StoryWrite{ tutorial_key("Tuto_Stun"), 1 });
	for (StoryPeer* client : { &story.first, &story.second })
	{
		CHECK(at(*client, tutorial_key("Tuto_Stun")) == 1);
		CHECK_FALSE(at(*client, cinematic_key("Cine_Boss")));
		CHECK_FALSE(at(*client, quest("Main_Act1", 0).key));
		// What applying it wrote here was not sent back
		CHECK(client->story.view().sent == 0);
	}
}

TEST_CASE("nothing of the story is sent while another machine's cinematic plays here, a tutorial neither; the "
		  "origin's applies",
	"[game][story]")
{
	StoryStar story;
	story.first.in_copy = true;
	story.first.game.play(StoryWrite{ cinematic_key("Cine_Lune"), 1 });
	story.first.game.play(StoryWrite{ tutorial_key("Tuto_Stun"), 1 });
	story.star.deliver();
	CHECK(story.first.story.view().sent == 0);
	CHECK_FALSE(at(story.host, cinematic_key("Cine_Lune")));
	CHECK_FALSE(at(story.second, tutorial_key("Tuto_Stun")));

	// The origin's write is applied in the copy; the copy over, its writes go again
	story.host.game.play(quest("Main_Act1", 2));
	story.star.deliver();
	CHECK(at(story.first, quest("Main_Act1", 0).key) == 2);
	story.first.in_copy = false;
	story.first.game.play(quest("Main_Act1", 3));
	story.star.deliver();
	CHECK(at(story.second, quest("Main_Act1", 0).key) == 3);
}

TEST_CASE("nested story writers are sent each, the inner first, and the outer's inner call is equal on arrival",
	"[game][story]")
{
	StoryStar story;
	const StoryWrite objective{ objective_key("Rel_Sciel", "Level3"), 3 };
	const StoryWrite level{ relationship_key(5), 3 };
	for (StoryPeer* peer : story.all())
	{
		peer->game.inner[key_of(level.key)] = objective;
	}
	story.host.game.play(level);
	story.star.deliver();
	const StoryState::View host = story.host.story.view();
	REQUIRE(host.sent == 2);
	CHECK(host.changes[1].change == objective);
	CHECK(host.changes[0].change == level);
	for (StoryPeer* client : { &story.first, &story.second })
	{
		CHECK(at(*client, objective.key) == 3);
		CHECK(at(*client, level.key) == 3);
		const StoryState::View view = client->story.view();
		CHECK(view.applied == 2);
		CHECK(view.sent == 0);
		REQUIRE(view.changes.size() == 2);
		CHECK(view.changes[1].change == objective);
	}
}

TEST_CASE("under a race the host's last story write wins everywhere, the client applying its echo", "[game][story]")
{
	StoryStar story;
	story.host.game.play(quest("Main_Act2", 3));
	story.first.game.play(quest("Main_Act2", 2));
	story.star.deliver();
	for (StoryPeer* peer : story.all())
	{
		CHECK(at(*peer, quest("Main_Act2", 0).key) == 2);
	}
	// The client took the host's 3, then its own 2 back
	CHECK(story.first.game.writes == 2);
	CHECK(story.first.story.view().applied == 2);
	CHECK(story.second.game.writes == 2);
}

TEST_CASE("a story write the writer refuses is counted failed, and the host does not send it on", "[game][story]")
{
	StoryStar story;
	story.host.game.refused.insert(key_of(quest_key("Quest_OtherBuild")));
	story.first.game.play(quest("Quest_OtherBuild", 2));
	story.star.deliver();
	CHECK(story.host.story.view().failed == 1);
	CHECK(story.host.story.view().changes[0].state == StoryState::State::failed);
	CHECK_FALSE(at(story.second, quest("Quest_OtherBuild", 0).key));
	CHECK(story.second.story.view().changes.empty());

	// On a client, a refused write and one with its owner missing
	story.second.game.refused.insert(key_of(quest_key("Main_Act1")));
	story.host.game.play(quest("Main_Act1", 2));
	story.first.game.owner = false;
	story.star.deliver();
	CHECK(story.second.story.view().failed == 1);
	CHECK(story.first.story.view().failed == 1);
	CHECK(story.first.game.writes == 0);
}

TEST_CASE("a client in the host's game skips the game action after a battle; the host runs it", "[game][story]")
{
	StoryStar story;
	CHECK_FALSE(story.first.story.skip_game_action(true));
	story.first.story.post_battle_started();
	CHECK(story.first.story.skip_game_action(true));
	// Not one of the battle's: a game action its broadcasts' listeners run, as a dialogue waiting on its battle
	CHECK_FALSE(story.first.story.skip_game_action(false));
	story.first.story.post_battle_ended();
	CHECK_FALSE(story.first.story.skip_game_action(true));
	CHECK(story.first.story.view().skipped == 1);

	story.host.story.post_battle_started();
	CHECK_FALSE(story.host.story.skip_game_action(true));
	story.host.story.post_battle_ended();
	CHECK(story.host.story.view().skipped == 0);

	// Outside a session, and on a client whose host's game has not come yet, the game is its own
	Wires wires;
	Peer alone(wires, net::host_player);
	StoryPeer own(alone);
	own.story.post_battle_started();
	CHECK_FALSE(own.story.skip_game_action(true));
	Star star(1);
	StoryPeer holding(star.client(0));
	star.client(0).replicator.hold();
	holding.story.post_battle_started();
	CHECK_FALSE(holding.story.skip_game_action(true));
}

TEST_CASE("outside a session nothing of the story is sent", "[game][story]")
{
	Wires wires;
	Peer alone(wires, net::host_player);
	StoryPeer peer(alone);
	peer.game.play(quest("Main_Act1", 2));
	CHECK(wires.packets.empty());
	CHECK(peer.story.view().sent == 0);
	CHECK(at(peer, quest("Main_Act1", 0).key) == 2);
}

TEST_CASE("a malformed story request or event is dropped", "[game][story]")
{
	StoryStar story;
	Peer& client = story.star.client(0);
	// A dialogue's stage over an int32
	std::vector<std::byte> stage = bytes_of({ 3 });
	stage.resize(1 + sizeof(Guid));
	const std::vector<std::byte> over = bytes_of({ 0x80, 0x80, 0x80, 0x80, 0x10 });
	stage.insert(stage.end(), over.begin(), over.end());
	const std::vector<std::vector<std::byte>> malformed{
		bytes_of({ 0 }), // no such kind
		bytes_of({ 10, 0 }),
		bytes_of({ 1, 1, 'Q', 6 }), // a status above 5
		bytes_of({ 2, 1, 'Q', 0, 2 }), // an empty objective
		bytes_of({ 3, 1, 2, 3 }), // a GUID cut short
		stage,
		bytes_of({ 4, 0 }), // an empty name
		bytes_of({ 5, 1, 'T', 2 }), // a bool of 2
		bytes_of({ 7, 1, 2 }),
		bytes_of({ 8, 1, 1 }), // bytes left over
		bytes_of({ 9, 2, 0 }),
		bytes_of({}),
	};
	for (const std::vector<std::byte>& payload : malformed)
	{
		CHECK(client.replicator.request(story.first.story, 1, payload));
	}
	CHECK(client.replicator.request(story.first.story, 2, bytes_of({ 9, 2 }))); // no such type
	story.star.deliver();
	CHECK(story.host.story.view().malformed == malformed.size() + 1);
	CHECK(story.host.story.view().changes.empty());
	CHECK(events_out(story.star.host) == 0);

	story.star.host.replicator.emit(story.host.story, 1, bytes_of({ 1, 0, 2 }));
	story.star.deliver();
	CHECK(story.first.story.view().malformed == 1);
	CHECK(story.second.story.view().malformed == 1);

	// A level is any int32
	CHECK(client.replicator.request(story.first.story, 1, bytes_of({ 6, 2, 3 })));
	story.star.deliver();
	CHECK(at(story.host, relationship_key(2)) == -2);
}

TEST_CASE("a story write with an empty name or one over the limit is not sent", "[game][story]")
{
	StoryStar story;
	story.host.game.play(quest("", 2));
	story.host.game.play(StoryWrite{ tutorial_key(std::string(max_story_name + 1, 'T')), 1 });
	story.host.game.play(quest(std::string(max_story_name, 'Q'), 2));
	story.star.deliver();
	CHECK(story.host.story.view().sent == 1);
	CHECK(story.first.story.view().applied == 1);
}

TEST_CASE("a story change reads as the logs and the dev window show it", "[game][story]")
{
	CHECK(describe(quest("Main_Act1", 2)) == "quest Main_Act1 = Started");
	CHECK(describe(quest("Main_Act1", 9)) == "quest Main_Act1 = 9");
	CHECK(
		describe({ objective_key("Main_Act1", "ReachLumiere"), 3 }) == "objective Main_Act1.ReachLumiere = Completed");
	Guid dialogue{};
	const std::array<std::uint32_t, 4> parts{ 0x9D9E6F09, 0x4E003AE9, 0x479CC593, 0x85AB7956 };
	std::memcpy(dialogue.data(), parts.data(), dialogue.size());
	CHECK(describe({ dialogue_key(dialogue), 2 }) == "dialogue 9D9E6F09-4E003AE9-479CC593-85AB7956 = 2");
	CHECK(describe({ cinematic_key("Cine_Prologue"), 1 }) == "cinematic Cine_Prologue = played");
	CHECK(describe({ tutorial_key("Tuto_Parry"), 0 }) == "tutorial Tuto_Parry = not completed");
	CHECK(describe({ relationship_key(3), 4 }) == "relationship 3 = 4");
	CHECK(describe({ exploration_capacity_key(6), 1 }) == "exploration capacity Camp = unlocked");
	CHECK(describe({ exploration_capacity_key(7), 0 }) == "exploration capacity 7 = locked");
	CHECK(describe({ world_map_capacity_key(3), 1 }) == "world map capacity Swim = unlocked");
	CHECK(describe({ free_aim_damage_key(), 2 }) == "free aim damage = 2");
	CHECK(key_text(objective_key("Q", "O")) == "Q.O");
	CHECK(value_text(quest("Q", 0)) == "Invalid");
	CHECK(to_string(StoryKind::world_map_capacity) == "world map capacity");
	CHECK(to_string(StoryState::State::equal) == "equal");
}
