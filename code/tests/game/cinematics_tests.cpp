// A cinematic any player sets off, played on every machine in the game, over an in-memory host and two clients.
#include "replication_harness.hpp"

#include "cinematics.hpp"

#include <e33/net/serialize.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>
#include <set>
#include <span>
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

using Call = Cinematics::Call;
using Part = Cinematics::Part;
using End = Cinematics::End;
using Notice = Cinematics::Notice;
using Type = Cinematics::Type;

// The cinematic system as the subsystem sees it. A copy's call reaches TriggerCinematic's hook; the subsystem's own
// calls reach their hooks too, which it must know as its own.
class FakeGame final : public CinematicGame
{
public:
	Cinematics* cinematics = nullptr;
	bool is_free = true;
	bool decodes = true;
	bool is_paused = false;
	bool photo = false;
	bool cooldown = false; // CanPause refuses a pause
	bool skip_ends = false; // the skip reaches the cleanup within its call
	std::vector<std::vector<std::byte>> copies;
	std::vector<bool> copy_lighting;
	std::vector<CinematicStart> releases;
	std::vector<std::string> lightings;
	int left_out = 0;
	int pause_presses = 0;
	int skips = 0;
	int photo_exits = 0;

	bool free() override
	{
		return is_free;
	}
	bool start_copy(std::span<const std::byte> parameters, bool lighting) override
	{
		if (!decodes)
		{
			return false;
		}
		copies.emplace_back(parameters.begin(), parameters.end());
		copy_lighting.push_back(lighting);
		CHECK(cinematics->triggered(CinematicPlay{}) == Call::copy);
		return true;
	}
	void leave_out_game_action() override
	{
		++left_out;
	}
	void release_start(CinematicStart start) override
	{
		releases.push_back(start);
		CHECK_FALSE(cinematics->hold_start(start));
	}
	void make_lighting(std::string_view scenario) override
	{
		lightings.emplace_back(scenario);
	}
	bool paused() override
	{
		return is_paused;
	}
	bool in_photo_mode() override
	{
		return photo;
	}
	// PauseCinematic: an unpause always, a pause unless the cooldown refuses it; the hook reports a change
	void press_pause() override
	{
		++pause_presses;
		if (is_paused)
		{
			is_paused = false;
		}
		else if (!cooldown)
		{
			is_paused = true;
		}
		else
		{
			return;
		}
		cinematics->pause_changed(is_paused);
	}
	// SkipCinematic needs the pause and no photo mode; its hook sees the subsystem's own call
	void press_skip() override
	{
		CHECK_FALSE(cinematics->skip_pressed());
		if (is_paused && !photo)
		{
			++skips;
			if (skip_ends)
			{
				cinematics->ending();
			}
		}
	}
	void exit_photo_mode() override
	{
		++photo_exits;
		photo = false;
		cinematics->photo_mode_left();
	}
};

struct CinePeer
{
	explicit CinePeer(Peer& peer)
		: cinematics(peer.replicator, game,
			  { .battle =
					  [this]
				  {
					  return battle;
				  },
				  .battle_players =
					  [this]
				  {
					  return battle_players;
				  },
				  .clients_in_game =
					  [this]
				  {
					  return clients;
				  },
				  .watches =
					  [this](net::PlayerId player, bool in_battle)
				  {
					  return (in_battle ? battle_watchers : watchers).contains(player);
				  } })
	{
		game.cinematics = &cinematics;
		peer.replicator.add(cinematics);
	}

	// The gate's PlayCinematicWithLevelSequence: true when held at the barrier
	bool reach()
	{
		return cinematics.hold_start(CinematicStart::sequence);
	}
	// The player's own press of the pause (outside the subsystem's calls)
	void pause_here(bool paused)
	{
		game.is_paused = paused;
		cinematics.pause_changed(paused);
	}
	[[nodiscard]] const Cinematics::Taking* taking(const CinematicKey& key) const
	{
		static thread_local Cinematics::View view;
		view = cinematics.view();
		for (const Cinematics::Taking& taking : view.taking)
		{
			if (taking.key == key)
			{
				return &taking;
			}
		}
		return nullptr;
	}

	FakeGame game;
	std::optional<std::uint32_t> battle;
	std::vector<net::PlayerId> battle_players;
	std::vector<net::PlayerId> clients;
	std::set<net::PlayerId> watchers; // the host's: no character is free for them
	std::set<net::PlayerId> battle_watchers; // the host's: in its shared battle, no hero
	Cinematics cinematics;
};

struct CineStar
{
	CineStar()
	{
		star.join(star.client(0));
		star.join(star.client(1));
		host.clients = { 1, 2 };
	}
	std::vector<CinePeer*> all()
	{
		return { &host, &first, &second };
	}
	// What was sent before carried, then every machine's tick and what it sent
	void tick()
	{
		star.deliver();
		for (CinePeer* peer : all())
		{
			peer->cinematics.tick();
		}
		star.deliver();
	}
	// Carries the oldest message alone
	void deliver_one()
	{
		const e33::tests::Packet packet = star.wires.packets.front();
		star.wires.packets.pop_front();
		star.find(packet.to)->replicator.message(packet.from, packet.data);
	}
	void clear_notices()
	{
		for (CinePeer* peer : all())
		{
			(void)peer->cinematics.take_notices();
		}
	}
	Star star;
	CinePeer host{ star.host };
	CinePeer first{ star.client(0) };
	CinePeer second{ star.client(1) };
};

