// The shared roster over an in-memory host and clients.
#include "replication_harness.hpp"

#include "roster.hpp"
#include "roster_state.hpp"

#include <e33/net/serialize.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <limits>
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

using Names = std::vector<std::string>;

// The GameInstance's roster and the characters manager's writers. Each runs through the hooks, as in the game, the
// writers it calls inside its own call: the subsystem hears the writes its own applies cause.
class FakeRoster final : public RosterGame
{
public:
	CharacterRoster roster;
	std::map<std::string, std::vector<std::byte>> states; // the state each member joined from
	std::set<std::string> refused; // the manager cannot spawn these
	bool manager = true;
	int writes = 0; // the writers' calls the subsystem made
	RosterState* subsystem = nullptr;

	std::optional<CharacterRoster> read() override
	{
		return roster;
	}
	bool ready() override
	{
		return manager;
	}
	bool write(const RosterWrite& write) override
	{
		++writes;
		switch (write.kind)
		{
			case RosterKind::member:
				if (write.in)
				{
					join(write.name, write.state);
				}
				else
				{
					leave(write.name);
				}
				break;
			case RosterKind::party:
				set_party(write.names);
				break;
			case RosterKind::exclusion:
				exclude(write.in ? Names{ write.name } : Names{}, write.in ? Names{} : Names{ write.name });
				break;
			case RosterKind::health:
				set_hp(write.name, write.hp);
				break;
			case RosterKind::companions:
				span(
					[&]
					{
						roster.companions = write.names;
					});
				break;
		}
		return true;
	}

	// A writer's call: the hooks around what it does
	void span(const std::function<void()>& body, RosterState::Writer writer = RosterState::Writer::other)
	{
		subsystem->writer_started(writer);
		body();
		subsystem->writer_ended();
	}
	// AddNewCharacterToCollection: InitCharacterData from the state
	void join(const std::string& name, const std::vector<std::byte>& state)
	{
		subsystem->writer_started();
		subsystem->member_joining(name, state);
		if (!refused.contains(name) && member(name) == nullptr)
		{
			roster.members.push_back({ name, false, 1000 });
			states[name] = state;
		}
		subsystem->writer_ended();
	}
	// RemoveCharacterFromCollection: RemoveCharacterFromParty inside it
	void leave(const std::string& name)
	{
		span(
			[&]
			{
				std::erase_if(roster.members,
					[&](const CharacterRoster::Member& member)
					{
						return same_character(member.name, name);
					});
				if (contains_character(roster.party, name))
				{
					remove_from_party(name);
				}
			});
	}
	// RemoveCharacterFromParty: outermost, the team page's
	void remove_from_party(const std::string& name)
	{
		span(
			[&]
			{
				std::erase_if(roster.party,
					[&](const std::string& in)
					{
						return same_character(in, name);
					});
			},
			RosterState::Writer::party_removal);
	}
	// GI.SetBattleParty, or a dialogue's RestoreBattleParty
	void set_party(const Names& names)
	{
		span(
			[&]
			{
				roster.party = names;
			});
	}
	// SetCharacterExclusions: SetParty with the members not excluded inside it
	void exclude(const Names& out, const Names& in)
	{
		span(
			[&]
			{
				for (const std::string& name : out)
				{
					member(name)->excluded = true;
				}
				for (const std::string& name : in)
				{
					member(name)->excluded = false;
				}
				Names party;
				for (const std::string& name : roster.party)
				{
					if (!member(name)->excluded)
					{
						party.push_back(name);
					}
				}
				set_party(party);
			});
	}
	// SetCharacterHP
	void set_hp(const std::string& name, double hp)
	{
		span(
			[&]
			{
				member(name)->hp = hp;
			});
	}

	CharacterRoster::Member* member(const std::string& name)
	{
		const auto found = std::ranges::find_if(roster.members,
			[&](const CharacterRoster::Member& member)
			{
				return same_character(member.name, name);
			});
		return found != roster.members.end() ? &*found : nullptr;
	}
};

CharacterRoster start()
{
	return { { { "Gustave", false, 1200 }, { "Maelle", false, 900 }, { "Lune", false, 800 }, { "Sciel", false, 950 } },
		{ "Gustave", "Maelle", "Lune" }, {} };
}