CinematicPlay prologue(std::string id = "Prologue", std::optional<std::string> lighting = std::nullopt)
{
	return { "/Game/Cinematics/Act00/MCS_Prologue.MCS_Prologue", std::move(id), std::move(lighting),
		bytes_of({ 1, 2, 3, 4 }) };
}

CinematicPlay lancelier()
{
	return { "/Game/Cinematics/SpringMeadows/MCS_Lancelier.MCS_Lancelier", "", std::nullopt, bytes_of({ 9, 8 }) };
}

constexpr CinematicKey first_key{ 0, 1 };

// Every machine's part started: the host's play, each client's copy, every start held, then released by the go
void play_everywhere(CineStar& s, const CinematicPlay& play = prologue())
{
	REQUIRE(s.host.cinematics.triggered(play) == Call::shared);
	s.tick();
	for (CinePeer* peer : s.all())
	{
		CHECK(peer->reach());
	}
	s.star.deliver();
	for (CinePeer* peer : s.all())
	{
		REQUIRE(peer->game.releases.size() == 1);
	}
}

std::uint64_t requests(Peer& peer)
{
	for (const auto& view : peer.replicator.view().subsystems)
	{
		if (view.name == "cinematics")
		{
			return view.requests_out;
		}
	}
	return 0;
}

} // namespace

TEST_CASE(
	"a cinematic set off on the host plays on every client in its game, each once it is free", "[game][cinematics]")
{
	CineStar s;
	s.second.game.is_free = false;
	REQUIRE(s.host.cinematics.triggered(prologue()) == Call::shared);
	CHECK_FALSE(s.host.cinematics.in_copy());
	s.star.deliver();

	// Each client gets the play once; only a free one starts its copy, from the origin's parameters
	s.tick();
	REQUIRE(s.first.game.copies == std::vector<std::vector<std::byte>>{ bytes_of({ 1, 2, 3, 4 }) });
	CHECK(s.first.game.copy_lighting == std::vector{ false });
	CHECK(s.first.cinematics.in_copy());
	CHECK(s.second.game.copies.empty());
	const auto* waiting = s.second.taking(first_key);
	REQUIRE(waiting != nullptr);
	CHECK(waiting->part == Part::pending);
	CHECK(waiting->origin == net::host_player);
	CHECK_FALSE(s.second.cinematics.view().here);
	CHECK(s.first.cinematics.view().here);
	s.tick();
	CHECK(s.first.game.copies.size() == 1);

	// The barrier: no go before every player is ready, the busy one waited for
	CHECK(s.host.reach());
	CHECK(s.first.reach());
	s.star.deliver();
	CHECK(s.host.game.releases.empty());
	CHECK(s.first.game.releases.empty());
	const auto* held = s.host.taking(first_key);
	REQUIRE(held != nullptr);
	CHECK(held->waiting == std::vector<net::PlayerId>{ 2 });
	CHECK(s.first.taking(first_key)->waiting == std::vector<net::PlayerId>{ 2 });

	s.second.game.is_free = true;
	s.tick();
	CHECK(s.second.game.copies.size() == 1);
	CHECK(s.second.reach());
	s.star.deliver();
	for (CinePeer* peer : s.all())
	{
		CHECK(peer->game.releases == std::vector{ CinematicStart::sequence });
		CHECK(peer->taking(first_key)->part == Part::playing);
	}

	// Each one's end
	for (CinePeer* peer : s.all())
	{
		peer->cinematics.ending();
	}
	s.star.deliver();
	for (CinePeer* peer : s.all())
	{
		const auto view = peer->cinematics.view();
		CHECK(view.taking.empty());
		REQUIRE(view.last.size() == 1);
		CHECK(view.last.front() == Cinematics::Last{ first_key, net::host_player, prologue().sequence, End::played });
		CHECK_FALSE(view.here);
		CHECK_FALSE(peer->cinematics.in_copy());
	}
	CHECK(s.host.cinematics.view().shared == 1);
	CHECK(s.first.cinematics.view().copies == 1);
}

TEST_CASE("a client's cinematic goes through the host; its own start, held before its key, waits for the echo",
	"[game][cinematics]")
{
	CineStar s;
	REQUIRE(s.first.cinematics.triggered(prologue()) == Call::shared);
	CHECK(s.first.cinematics.view().asked == 1);
	CHECK(s.first.reach());
	CHECK(s.first.cinematics.view().taking.empty());

	s.star.deliver();
	CHECK(s.first.cinematics.view().asked == 0);
	const auto* own = s.first.taking(first_key);
	REQUIRE(own != nullptr);
	CHECK(own->part == Part::held);
	CHECK(own->origin == 1);
	CHECK_FALSE(own->copy);
	CHECK(s.host.taking(first_key)->participants.size() == 3);
	CHECK(s.host.taking(first_key)->participants[1] == Cinematics::Participant{ 1, true, false, false });

	s.tick();
	CHECK(s.host.game.copies.size() == 1);
	CHECK(s.second.game.copies.size() == 1);
	CHECK(s.first.game.copies.empty());
	CHECK(s.host.reach());
	CHECK(s.second.reach());
	s.star.deliver();
	for (CinePeer* peer : s.all())
	{
		CHECK(peer->game.releases.size() == 1);
	}
	CHECK(s.first.cinematics.view().shared == 1);
	CHECK(s.host.cinematics.view().shared == 0);
}

TEST_CASE("the barrier waits for no participant that left, is out of the host's game or ended unstarted",
	"[game][cinematics]")
{
	CineStar s;
	s.first.game.decodes = false;
	REQUIRE(s.host.cinematics.triggered(prologue()) == Call::shared);
	s.star.deliver();
	s.second.game.is_free = false;
	s.tick();
	CHECK(s.first.cinematics.view().failed == 1);
	CHECK(s.first.cinematics.view().last.front().end == End::failed);
	CHECK(s.host.taking(first_key)->waiting == std::vector<net::PlayerId>{ 0, 2 });

	// The second client gets a snapshot: out of the host's game
	s.host.clients = { 1 };
	s.tick();
	CHECK(s.host.taking(first_key)->participants.size() == 2);

	// The host is the last: its start goes on
	CHECK_FALSE(s.host.reach());
	CHECK(s.host.taking(first_key)->part == Part::playing);
	CHECK(s.host.game.releases.empty());

	// A host alone in its game shares nothing
	s.host.cinematics.ending();
	s.host.cinematics.player_left(1);
	s.host.clients.clear();
	CHECK(s.host.cinematics.triggered(lancelier()) == Call::own);
	CHECK_FALSE(s.host.reach());
	s.host.cinematics.ending();

	// Nor does a client outside the host's game
	Star lone(1);
	CinePeer client(lone.client(0));
	CHECK(client.cinematics.triggered(prologue()) == Call::own);
	CHECK_FALSE(client.reach());
}

TEST_CASE("a participant leaving the session is not waited for, nor its vote", "[game][cinematics]")
{
	CineStar s;
	s.second.game.is_free = false;
	REQUIRE(s.host.cinematics.triggered(prologue()) == Call::shared);
	s.star.deliver();
	s.tick();
	CHECK(s.host.reach());
	CHECK(s.first.reach());
	s.star.deliver();
	CHECK(s.host.game.releases.empty());

	s.host.cinematics.player_left(2);
	s.star.deliver();
	CHECK(s.host.game.releases.size() == 1);
	CHECK(s.first.game.releases.size() == 1);
}

TEST_CASE("the go waits for no watcher, judged at each tick; its copy, which has the go already, plays at its own "
		  "start at once",
	"[game][cinematics]")
{
	CineStar s;
	s.second.game.is_free = false; // still loading
	REQUIRE(s.host.cinematics.triggered(prologue()) == Call::shared);
	s.tick();
	CHECK(s.host.reach());
	CHECK(s.first.reach());
	s.star.deliver();
	CHECK(s.host.game.releases.empty());
	CHECK(s.host.taking(first_key)->waiting == std::vector<net::PlayerId>{ 2 });

	// It watches (no character is free for it): the next tick lets the others go
	s.host.watchers = { 2 };
	s.tick();
	CHECK(s.host.game.releases.size() == 1);
	CHECK(s.first.game.releases.size() == 1);
	CHECK(s.host.taking(first_key)->waiting.empty());

	s.second.game.is_free = true;
	s.tick();
	REQUIRE(s.second.game.copies.size() == 1);
	CHECK_FALSE(s.second.reach());
	CHECK(s.second.taking(first_key)->part == Part::playing);
	CHECK(s.second.game.releases.empty());
}

TEST_CASE("a shared battle's cinematic waits for no player that controls no hero; its late ready gets the go alone",
	"[game][cinematics]")
{
	CineStar s;
	for (CinePeer* peer : s.all())
	{
		peer->battle = 7;
	}
	s.host.battle_players = { 0, 1, 2 };
	s.host.watchers = { 1 }; // the world's watchers count for nothing in a battle
	s.host.battle_watchers = { 2 };
	CHECK(s.host.cinematics.triggered(prologue()) == Call::battle);
	CHECK(s.host.reach());
	s.star.deliver();
	CHECK(s.host.game.releases.empty());
	CHECK(s.first.cinematics.triggered(prologue()) == Call::battle);
	CHECK(s.first.reach());
	s.star.deliver();
	CHECK(s.host.game.releases.size() == 1);
	CHECK(s.first.game.releases.size() == 1);

	// Its battle gets there later
	CHECK(s.second.cinematics.triggered(prologue()) == Call::battle);
	CHECK(s.second.reach());
	s.star.deliver();
	CHECK(s.second.game.releases.size() == 1);
	CHECK(s.host.game.releases.size() == 1);
	CHECK(s.first.game.releases.size() == 1);
}