struct RosterPeer
{
	explicit RosterPeer(Peer& peer)
		: roster(
			  peer.replicator, game,
			  [this]
			  {
				  return in_battle;
			  },
			  [this]
			  {
				  return in_copy;
			  },
			  [this]
			  {
				  ++distributions;
			  })
	{
		game.subsystem = &roster;
		game.roster = start();
		peer.replicator.add(roster);
	}
	bool in_battle = false;
	bool in_copy = false; // another machine's cinematic plays here
	int distributions = 0;
	FakeRoster game;
	RosterState roster;
};

struct RosterStar
{
	RosterStar()
	{
		star.join(star.client(0));
		star.join(star.client(1));
	}
	std::array<RosterPeer*, 3> all()
	{
		return { &host, &first, &second };
	}
	Star star;
	RosterPeer host{ star.host };
	RosterPeer first{ star.client(0) };
	RosterPeer second{ star.client(1) };
};

std::uint64_t events_out(Peer& host)
{
	for (const auto& row : host.replicator.view().subsystems)
	{
		if (row.name == "roster")
		{
			return row.events_out;
		}
	}
	return 0;
}

const std::vector<std::byte> monoco_state = bytes_of({ 0x4D, 0x6F, 0, 7, 0xFF });

} // namespace

TEST_CASE("each kind of roster change the host's game makes reaches every client once", "[game][roster]")
{
	RosterStar roster;
	FakeRoster& host = roster.host.game;
	host.join("Monoco", monoco_state);
	host.set_party({ "Gustave", "Monoco", "Lune" });
	host.exclude({ "Maelle" }, {});
	host.set_hp("Lune", 640.5);
	host.span(
		[&]
		{
			host.roster.companions = { "Esquie" };
		});
	host.leave("Sciel");
	roster.star.deliver();

	const std::vector<RosterWrite> made{ member_joined("Monoco", monoco_state),
		party_write({ "Gustave", "Monoco", "Lune" }), exclusion_write("Maelle", true), health_write("Lune", 640.5),
		companions_write({ "Esquie" }), member_left("Sciel") };
	CHECK(roster.host.roster.view().sent == made.size());
	for (RosterPeer* client : { &roster.first, &roster.second })
	{
		CHECK(client->game.roster == host.roster);
		CHECK(client->game.states.at("Monoco") == monoco_state);
		CHECK(client->game.writes == static_cast<int>(made.size()));
		const RosterState::View view = client->roster.view();
		CHECK(view.applied == made.size());
		CHECK(view.sent == 0); // applying them sent nothing back
		CHECK(view.malformed == 0);
		// Each came through the codec as it was made, newest first, a joined member's state left out of its line
		REQUIRE(view.changes.size() == made.size());
		for (std::size_t i = 0; i < made.size(); ++i)
		{
			const RosterState::Record& record = view.changes[made.size() - 1 - i];
			RosterWrite line = made[i];
			line.state.clear();
			CHECK(record.change == line);
			CHECK(record.origin == net::host_player);
			CHECK(record.state == RosterState::State::applied);
		}
	}
}

TEST_CASE("a client's roster change reaches the host and the other client, and is not applied twice at its origin",
	"[game][roster]")
{
	RosterStar roster;
	// The other client's pool spells them otherwise: names compare without case
	roster.second.game.roster.party = { "lune", "GUSTAVE" };
	roster.first.game.set_party({ "Lune", "Gustave" });
	roster.star.deliver();
	CHECK(roster.host.game.roster.party == Names{ "Lune", "Gustave" });
	CHECK(roster.host.game.writes == 1);
	CHECK(roster.host.roster.view().changes[0].origin == 1);
	CHECK(roster.host.roster.view().sent == 0);
	CHECK(roster.second.game.writes == 0);
	CHECK(roster.second.roster.view().equal == 1);
	// Its echo was equal here
	CHECK(roster.first.game.writes == 0);
	CHECK(roster.first.roster.view().equal == 1);
	CHECK(roster.first.roster.view().sent == 1);

	roster.first.game.join("Verso", bytes_of({ 1 }));
	roster.star.deliver();
	for (RosterPeer* peer : roster.all())
	{
		CHECK(peer->game.member("Verso") != nullptr);
	}
	CHECK(roster.second.game.states.at("Verso") == bytes_of({ 1 }));
}