TEST_CASE("the skip waits for no watcher's vote, which still counts", "[game][cinematics]")
{
	CineStar s;
	s.host.watchers = { 2 };
	play_everywhere(s);
	s.first.pause_here(true);
	s.tick();
	s.tick();

	SECTION("every player but the watcher votes")
	{
		CHECK(s.first.cinematics.skip_pressed());
		CHECK(s.host.cinematics.skip_pressed());
	}
	SECTION("the watcher's vote with the others'")
	{
		CHECK(s.second.cinematics.skip_pressed());
		CHECK(s.first.cinematics.skip_pressed());
		s.star.deliver();
		CHECK(s.host.taking(first_key)->participants[2].voted);
		CHECK(s.host.cinematics.skip_pressed());
	}
	s.tick();
	for (CinePeer* peer : s.all())
	{
		CHECK(peer->game.skips == 1);
	}
}

TEST_CASE("a second play while one waits for its start plays alone; after the start it is shared, after the earlier",
	"[game][cinematics]")
{
	CineStar s;
	s.second.game.is_free = false;
	REQUIRE(s.host.cinematics.triggered(prologue()) == Call::shared);
	s.star.deliver();
	s.tick();
	s.clear_notices();

	// The second client's own, refused: its held start plays at once
	REQUIRE(s.second.cinematics.triggered(lancelier()) == Call::shared);
	CHECK(s.second.reach());
	s.star.deliver();
	CHECK(s.second.game.releases == std::vector{ CinematicStart::sequence });
	CHECK(s.second.cinematics.view().asked == 0);
	CHECK(s.second.cinematics.view().refused == 1);
	CHECK_FALSE(s.second.cinematics.in_copy());
	for (CinePeer* peer : s.all())
	{
		CHECK(peer->cinematics.take_notices() == std::vector{ Notice{ Notice::Kind::refused, 2 } });
	}

	// The host's own second play while the first waits
	CHECK(s.host.reach());
	s.host.cinematics.ending();
	CHECK(s.host.cinematics.triggered(lancelier()) == Call::own);
	CHECK(s.host.cinematics.view().refused == 1);
	s.host.cinematics.ending();
	s.second.cinematics.ending();
	s.star.deliver();

	// The first goes; a play after its go is shared, each client's copy starting after its earlier one
	s.second.game.is_free = true;
	s.tick();
	CHECK(s.first.reach());
	CHECK(s.second.reach());
	s.star.deliver();
	CHECK(s.first.game.releases.size() == 1);
	CHECK(s.second.game.releases.size() == 2);
	REQUIRE(s.host.cinematics.triggered(lancelier()) == Call::shared);
	s.tick();
	CHECK(s.first.game.copies.size() == 1);
	CHECK(s.second.game.copies.size() == 1);
	s.first.cinematics.ending();
	s.tick();
	REQUIRE(s.first.game.copies.size() == 2);
	CHECK(s.first.game.copies.back() == lancelier().parameters);
	CHECK(s.second.game.copies.size() == 1);
}

TEST_CASE(
	"a machine's own call equal to a shared cinematic it has yet to start is its part of it", "[game][cinematics]")
{
	CineStar s;
	s.first.game.is_free = false;
	s.host.game.is_free = false;
	REQUIRE(s.host.cinematics.triggered(prologue()) == Call::shared);
	s.star.deliver();
	s.tick();

	// The client: no play sent, held at the barrier, its writes not sent
	CinematicPlay own = prologue();
	own.sequence = "/game/cinematics/act00/mcs_prologue.mcs_prologue";
	own.parameters = bytes_of({ 7 });
	const auto sent = requests(s.star.client(0));
	CHECK(s.first.cinematics.triggered(own) == Call::matched);
	CHECK(requests(s.star.client(0)) == sent);
	CHECK(s.first.cinematics.in_copy());
	CHECK(s.first.game.copies.empty());
	CHECK(s.first.reach());
	CHECK(s.first.taking(first_key)->matched);
	CHECK(s.first.cinematics.view().matched == 1);

	// The host alike, for a client's play
	s.first.game.is_free = true;
	CHECK(s.host.reach());
	CHECK(s.second.reach());
	s.star.deliver();
	CHECK(s.first.game.releases.size() == 1);
	for (CinePeer* peer : s.all())
	{
		peer->cinematics.ending();
	}
	s.star.deliver();
	REQUIRE(s.second.cinematics.triggered(lancelier()) == Call::shared);
	s.star.deliver();
	CHECK(s.host.cinematics.triggered(lancelier()) == Call::matched);
	CHECK(s.host.cinematics.in_copy());
	CHECK(s.host.game.copies.empty());

	// After it ended there, an equal call is a new play; so is one with another ID
	s.host.game.is_free = true;
	s.tick();
	CHECK(s.host.reach());
	CHECK(s.first.reach());
	CHECK(s.second.reach());
	s.star.deliver();
	for (CinePeer* peer : s.all())
	{
		peer->cinematics.ending();
	}
	s.star.deliver();
	CHECK(s.host.cinematics.triggered(lancelier()) == Call::shared);
	s.star.deliver();
	s.second.game.is_free = false;
	s.tick();
	CHECK(s.second.cinematics.triggered(prologue("Prologue_B")) == Call::shared);
	s.star.deliver();
	CHECK(s.second.cinematics.view().refused == 1);
}

TEST_CASE("two equal plays cross: the host drops the client's, which takes its own call as the host's part",
	"[game][cinematics]")
{
	CineStar s;
	REQUIRE(s.host.cinematics.triggered(prologue()) == Call::shared);
	REQUIRE(s.first.cinematics.triggered(prologue()) == Call::shared);
	CHECK(s.first.reach());
	s.clear_notices();

	s.star.deliver();
	CHECK(s.first.game.left_out == 1);
	CHECK(s.first.cinematics.view().asked == 0);
	const auto* part = s.first.taking(first_key);
	REQUIRE(part != nullptr);
	CHECK(part->matched);
	CHECK(part->part == Part::held);
	CHECK(s.first.cinematics.in_copy());
	CHECK(s.host.cinematics.take_notices().empty());
	CHECK(s.first.cinematics.take_notices().empty());
	CHECK(s.host.taking(first_key)->participants[1].ready);
	CHECK(s.host.cinematics.view().taking.size() == 1);

	s.tick();
	CHECK(s.first.game.copies.empty());
	CHECK(s.host.reach());
	CHECK(s.second.reach());
	s.star.deliver();
	CHECK(s.first.game.releases.size() == 1);
}

TEST_CASE("a lighting game action's play makes the step once on each copy after its transition", "[game][cinematics]")
{
	const std::string scenario = "/Game/Levels/SpringMeadows/SpringMeadows_Main.SpringMeadows_Main:PersistentLevel."
								 "BP_LightingScenarioReference_C_UAID_1";
	for (const auto& [lighting, exit_point] : { std::pair{ std::optional<std::string>{ scenario }, true },
			 std::pair{ std::optional<std::string>{ scenario }, false },
			 std::pair{ std::optional<std::string>{ "" }, true }, std::pair{ std::optional<std::string>{}, true } })
	{
		CineStar s;
		s.second.game.is_free = false;
		REQUIRE(s.host.cinematics.triggered(prologue("Prologue", lighting)) == Call::shared);
		s.tick();
		CHECK(s.first.game.copy_lighting == std::vector{ lighting.has_value() });

		// A matched call leaves the step to its own game action; the origin's is its game action's
		CHECK(s.second.cinematics.triggered(prologue("Prologue", lighting)) == Call::matched);
		for (CinePeer* peer : s.all())
		{
			CHECK(peer->reach());
		}
		s.star.deliver();
		for (CinePeer* peer : s.all())
		{
			peer->cinematics.post_transition();
			// Without an exit point the post transition cleans the cinematic up within its call
			if (!exit_point)
			{
				peer->cinematics.ending();
			}
		}
		s.tick();
		s.tick();
		CHECK(s.host.game.lightings.empty());
		CHECK(s.second.game.lightings.empty());
		if (lighting)
		{
			CHECK(s.first.game.lightings == std::vector{ *lighting });
		}
		else
		{
			CHECK(s.first.game.lightings.empty());
		}
	}
}

TEST_CASE("a shared battle's cinematics: no play, the k-th on each machine, the battle's players waited for",
	"[game][cinematics]")
{
	CineStar s;
	for (CinePeer* peer : s.all())
	{
		peer->battle = 7;
	}
	s.host.battle_players = { 0, 1, 2 };

	// A client first: the host learns of it from its ready
	CHECK(s.first.cinematics.triggered(prologue()) == Call::battle);
	CHECK_FALSE(s.first.cinematics.in_copy());
	CHECK(s.first.reach());
	s.star.deliver();
	CHECK(s.host.taking(CinematicKey{ 7, 1 }) == nullptr);
	CHECK(s.host.cinematics.triggered(prologue()) == Call::battle);
	CHECK(s.host.reach());
	CHECK(s.second.cinematics.triggered(prologue()) == Call::battle);
	s.star.deliver();
	CHECK(s.first.taking(CinematicKey{ 7, 1 })->waiting == std::vector<net::PlayerId>{ 2 });
	CHECK(s.second.reach());
	s.star.deliver();
	for (CinePeer* peer : s.all())
	{
		CHECK(peer->game.releases.size() == 1);
		CHECK(peer->cinematics.view().shared == 0);
		CHECK(peer->game.copies.empty());
		peer->cinematics.ending();
	}
	s.star.deliver();

	// The second, with a player out of the battle
	s.host.battle_players = { 0, 1 };
	CHECK(s.host.cinematics.triggered(prologue()) == Call::battle);
	CHECK(s.first.cinematics.triggered(prologue()) == Call::battle);
	CHECK(s.host.reach());
	CHECK(s.first.reach());
	REQUIRE(s.host.taking(CinematicKey{ 7, 2 }) != nullptr);
	CHECK(s.host.taking(CinematicKey{ 7, 2 })->participants.size() == 2);
	CHECK(s.host.game.releases.size() == 1);
	s.star.deliver();
	CHECK(s.host.game.releases.size() == 2);
	CHECK(s.first.game.releases.size() == 2);

	// A player that leaves the battle while held is not waited for
	s.host.cinematics.ending();
	s.first.cinematics.ending();
	s.star.deliver();
	CHECK(s.host.cinematics.triggered(prologue()) == Call::battle);
	CHECK(s.host.reach());
	s.host.battle_players = { 0 };
	s.tick();
	CHECK(s.host.game.releases.size() == 3);

	// A new battle counts from 1
	for (CinePeer* peer : s.all())
	{
		peer->cinematics.ending();
		peer->battle = 8;
	}
	s.star.deliver();
	CHECK(s.first.cinematics.triggered(prologue()) == Call::battle);
	CHECK(s.first.taking(CinematicKey{ 8, 1 }) != nullptr);
}