TEST_CASE("a span's entries go in order, the writers nested in it send nothing of their own, and a span that changed "
		  "nothing sends nothing",
	"[game][roster]")
{
	RosterStar roster;
	roster.host.game.leave("Maelle");
	roster.host.game.set_party({ "Gustave", "Lune" });
	roster.host.game.set_hp("Gustave", 1200);
	roster.star.deliver();
	const RosterState::View host = roster.host.roster.view();
	REQUIRE(host.sent == 2);
	CHECK(host.changes[1].change == member_left("Maelle"));
	CHECK(host.changes[0].change == party_write({ "Gustave", "Lune" }));
	for (RosterPeer* client : { &roster.first, &roster.second })
	{
		CHECK(client->game.roster == roster.host.game.roster);
		// The removal edited the party here too
		const RosterState::View view = client->roster.view();
		CHECK(view.applied == 1);
		CHECK(view.equal == 1);
		CHECK(client->game.writes == 1);
	}
}

TEST_CASE("a span brings characters back before it excludes others, and a dialogue's restore is a span like any other",
	"[game][roster]")
{
	RosterStar roster;
	for (RosterPeer* peer : roster.all())
	{
		peer->game.member("Sciel")->excluded = true;
	}
	roster.host.game.exclude({ "Lune" }, { "Sciel" });
	roster.star.deliver();
	const RosterState::View host = roster.host.roster.view();
	REQUIRE(host.sent == 3);
	CHECK(host.changes[2].change == exclusion_write("Sciel", false));
	CHECK(host.changes[1].change == exclusion_write("Lune", true));
	CHECK(host.changes[0].change == party_write({ "Gustave", "Maelle" }));

	// RestoreBattleParty writes GI.CurrentParty itself, from the party its SetBattleParty kept
	roster.host.game.span(
		[&]
		{
			roster.host.game.roster.party = { "Gustave", "Maelle", "Sciel" };
		});
	roster.star.deliver();
	for (RosterPeer* client : { &roster.first, &roster.second })
	{
		CHECK(client->game.roster == roster.host.game.roster);
		CHECK_FALSE(client->game.member("Sciel")->excluded);
		CHECK(client->game.member("Lune")->excluded);
	}
}

TEST_CASE("a roster write inside the subsystem's apply, a heal or a shared battle is not sent", "[game][roster]")
{
	RosterStar roster;
	roster.host.roster.heal_started();
	roster.host.game.set_hp("Gustave", 1500);
	roster.host.roster.heal_ended();
	roster.host.in_battle = true;
	roster.host.game.set_hp("Maelle", 10);
	roster.host.in_battle = false;
	roster.host.game.set_hp("Lune", 700);
	roster.star.deliver();
	REQUIRE(roster.host.roster.view().sent == 1);
	for (RosterPeer* client : { &roster.first, &roster.second })
	{
		CHECK(client->game.member("Gustave")->hp == 1200);
		CHECK(client->game.member("Maelle")->hp == 900);
		CHECK(client->game.member("Lune")->hp == 700);
		CHECK(client->roster.view().sent == 0);
	}

	// Outside a session the game is its own
	Wires wires;
	Peer alone(wires, net::host_player);
	RosterPeer own(alone);
	own.game.set_party({ "Maelle" });
	CHECK(wires.packets.empty());
	CHECK(own.roster.view().sent == 0);
	CHECK(own.distributions == 0);
}

TEST_CASE(
	"a roster write while another machine's cinematic plays here is not sent; the origin's applies", "[game][roster]")
{
	RosterStar roster;
	roster.host.in_copy = true;
	roster.host.game.set_party({ "Gustave", "Sciel" });
	roster.first.in_copy = true;
	roster.first.game.set_hp("Lune", 10);
	roster.star.deliver();
	CHECK(roster.host.roster.view().sent == 0);
	CHECK(roster.first.roster.view().sent == 0);
	CHECK(roster.host.distributions == 0);
	CHECK(roster.second.game.roster.party == std::vector<std::string>{ "Gustave", "Maelle", "Lune" });
	CHECK(roster.second.game.member("Lune")->hp == 800);

	// The origin's change is applied in the copy; the copy over, its changes go again
	roster.second.game.set_hp("Maelle", 500);
	roster.star.deliver();
	CHECK(roster.first.game.member("Maelle")->hp == 500);
	roster.first.in_copy = false;
	roster.first.game.set_hp("Lune", 20);
	roster.star.deliver();
	CHECK(roster.second.game.member("Lune")->hp == 20);
}