TEST_CASE(
	"a battle's cinematic the host has not set off is waited for no more once the battle is over", "[game][cinematics]")
{
	CineStar s;
	for (CinePeer* peer : s.all())
	{
		peer->battle = 7;
	}
	s.host.battle_players = { 0, 1, 2 };
	CHECK(s.first.cinematics.triggered(prologue()) == Call::battle);
	CHECK(s.first.reach());
	s.star.deliver();
	CHECK(s.first.game.releases.empty());

	// The battle ends on the host before its own: the client's start goes on, and nothing is left waiting
	for (CinePeer* peer : s.all())
	{
		peer->battle.reset();
	}
	s.tick();
	CHECK(s.first.game.releases == std::vector{ CinematicStart::sequence });
	s.first.cinematics.ending();
	s.star.deliver();
	CHECK(s.host.cinematics.triggered(lancelier()) == Call::shared);
}

TEST_CASE("the pause reaches every machine, tried again while the cooldown refuses it, the newest winning",
	"[game][cinematics]")
{
	CineStar s;
	play_everywhere(s);
	s.clear_notices();

	s.first.pause_here(true);
	s.star.deliver();
	// Who paused, for the others' notice; the pause is no notice of its own
	for (CinePeer* peer : s.all())
	{
		CHECK(peer->taking(first_key)->paused);
		CHECK(peer->taking(first_key)->paused_by == 1);
		CHECK(peer->cinematics.take_notices().empty());
	}
	s.second.game.cooldown = true;
	s.tick();
	CHECK(s.host.game.is_paused);
	CHECK_FALSE(s.second.game.is_paused);
	s.tick();
	CHECK(s.second.game.pause_presses == 2);
	s.second.game.cooldown = false;
	s.tick();
	CHECK(s.second.game.is_paused);
	CHECK(s.first.game.pause_presses == 0);
	CHECK(s.first.cinematics.view().pauses == 1);
	CHECK(s.host.cinematics.view().pauses == 0);

	// The host's unpause
	s.host.pause_here(false);
	s.tick();
	for (CinePeer* peer : s.all())
	{
		CHECK_FALSE(peer->game.is_paused);
		CHECK(peer->taking(first_key)->paused_by == net::host_player);
	}

	// A client's own pause and unpause before either is relayed: the last one stands, nothing pressed again
	const int presses = s.first.game.pause_presses;
	s.first.pause_here(true);
	s.first.pause_here(false);
	// The host relays both; the first echo comes back, and this client ticks before the second
	s.deliver_one();
	s.deliver_one();
	s.deliver_one();
	s.first.cinematics.tick();
	s.tick();
	s.tick();
	CHECK(s.first.game.pause_presses == presses);
	for (CinePeer* peer : s.all())
	{
		CHECK_FALSE(peer->game.is_paused);
	}

	// Two pauses at once: the host's order decides everywhere
	s.host.pause_here(true);
	s.second.pause_here(false);
	s.tick();
	s.tick();
	for (CinePeer* peer : s.all())
	{
		CHECK_FALSE(peer->game.is_paused);
	}
}

TEST_CASE(
	"the photo mode counts as paused; leaving it unpauses everyone, and an unpause ends it first", "[game][cinematics]")
{
	CineStar s;
	play_everywhere(s);
	s.first.pause_here(true);
	s.tick();
	s.tick();
	REQUIRE(s.second.game.is_paused);

	// Entering it (the game's unpause branch with the request set) sends nothing and keeps the votes
	CHECK(s.host.cinematics.skip_pressed());
	s.star.deliver();
	s.first.game.photo = true;
	s.first.game.is_paused = false;
	s.tick();
	CHECK(s.host.game.is_paused);
	CHECK(s.first.game.photo);
	CHECK(s.first.game.pause_presses == 0);
	CHECK(s.host.taking(first_key)->participants[0].voted);

	// A pause there changes nothing
	s.second.pause_here(false);
	s.second.pause_here(true);
	s.tick();
	CHECK(s.first.game.photo);

	// Leaving it unpauses everyone, and clears the votes
	s.first.game.photo = false;
	s.first.cinematics.photo_mode_left();
	s.tick();
	s.tick();
	for (CinePeer* peer : s.all())
	{
		CHECK_FALSE(peer->game.is_paused);
	}
	CHECK_FALSE(s.host.taking(first_key)->participants[0].voted);

	// An unpause from another machine ends it first
	s.second.pause_here(true);
	s.tick();
	s.tick();
	s.first.game.photo = true;
	s.first.game.is_paused = false;
	s.host.pause_here(false);
	s.tick();
	CHECK_FALSE(s.first.game.photo);
	CHECK(s.first.game.photo_exits == 1);
	s.tick();
	CHECK_FALSE(s.second.game.is_paused);
}