TEST_CASE("a change for the characters manager waits for one, in order, the party behind it", "[game][roster]")
{
	RosterStar roster;
	RosterPeer& first = roster.first;
	first.game.manager = false;
	roster.host.game.join("Monoco", monoco_state);
	roster.host.game.set_party({ "Monoco", "Gustave" });
	roster.star.deliver();
	CHECK(first.roster.view().held == 2);
	CHECK(first.roster.holds()); // progression calls wait behind them
	CHECK(first.game.member("Monoco") == nullptr);
	CHECK(first.game.roster.party == start().party);
	REQUIRE(first.roster.view().changes.size() == 2);
	CHECK(first.roster.view().changes[0].state == RosterState::State::held);
	CHECK(roster.second.roster.view().applied == 2);

	first.roster.tick();
	CHECK(first.roster.view().held == 2);
	first.game.manager = true;
	first.roster.tick();
	CHECK(first.game.roster == roster.host.game.roster);
	const RosterState::View view = first.roster.view();
	CHECK(view.held == 0);
	CHECK_FALSE(first.roster.holds());
	CHECK(view.applied == 2);
	// Their held lines took what became of them
	REQUIRE(view.changes.size() == 2);
	CHECK(view.changes[1].change == member_joined("Monoco", {}));
	CHECK(view.changes[1].state == RosterState::State::applied);
	CHECK(view.changes[0].state == RosterState::State::applied);

	// With nothing held, the party and the companions are the GameInstance's and go at once
	first.game.manager = false;
	roster.host.game.set_party({ "Gustave" });
	roster.star.deliver();
	CHECK(first.game.roster.party == Names{ "Gustave" });
	CHECK(first.roster.view().held == 0);

	// Starting over from a snapshot drops what is held: the snapshot has it
	roster.host.game.set_hp("Gustave", 77);
	roster.star.deliver();
	CHECK(first.roster.view().held == 1);
	CHECK(first.roster.holds());
	first.roster.reset();
	CHECK(first.roster.view().held == 0);
	CHECK_FALSE(first.roster.holds());
	CHECK(first.roster.view().dropped == 1);
	CHECK(first.roster.view().changes[0].state == RosterState::State::dropped);
	first.game.manager = true;
	first.roster.tick();
	CHECK(first.game.member("Gustave")->hp == 1200);
}

TEST_CASE("under a race the host's last party wins everywhere, the client applying its echo", "[game][roster]")
{
	RosterStar roster;
	roster.host.game.set_party({ "Gustave", "Lune" });
	roster.first.game.set_party({ "Maelle", "Lune" });
	roster.star.deliver();
	for (RosterPeer* peer : roster.all())
	{
		CHECK(peer->game.roster.party == Names{ "Maelle", "Lune" });
	}
	// The client took the host's party, then its own back
	CHECK(roster.first.game.writes == 2);
	CHECK(roster.second.game.writes == 2);
}

TEST_CASE("a member the manager cannot add is counted failed, and the host does not send it on", "[game][roster]")
{
	RosterStar roster;
	roster.host.game.refused.insert("Verso");
	const std::uint64_t emitted = events_out(roster.star.host);
	roster.first.game.join("Verso", bytes_of({ 2 }));
	roster.star.deliver();
	CHECK(roster.host.roster.view().failed == 1);
	CHECK(roster.host.roster.view().changes[0].state == RosterState::State::failed);
	CHECK(events_out(roster.star.host) == emitted);
	CHECK(roster.second.game.member("Verso") == nullptr);
	CHECK(roster.second.roster.view().changes.empty());

	// On a client
	roster.second.game.refused.insert("Monoco");
	roster.host.game.join("Monoco", monoco_state);
	roster.star.deliver();
	CHECK(roster.second.roster.view().failed == 1);
	CHECK(roster.first.roster.view().applied == 1);
}

TEST_CASE("the host shares the party out after a change of the members, the party or an exclusion, never a client",
	"[game][roster]")
{
	RosterStar roster;
	RosterPeer& host = roster.host;
	host.game.set_hp("Gustave", 100);
	host.game.span(
		[&]
		{
			host.game.roster.companions = { "Esquie" };
		});
	CHECK(host.distributions == 0);
	host.game.set_party({ "Gustave" });
	CHECK(host.distributions == 1);
	host.game.join("Monoco", monoco_state);
	host.game.exclude({ "Sciel" }, {});
	CHECK(host.distributions == 3);
	roster.star.deliver();

	// A client's change, applied on the host
	roster.first.game.set_party({ "Monoco", "Lune" });
	roster.first.game.set_hp("Lune", 5);
	roster.star.deliver();
	CHECK(host.distributions == 4);
	// One the host has already
	roster.second.game.roster.party = { "Gustave" };
	roster.second.game.set_party({ "Monoco", "Lune" });
	roster.star.deliver();
	CHECK(host.distributions == 4);
	CHECK(roster.first.distributions == 0);
	CHECK(roster.second.distributions == 0);
}

TEST_CASE(
	"the host refuses a client's team page taking a member out of the party and puts its party back", "[game][roster]")
{
	RosterStar roster;
	const Names party{ "Gustave", "Maelle", "Lune" };
	// A client whose toggle hook is missing: its game took Lune out
	roster.first.game.remove_from_party("Lune");
	CHECK(roster.first.roster.view().sent == 1);
	roster.star.deliver();
	CHECK(roster.host.game.roster.party == party);
	CHECK(roster.host.game.writes == 0);
	CHECK(roster.host.distributions == 0);
	const RosterState::View host = roster.host.roster.view();
	CHECK(host.refused == 1);
	CHECK(host.applied == 0);
	REQUIRE(host.changes.size() == 1);
	CHECK(host.changes[0].change == party_write({ "Gustave", "Maelle" }));
	CHECK(host.changes[0].origin == 1);
	CHECK(host.changes[0].state == RosterState::State::refused);
	// The host's party went back to that client alone
	CHECK(roster.first.game.roster.party == party);
	CHECK(roster.first.roster.view().applied == 1);
	CHECK(roster.second.game.writes == 0);
	CHECK(roster.second.roster.view().changes.empty());

	// The host's own team page takes any member out
	roster.host.game.remove_from_party("Maelle");
	// A client's removal of one already gone on the host takes none out of the host's party: a write, equal there
	roster.first.game.remove_from_party("Maelle");
	roster.star.deliver();
	for (RosterPeer* peer : roster.all())
	{
		CHECK(peer->game.roster.party == Names{ "Gustave", "Lune" });
	}
	CHECK(roster.host.roster.view().refused == 1);
	CHECK(roster.host.roster.view().equal == 1);
	CHECK(roster.second.roster.view().applied == 1);
	CHECK(roster.host.distributions == 1);

	// A removal from the collection is the story's: its nested party removal is part of a write
	roster.first.game.leave("Lune");
	roster.star.deliver();
	for (RosterPeer* peer : roster.all())
	{
		CHECK(peer->game.member("Lune") == nullptr);
		CHECK(peer->game.roster.party == Names{ "Gustave" });
	}
	CHECK(roster.host.roster.view().refused == 1);
}

TEST_CASE(
	"the team page's toggle takes out a member of a party of two or more with another member alive", "[game][roster]")
{
	CharacterRoster roster;
	roster.members
		= { { "Gustave", false, 100 }, { "Maelle", false, 0 }, { "Lune", false, 50 }, { "Sciel", false, 80 } };
	roster.party = { "Gustave", "Maelle", "Lune" };
	CHECK(toggle_takes_out(roster, "gustave"));
	CHECK(toggle_takes_out(roster, "Maelle"));
	CHECK_FALSE(toggle_takes_out(roster, "Sciel")); // an add
	// The game refuses it itself: no other member alive, or the last one
	roster.members[2].hp = 0;
	CHECK_FALSE(toggle_takes_out(roster, "Gustave"));
	CHECK(toggle_takes_out(roster, "Lune"));
	roster.party = { "Gustave" };
	CHECK_FALSE(toggle_takes_out(roster, "Gustave"));
}