TEST_CASE(
	"the skip is a vote: every player votes or ends, each machine pauses first where not paused", "[game][cinematics]")
{
	CineStar s;
	play_everywhere(s);
	s.first.pause_here(true);
	s.tick();
	s.tick();

	CHECK(s.first.cinematics.skip_pressed());
	s.star.deliver();
	CHECK(s.host.taking(first_key)->participants[1].voted);
	CHECK(s.second.taking(first_key)->participants[1].voted);
	CHECK(s.host.cinematics.skip_pressed());
	s.tick();
	for (CinePeer* peer : s.all())
	{
		CHECK(peer->game.skips == 0);
	}

	// An unpause clears the votes
	s.second.pause_here(false);
	s.tick();
	s.tick();
	CHECK_FALSE(s.host.taking(first_key)->participants[1].voted);
	CHECK_FALSE(s.host.taking(first_key)->participants[0].voted);

	// Voted again while playing; the second client ends: it counts as voted
	CHECK(s.first.cinematics.skip_pressed());
	CHECK(s.host.cinematics.skip_pressed());
	s.host.game.cooldown = true;
	s.second.cinematics.ending();
	s.tick();
	CHECK(s.host.game.skips == 0);
	CHECK(s.host.game.pause_presses > 0);
	CHECK(s.first.game.skips == 1);
	s.host.game.cooldown = false;
	s.tick();
	CHECK(s.host.game.skips == 1);
	s.tick();
	CHECK(s.host.game.skips == 1);
	s.host.cinematics.ending();
	s.first.cinematics.ending();
	CHECK(s.host.cinematics.view().last.front().end == End::skipped);
	CHECK(s.host.cinematics.view().skipped == 1);
	CHECK(s.second.cinematics.view().last.front().end == End::played);
}

TEST_CASE("a skip that ends the cinematic within its call ends it as skipped", "[game][cinematics]")
{
	CineStar s;
	play_everywhere(s);
	for (CinePeer* peer : s.all())
	{
		peer->game.skip_ends = true;
		CHECK(peer->cinematics.skip_pressed());
	}
	s.tick();
	s.tick();
	for (CinePeer* peer : s.all())
	{
		CHECK(peer->game.skips == 1);
		const auto view = peer->cinematics.view();
		CHECK(view.taking.empty());
		REQUIRE_FALSE(view.last.empty());
		CHECK(view.last.front().end == End::skipped);
	}
}

TEST_CASE("a skip pressed with no shared cinematic is the game's own", "[game][cinematics]")
{
	CineStar s;
	s.host.clients.clear();
	CHECK(s.host.cinematics.triggered(prologue()) == Call::own);
	CHECK_FALSE(s.host.cinematics.skip_pressed());
	s.host.pause_here(true);
	CHECK(s.host.cinematics.view().pauses == 0);
}

TEST_CASE("a held start plays on when the replication stops or starts over, or the world goes", "[game][cinematics]")
{
	CineStar s;
	s.second.game.is_free = false;
	REQUIRE(s.host.cinematics.triggered(prologue()) == Call::shared);
	s.star.deliver();
	s.tick();
	CHECK(s.first.reach());
	s.star.client(0).replicator.stop();
	CHECK(s.first.game.releases.size() == 1);
	CHECK(s.first.cinematics.view().taking.empty());
	// Its cinematic still plays: no copy starts over it
	CHECK_FALSE(s.first.cinematics.in_copy());

	// The host's world changes while it is held: its part is over, not waited for; the first client left its game
	s.host.clients = { 2 };
	CHECK(s.host.reach());
	s.tick();
	s.host.cinematics.world_changed();
	CHECK(s.host.cinematics.view().last.front().end == End::dropped);
	CHECK(s.host.game.releases.empty());
	s.second.game.is_free = true;
	s.tick();
	CHECK(s.second.reach());
	s.star.deliver();
	CHECK(s.second.game.releases.size() == 1);
}

TEST_CASE("a cinematic set off while another plays takes its place; one set off at the cleanup's start does not",
	"[game][cinematics]")
{
	CineStar s;
	play_everywhere(s);
	s.second.cinematics.ending();
	s.star.deliver();
	// The game action the end's latent action finishes sets the next one off inside the cleanup
	s.first.cinematics.ending();
	CHECK(s.first.cinematics.triggered(lancelier()) == Call::shared);
	CHECK(s.first.cinematics.view().last.front().end == End::played);
	// Another one over it
	CHECK(s.first.cinematics.triggered(prologue("Other")) == Call::shared);
	CHECK(s.first.cinematics.view().asked == 2);
	s.host.cinematics.ending();
	s.star.deliver();
	CHECK(s.first.cinematics.view().refused == 1);
}

TEST_CASE("a refusal releases no start that ended in the meantime", "[game][cinematics]")
{
	CineStar s;
	s.second.game.is_free = false;
	REQUIRE(s.host.cinematics.triggered(prologue()) == Call::shared);
	s.tick();
	REQUIRE(s.first.cinematics.in_copy());
	CHECK(s.first.cinematics.triggered(lancelier()) == Call::shared);
	CHECK(s.first.cinematics.view().last.front().end == End::dropped);
	CHECK(s.first.reach());
	CHECK(s.first.cinematics.triggered(prologue("Other")) == Call::shared);
	s.star.deliver();
	CHECK(s.first.cinematics.view().refused == 2);
	CHECK(s.first.cinematics.view().asked == 0);
	CHECK(s.first.game.releases.empty());
}

TEST_CASE(
	"the cinematics' messages: malformed ones dropped, a malformed play answered with a refusal", "[game][cinematics]")
{
	CineStar s;
	const auto event = [](Type type, std::vector<std::byte> payload)
	{
		return wire::Event{ 1, net::host_player, Cinematics::subsystem_id, static_cast<std::uint8_t>(type),
			std::move(payload) };
	};
	const auto request = [](Type type, std::vector<std::byte> payload)
	{
		return wire::Request{ Cinematics::subsystem_id, static_cast<std::uint8_t>(type), std::move(payload) };
	};
	std::vector<std::byte> key = bytes_of({ 0, 0, 0, 0, 1, 0, 0, 0 });
	const auto with = [&](std::initializer_list<int> more)
	{
		std::vector<std::byte> out = key;
		for (const int value : more)
		{
			out.push_back(static_cast<std::byte>(value));
		}
		return out;
	};

	s.first.cinematics.on_event(event(Type::go, key));
	CHECK(s.first.cinematics.view().malformed == 0);
	s.first.cinematics.on_event(event(static_cast<Type>(42), key));
	s.first.cinematics.on_event(event(Type::go, with({ 0 })));
	s.first.cinematics.on_event(event(Type::pause, with({ 2 })));
	s.first.cinematics.on_event(event(Type::votes, with({ 17 })));
	s.first.cinematics.on_event(event(Type::ready, key));
	CHECK(s.first.cinematics.view().malformed == 5);

	// A play with a lighting byte of 2, or parameters over 16 KB
	std::vector<std::byte> play;
	net::Writer writer(play);
	writer.u32(0);
	writer.u32(9);
	writer.u8(net::host_player);
	writer.u32(0);
	writer.u8(1);
	writer.u8(1);
	std::vector<std::byte> lighting = play;
	lighting.push_back(std::byte{ 2 });
	s.first.cinematics.on_event(event(Type::play, lighting));
	std::vector<std::byte> large = play;
	net::Writer more(large);
	more.u8(0);
	more.string("/Game/A.A", max_cinematic_text);
	more.string("", max_cinematic_text);
	more.varint(max_cinematic_parameters + 1);
	large.resize(large.size() + max_cinematic_parameters + 1);
	s.first.cinematics.on_event(event(Type::play, large));
	CHECK(s.first.cinematics.view().malformed == 7);
	CHECK(s.first.cinematics.view().taking.empty());

	// The host: a play it cannot read is refused, its client playing alone
	s.host.cinematics.on_request(1, request(Type::play, bytes_of({ 5, 0, 0, 0, 3 })));
	s.host.cinematics.on_request(1, request(Type::ended, with({ 2 })));
	s.host.cinematics.on_request(1, request(Type::vote, with({ 0 })));
	s.host.cinematics.on_request(1, request(Type::play, bytes_of({ 5 })));
	CHECK(s.host.cinematics.view().malformed == 4);
	CHECK(s.host.cinematics.take_notices() == std::vector{ Notice{ Notice::Kind::refused, 1 } });
	CHECK(s.host.cinematics.view().taking.empty());
}

TEST_CASE("a play's every field reaches the other machines", "[game][cinematics]")
{
	CineStar s;
	s.first.game.is_free = false;
	s.second.game.is_free = false;
	CinematicPlay play = prologue("Prologue", std::string("/Game/A.A:PersistentLevel.Ref"));
	play.parameters.assign(max_cinematic_parameters, std::byte{ 0x5A });
	REQUIRE(s.first.cinematics.triggered(play) == Call::shared);
	s.star.deliver();
	const auto* taking = s.second.taking(first_key);
	REQUIRE(taking != nullptr);
	CHECK(taking->origin == 1);
	CHECK(taking->sequence == play.sequence);
	CHECK(taking->id == "Prologue");
	CHECK(taking->participants.size() == 3);
	s.second.game.is_free = true;
	s.tick();
	REQUIRE(s.second.game.copies.size() == 1);
	CHECK(s.second.game.copies.front() == play.parameters);
	CHECK(s.second.game.copy_lighting == std::vector{ true });

	// Over the limits, it plays alone
	CinematicPlay large = lancelier();
	large.parameters.assign(max_cinematic_parameters + 1, std::byte{ 1 });
	s.first.cinematics.ending();
	CHECK(s.first.cinematics.triggered(large) == Call::own);
	CinematicPlay unread = lancelier();
	unread.parameters.clear();
	s.first.cinematics.ending();
	CHECK(s.first.cinematics.triggered(unread) == Call::own);
}

TEST_CASE("the cinematics' texts", "[game][cinematics]")
{
	CHECK(describe(CinematicKey{ 0, 3 }) == "cinematic 3");
	CHECK(describe(CinematicKey{ 2, 1 }) == "battle 2's cinematic 1");
	CHECK(to_string(Part::held) == "ready");
	CHECK(to_string(End::failed) == "not started");
	CHECK(to_string(Call::matched) == "matched");
	CHECK(same_cinematic(
		prologue(), CinematicPlay{ "/GAME/Cinematics/Act00/MCS_Prologue.MCS_Prologue", "prologue", std::nullopt, {} }));
	CHECK_FALSE(same_cinematic(prologue(), prologue("Other")));
	CHECK_FALSE(same_cinematic(CinematicPlay{}, CinematicPlay{}));
}