TEST_CASE("a malformed roster request or event is dropped", "[game][roster]")
{
	RosterStar roster;
	Peer& client = roster.star.client(0);
	const auto health = [](double hp)
	{
		std::vector<std::byte> out;
		net::Writer writer(out);
		writer.u8(4);
		writer.string("Lune", 64);
		writer.f64(hp);
		return out;
	};
	std::vector<std::byte> crowded = bytes_of({ 2, 17 });
	for (int i = 0; i < 17; ++i)
	{
		const std::vector<std::byte> name = bytes_of({ 1, 'A' + i });
		crowded.insert(crowded.end(), name.begin(), name.end());
	}
	const std::vector<std::vector<std::byte>> malformed{
		bytes_of({ 0 }), // no such kind
		bytes_of({ 6, 0 }),
		bytes_of({ 1, 1, 'M', 2 }), // a bool of 2
		bytes_of({ 1, 0, 0 }), // an empty name
		bytes_of({ 1, 1, 'M', 1, 0 }), // joined with an empty state
		bytes_of({ 1, 1, 'M', 1, 4, 1 }), // a state cut short
		crowded, // 17 names
		bytes_of({ 2, 1, 0 }), // an empty name in the party
		bytes_of({ 3, 1, 'M', 2 }),
		health(-1),
		health(std::numeric_limits<double>::quiet_NaN()),
		health(std::numeric_limits<double>::infinity()),
		bytes_of({ 5, 0, 0 }), // bytes left over
		bytes_of({}),
	};
	for (const std::vector<std::byte>& payload : malformed)
	{
		CHECK(client.replicator.request(roster.first.roster, 1, payload));
	}
	CHECK(client.replicator.request(roster.first.roster, 3, bytes_of({ 5, 0 }))); // no such type
	CHECK(client.replicator.request(roster.first.roster, 2, bytes_of({ 5, 0 }))); // a removal of no party
	roster.star.deliver();
	CHECK(roster.host.roster.view().malformed == malformed.size() + 2);
	CHECK(roster.host.roster.view().changes.empty());
	CHECK(events_out(roster.star.host) == 0);

	roster.star.host.replicator.emit(roster.host.roster, 1, bytes_of({ 3, 0, 1 }));
	roster.star.host.replicator.emit(roster.host.roster, 2, bytes_of({ 2, 0 })); // a removal is a client's request
	roster.star.deliver();
	CHECK(roster.first.roster.view().malformed == 2);
	CHECK(roster.second.roster.view().malformed == 2);

	// No HP is a valid one, and an empty party or companions list
	CHECK(client.replicator.request(roster.first.roster, 1, health(0)));
	CHECK(client.replicator.request(roster.first.roster, 1, bytes_of({ 5, 0 })));
	roster.star.deliver();
	CHECK(roster.host.game.member("Lune")->hp == 0);
	CHECK(roster.host.roster.view().equal == 1);
}

TEST_CASE("a roster change that cannot go whole is not sent", "[game][roster]")
{
	RosterStar roster;
	RosterPeer& host = roster.host;
	Names crowded;
	for (int i = 0; i < 17; ++i)
	{
		crowded.push_back("Member" + std::to_string(i));
	}
	host.game.set_party(crowded);
	host.game.set_hp("Lune", -1);
	host.game.join(std::string(max_character_name + 1, 'V'), bytes_of({ 1 }));
	host.game.join("Verso", std::vector<std::byte>(max_roster_state + 1));
	// A member that joined with no state read from its call
	host.game.span(
		[&]
		{
			host.game.roster.members.push_back({ "Esquie", false, 1 });
		});
	host.game.join("Noco", bytes_of({ 3 }));
	roster.star.deliver();
	CHECK(host.roster.view().sent == 1);
	CHECK(roster.first.game.member("Noco") != nullptr);
	CHECK(roster.first.game.member("Esquie") == nullptr);
	CHECK(roster.first.roster.view().applied == 1);
}

TEST_CASE("a roster change reads as the logs and the dev window show it", "[game][roster]")
{
	CHECK(describe(member_joined("Maelle", bytes_of({ 1 }))) == "Maelle joined");
	CHECK(describe(member_left("Sciel")) == "Sciel left");
	CHECK(describe(party_write({ "Gustave", "Maelle" })) == "party = Gustave, Maelle");
	CHECK(describe(party_write({})) == "party = none");
	CHECK(describe(exclusion_write("Monoco", true)) == "Monoco excluded");
	CHECK(describe(exclusion_write("Monoco", false)) == "Monoco back");
	CHECK(describe(health_write("Gustave", 1234.5)) == "Gustave HP 1234.5");
	CHECK(describe(companions_write({ "Esquie" })) == "external companions = Esquie");
	CHECK(value_text(health_write("Lune", 0)) == "0");
	CHECK(to_string(RosterKind::companions) == "external companions");
	CHECK(to_string(RosterState::State::held) == "held");
	CHECK(to_string(RosterState::State::refused) == "refused");
}
