// The shared battle over an in-memory host and clients: start, ownership, the barrier, actions, enemy actions, defense,
// combos and the seeded draws; jump counters, free aim, the repair at the barrier and the defeat flows.
#include "replication_harness.hpp"
#include "temp_dir.hpp"

#include "battle.hpp"

#include <e33/core/log.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace e33::game;
using Catch::Approx;
using e33::tests::Peer;
using e33::tests::Star;
namespace net = e33::net;

namespace
{

const NetId frey = character_id(L"Frey");
const NetId lune = character_id(L"Lune");
const NetId maelle = character_id(L"Maelle");
const NetId monoco = character_id(L"Monoco");
const NetId goblu = enemy_id(0);

// The keyframe types of a hero's timeline: its combo window's pre, its hit and its exit point
constexpr std::uint8_t pre_keyframe = 1;
constexpr std::uint8_t hit_keyframe = 4;
constexpr std::uint8_t exit_keyframe = 5;
// A window's end, a real-time phase, reaches the same hook
constexpr std::uint8_t window_end = 3;

// The battle adapter's keyframe hook for a hero's timeline: false when the call is skipped, deferred or held
bool keyframe(Battle& battle, NetId hero, std::uint8_t track, std::uint8_t type)
{
	if (battle.stopped_keyframe(hero, track) || battle.defer_keyframe(hero, track, type))
	{
		return false;
	}
	if (type == pre_keyframe)
	{
		battle.combo_window_pre(hero, track, false);
	}
	if (type == exit_keyframe)
	{
		return battle.hero_exit_point(hero, track);
	}
	return type != hit_keyframe || battle.hero_hit(hero, track);
}

class FakeBattleGame final : public BattleGame
{
public:
	bool start(const BattleParams& params, bool restart) override
	{
		if (!can_start)
		{
			return false;
		}
		started.push_back(params);
		retried.push_back(restart);
		return true;
	}
	Engaged engage(const WorldEnemy& enemy, std::uint8_t engagement) override
	{
		engaged.emplace_back(enemy, engagement);
		return engage_result;
	}
	bool duel(const BattleParams& params) override
	{
		if (!can_start)
		{
			return false;
		}
		duels.push_back(params);
		// As the game's start hook reports it
		if (battle != nullptr)
		{
			battle->host_starting(params);
		}
		return true;
	}
	bool close_menus() override
	{
		if (menus_open == 0)
		{
			return true;
		}
		--menus_open;
		++menu_steps;
		return false;
	}
	Busy busy() override
	{
		return busy_with;
	}
	bool paused() override
	{
		return engine_paused;
	}
	std::vector<Hero> heroes() override
	{
		return party;
	}
	BattleState state() override
	{
		return { states, charges, 0 };
	}
	void repair(const BattleState& host) override
	{
		repairs.push_back(host);
		events.push_back("repair");
		if (repair_works)
		{
			states = host.characters;
			charges = host.gradient_charges;
		}
	}
	void tick() override
	{
		++ticks;
	}
	void next_turn() override
	{
		++next_turns;
		events.push_back("turn");
		if (battle != nullptr)
		{
			taken.push_back(battle->turn_starting(turn_character));
			if (const auto nested = std::exchange(nested_character, std::nullopt))
			{
				taken.push_back(battle->turn_starting(*nested));
			}
		}
	}
	void run_action(const Action& action) override
	{
		actions.push_back(action);
	}
	void run_enemy_skill(NetId character, const std::string& skill) override
	{
		enemy_skills.emplace_back(character, skill);
	}
	void defend(NetId hero, Move move) override
	{
		defenses.emplace_back(hero, move);
	}
	void release_hit(NetId attacker, std::span<const Guard> guards, std::span<const NetId> cleared) override
	{
		released.push_back({ attacker, { guards.begin(), guards.end() }, { cleared.begin(), cleared.end() } });
	}
	void replay_entry(NetId attacker, const std::wstring& function, std::int32_t entry) override
	{
		entries_run.push_back({ function, entry, released.size() });
		behind.push_back(std::format("entry {}", entry));
		// Through the ubergraph hook: an entry whose flow reaches a hit is one, as the next part of an attack
		if (battle != nullptr && hit_entries.contains(entry))
		{
			(void)battle->hit(attacker, entry_targets, {}, HoldPoint::flow);
		}
	}
	void press_combo(const Combo& combo) override
	{
		presses.push_back(combo);
	}
	void interrupt_combos(NetId hero) override
	{
		interrupts.push_back(hero);
	}
	void release_combo_window(NetId hero, std::uint8_t track) override
	{
		windows_released.emplace_back(hero, track);
		combo_steps.push_back("release window");
	}
	void end_combo_window(NetId hero, std::uint8_t track) override
	{
		windows_ended.emplace_back(hero, track);
		combo_steps.push_back("end");
	}
	ComboHistory combo_history(NetId hero) override
	{
		combo_steps.push_back("read");
		return histories[hero];
	}
	void write_combo_history(NetId hero, const ComboHistory& history) override
	{
		written.emplace_back(hero, history);
		combo_steps.push_back("write");
	}
	void release_hero_hit(NetId hero, std::uint8_t track) override
	{
		hero_hits_released.emplace_back(hero, track);
		combo_steps.push_back("release");
	}
	void replay_keyframe(NetId hero, std::uint8_t track, std::uint8_t type) override
	{
		combo_steps.push_back(std::format("replay {}", type));
		if (battle != nullptr)
		{
			(void)keyframe(*battle, hero, track, type);
		}
	}
	bool combo_successful(NetId hero, std::uint8_t track) override
	{
		combo_steps.push_back("read verdict");
		return successful[{ hero, track }];
	}
	void write_combo_successful(NetId hero, std::uint8_t track, bool went_on) override
	{
		successful[{ hero, track }] = went_on;
		combo_steps.push_back(went_on ? "goes on" : "stops");
	}
	void release_exit_point(NetId hero, std::uint8_t track) override
	{
		exit_points_released.emplace_back(hero, track);
		combo_steps.push_back("release exit");
	}
	void drop_held_keyframe(NetId, std::uint8_t) override
	{
		combo_steps.push_back("drop");
	}
	void set_sequence_rate(NetId character, float rate) override
	{
		rates.emplace_back(character, rate);
	}
	void slow_hold(NetId character, float factor) override
	{
		slows.emplace_back(character, factor);
	}
	void replay_call(NetId character, std::uint32_t call) override
	{
		calls_made.push_back(call);
		behind.push_back(std::format("call {}", call));
		// Through its hook: a kept keyframe or director event is a hit of its attacker, numbered and maybe held again
		if (battle != nullptr && hit_calls.contains(call))
		{
			(void)battle->hit(character, entry_targets, {});
		}
	}
	void stance(NetId hero, Stance taken) override
	{
		stances.emplace_back(hero, taken);
	}
	void reopen_choice() override
	{
		++reopened;
	}
	void jump_counter(NetId hero, NetId attacker) override
	{
		jump_counters.emplace_back(hero, attacker);
	}
	bool can_shoot(NetId) override
	{
		return shooter_ready;
	}
	void shoot(const Shot& shot) override
	{
		shots.push_back(shot);
	}
	void cancel_free_aim(NetId hero) override
	{
		cancels.push_back(hero);
	}
	std::optional<Look> look(NetId hero) override
	{
		const auto found = looks.find(hero);
		return found != looks.end() ? std::optional(found->second) : std::nullopt;
	}
	void set_look(NetId hero, Look look) override
	{
		shown_looks.emplace_back(hero, look);
	}
	void retry() override
	{
		++retries;
	}
	bool restart() override
	{
		++restarts;
		return true;
	}
	bool decline() override
	{
		++declines;
		return back_to_exploration;
	}
	void send_reserve(bool send) override
	{
		reserves.push_back(send);
	}
	void abandon() override
	{
		++abandons;
	}
	std::string enemy_name() override
	{
		++enemy_reads;
		return enemy;
	}

	struct Released
	{
		NetId attacker;
		std::vector<Guard> guards;
		std::vector<NetId> cleared;
	};
	struct EntryRun
	{
		std::wstring function;
		std::int32_t entry = 0;
		std::size_t after_releases = 0; // how many held hits had gone on before it
		friend bool operator==(const EntryRun&, const EntryRun&) = default;
	};

	Battle* battle = nullptr;
	std::vector<Hero> party{ { frey, "Frey" }, { lune, "Lune" }, { maelle, "Maelle" } };
	std::vector<CharacterState> states{ { frey, 100, 3, 0, 0, false, {}, {} }, { lune, 80, 3, 0, 0, false, {}, {} },
		{ goblu, 500, 0, 2, 40, false, { { "/Game/Buffs/BP_BattleBuff_Burn.BP_BattleBuff_Burn_C", frey, 2, 1 } },
			{} } };
	std::int64_t charges = 0;
	bool repair_works = true;
	bool shooter_ready = true;
	bool engine_paused = false;
	bool can_start = true;
	std::string enemy; // the foremost enemy's name, empty while none is spawned
	int enemy_reads = 0;
	int menus_open = 0; // the menu steps this game takes before none is open
	int menu_steps = 0;
	Engaged engage_result = Engaged::started;
	Busy busy_with = Busy::none;
	NetId turn_character = frey; // what this machine's game would start next
	std::optional<NetId> nested_character; // a turn the first one starts inside it, as the base PerformActionByAI
	std::vector<BattleParams> started;
	std::vector<std::pair<WorldEnemy, std::uint8_t>> engaged;
	std::vector<BattleParams> duels;
	int next_turns = 0;
	std::vector<NetId> taken;
	std::vector<Action> actions;
	std::vector<std::pair<NetId, std::string>> enemy_skills;
	std::vector<std::pair<NetId, Move>> defenses;
	std::vector<Released> released;
	std::vector<EntryRun> entries_run; // an attacker's code run behind its held hit
	std::set<std::int32_t> hit_entries; // the entries whose flow reaches a hit
	std::vector<NetId> entry_targets; // the heroes such a hit may touch
	std::vector<Combo> presses;
	std::vector<NetId> interrupts;
	std::vector<std::pair<NetId, std::uint8_t>> windows_released;
	std::vector<std::pair<NetId, std::uint8_t>> windows_ended; // still open at their track's hit
	std::map<NetId, ComboHistory> histories; // the heroes' combo histories in this game
	std::vector<std::pair<NetId, ComboHistory>> written;
	std::vector<std::pair<NetId, std::uint8_t>> hero_hits_released;
	std::map<std::pair<NetId, std::uint8_t>, bool> successful; // each hero's timelines' IsSkillComboSuccessful here
	std::vector<std::pair<NetId, std::uint8_t>> exit_points_released;
	std::vector<std::pair<NetId, float>> rates; // the trail's play rates set on a character's sequence
	std::vector<std::pair<NetId, float>> slows; // each tick's slow motion of a held character
	std::vector<std::uint32_t> calls_made; // the calls kept behind a hold, made after it
	std::set<std::uint32_t> hit_calls; // the kept calls that are hits
	std::vector<std::string> behind; // the entries and calls made after a hold, in order
	// The window ends, the histories read and written, the hits and window ends released, the deferred keyframes fired,
	// the exit points' verdicts read and written and their releases
	std::vector<std::string> combo_steps;
	std::vector<std::pair<NetId, Stance>> stances;
	int reopened = 0;
	std::vector<bool> retried;
	std::vector<BattleState> repairs;
	std::vector<std::string> events; // the repairs and turn starts, in order
	int ticks = 0;
	std::vector<std::pair<NetId, NetId>> jump_counters;
	std::vector<Shot> shots;
	std::vector<NetId> cancels;
	std::map<NetId, Look> looks; // the heroes aiming here
	std::vector<std::pair<NetId, Look>> shown_looks;
	int retries = 0;
	int restarts = 0;
	int declines = 0;
	bool back_to_exploration = false; // decline()'s answer: the encounter goes back to exploration on a loss
	std::vector<bool> reserves;
	int abandons = 0;
};

struct World;

struct BattlePeer
{
	BattlePeer(Peer& peer, World& world);
	Peer& peer;
	FakeBattleGame game;
	Battle battle;
};

struct World
{
	explicit World(int clients = 1) : star(clients)
	{
		host = std::make_unique<BattlePeer>(star.host, *this);
		for (int i = 0; i < clients; ++i)
		{
			Peer& peer = star.client(i);
			this->clients.push_back(std::make_unique<BattlePeer>(peer, *this));
			star.join(peer);
			in_game.push_back(peer.id);
		}
		owners["Frey"] = net::host_player;
		owners["Lune"] = 1;
	}

	BattlePeer& client(int index)
	{
		return *clients[static_cast<std::size_t>(index)];
	}

	std::vector<BattlePeer*> everyone()
	{
		std::vector<BattlePeer*> out{ host.get() };
		for (auto& client : clients)
		{
			out.push_back(client.get());
		}
		return out;
	}

	void run(int ticks = 1, std::uint64_t step_us = 16'000)
	{
		for (int i = 0; i < ticks; ++i)
		{
			clock += step_us;
			for (BattlePeer* peer : everyone())
			{
				peer->battle.update();
			}
			star.tick(clock);
			star.deliver();
		}
	}

	// The host's game starts a battle; every client's starts it too.
	void start()
	{
		host->battle.host_starting(params);
		star.deliver();
		run();
	}

	// Every machine's game asks for the next turn; the barrier lets it start with these characters.
	void turn(NetId character)
	{
		for (BattlePeer* peer : everyone())
		{
			peer->game.turn_character = character;
			peer->battle.turn_requested();
		}
		star.deliver();
		run(2);
	}

	BattleParams params{ "/Game/Encounters/DT_Encounters", "SM_Lancelier", { placed_id(L"/Game/Level.Lancelier"), "" },
		1, "/Game/Level.Level:PersistentLevel.BP_BattleMap_C_1", { "/Game/DL_Battle" },
		BattleParams::camera_intro | BattleParams::allow_reserve_team, 0, {}, {}, {}, {}, {}, 0, 0, 0.0, {} };
	Star star;
	std::uint64_t clock = 1'000'000;
	std::uint64_t one_way = 40'000;
	std::vector<net::PlayerId> in_game;
	std::vector<net::PlayerId> coming; // the clients getting the host's game
	bool traveling = false; // the host's own map change
	std::map<std::string, net::PlayerId> owners; // the party's members among the players
	int ended = 0;
	std::vector<std::optional<net::PlayerId>> asked_by; // each end's client whose story event asked for the battle
	std::vector<net::PlayerId> story_overs; // the host's releases of the check after a client's story battle
	int out_of_step = 0;
	int game_coming = 0;
	int starting = 0; // the host's battle starts told
	std::vector<net::PlayerId> given_game; // the host's resyncs of the clients
	std::unique_ptr<BattlePeer> host;
	std::vector<std::unique_ptr<BattlePeer>> clients;
};

BattlePeer::BattlePeer(Peer& peer, World& world)
	: peer(peer), battle(peer.replicator, game,
					  { .host_time_us =
							  [&world]
						  {
							  return world.clock;
						  },
						  .now_us =
							  [&world]
						  {
							  return world.clock;
						  },
						  .clients_in_game =
							  [&world]
						  {
							  return world.in_game;
						  },
						  .largest_one_way_us =
							  [&world]
						  {
							  return world.one_way;
						  },
						  .clients_coming =
							  [&world]
						  {
							  return world.coming;
						  },
						  .traveling =
							  [&world]
						  {
							  return world.traveling;
						  },
						  .owner_of = [&world](std::string_view character) -> std::optional<net::PlayerId>
						  {
							  const auto found = world.owners.find(std::string(character));
							  return found != world.owners.end() ? std::optional(found->second) : std::nullopt;
						  },
						  .ended =
							  [&world](std::optional<net::PlayerId> asked_by)
						  {
							  ++world.ended;
							  world.asked_by.push_back(asked_by);
						  },
						  .story_over =
							  [&world](net::PlayerId player)
						  {
							  world.story_overs.push_back(player);
						  },
						  .out_of_step =
							  [&world]
						  {
							  ++world.out_of_step;
						  },
						  .give_game =
							  [&world](net::PlayerId player)
						  {
							  world.given_game.push_back(player);
						  },
						  .game_coming =
							  [&world]
						  {
							  ++world.game_coming;
						  },
						  .starting =
							  [&world]
						  {
							  ++world.starting;
						  } })
{
	game.battle = &battle;
	peer.replicator.add(battle);
	peer.replicator.add_stream(Battle::aim_stream, battle);
}

Guard parrying(NetId hero)
{
	return { hero, Guard::parrying, -0.05f, 0.15f };
}

Guard jumping(NetId hero)
{
	return { hero, Guard::jumping, -0.06f, 0.59f };
}

} // namespace

TEST_CASE("a battle the host starts reaches every client with its parameters and seed", "[game][battle]")
{
	World world(2);
	world.start();
	CHECK(world.host->battle.active());
	for (int i = 0; i < 2; ++i)
	{
		REQUIRE(world.client(i).game.started.size() == 1);
		CHECK(world.client(i).game.started[0] == world.params);
		CHECK(world.client(i).battle.view().seed == world.host->battle.view().seed);
		CHECK(world.client(i).battle.view().battle == 1);
	}
}

TEST_CASE("the battle's foremost enemy's name is read once it spawns and kept for the battle", "[game][battle]")
{
	World world;
	BattlePeer& client = world.client(0);
	world.start();
	CHECK(client.battle.view().enemy.empty()); // not spawned yet
	CHECK(client.game.enemy_reads > 0);

	client.game.enemy = "Lancelier";
	world.host->game.enemy = "Lancelier";
	world.run();
	CHECK(client.battle.view().enemy == "Lancelier");
	CHECK(world.host->battle.view().enemy == "Lancelier");

	const int reads = client.game.enemy_reads;
	client.game.enemy = "Another";
	world.run(3);
	CHECK(client.battle.view().enemy == "Lancelier");
	CHECK(client.game.enemy_reads == reads); // kept, no more reads

	world.host->battle.ended();
	client.battle.ended();
	world.run();
	CHECK_FALSE(client.battle.view().active);
	CHECK(client.battle.view().enemy.empty());
}

BattleParams merchant_duel(std::string character)
{
	BattleParams params;
	params.encounter_table = "/Game/jRPGTemplate/Datatables/DT_jRPG_Encounters";
	params.encounter_row = "Merchant_GoblusLair";
	params.flags = BattleParams::camera_intro | BattleParams::flee_impossible | BattleParams::resume_music;
	params.party = { { std::move(character), 0 } };
	params.music = "/Game/Audio/MUS_Track_Common_BT_GestralMerchant.MUS_Track_Common_BT_GestralMerchant";
	params.transition = 1;
	params.exit_transition = 1;
	params.exit_fade_in = 0.5;
	params.rewards.gold = 1.5;
	params.rewards.loot = { { "Merchant_GoblusLair", 1 } };
	return params;
}

TEST_CASE("a merchant's duel: every machine starts it with its party, and only that party fights", "[game][battle]")
{
	World world(2);
	world.params = merchant_duel("Lune");
	world.start();
	for (int i = 0; i < 2; ++i)
	{
		REQUIRE(world.client(i).game.started.size() == 1);
		CHECK(world.client(i).game.started[0] == world.params);
	}
	for (BattlePeer* peer : world.everyone())
	{
		CHECK(peer->battle.view().owners == std::vector<BattleView::Owner>{ { "Lune", 1 } });
	}
	CHECK(world.client(0).battle.controls(lune));
	CHECK_FALSE(world.client(1).battle.controls(lune));
}

TEST_CASE("a client's merchant duel goes to the host, which starts it with the client's parameters", "[game][battle]")
{
	World world(2);
	world.owners["Maelle"] = 2;

	world.client(0).battle.duel_requested(merchant_duel("Lune"));
	world.star.deliver();
	world.run();
	REQUIRE(world.host->game.duels.size() == 1);
	CHECK(world.host->game.duels[0] == merchant_duel("Lune"));

	SECTION("a duel with another player's party member is dropped")
	{
		world.client(1).battle.duel_requested(merchant_duel("Lune"));
		world.client(1).battle.duel_requested(merchant_duel("Frey"));
		world.star.deliver();
		world.run();
		CHECK(world.host->game.duels.size() == 1);
	}
	SECTION("so is one during a battle")
	{
		world.start();
		world.client(1).battle.duel_requested(merchant_duel("Maelle"));
		world.star.deliver();
		world.run();
		CHECK(world.host->game.duels.size() == 1);
	}
}

TEST_CASE("a duel's selector offers a player only its own party members, in a session", "[game][battle]")
{
	World world(2);
	world.owners["Maelle"] = 2;
	CHECK(world.client(0).battle.duel_choice("Lune"));
	CHECK_FALSE(world.client(0).battle.duel_choice("Frey"));
	CHECK_FALSE(world.client(0).battle.duel_choice("Sciel")); // nobody's: not in the party
	CHECK(world.host->battle.duel_choice("Frey"));
	CHECK_FALSE(world.host->battle.duel_choice("Maelle"));

	world.in_game.clear();
	CHECK(world.host->battle.duel_choice("Maelle"));
	CHECK(world.host->battle.duel_choice("Sciel"));
}

BattleParams arena_battle(std::string row)
{
	BattleParams params;
	params.encounter_table = "/Game/jRPGTemplate/Datatables/DT_jRPG_Encounters";
	params.encounter_row = std::move(row);
	params.flags = BattleParams::camera_intro | BattleParams::flee_impossible;
	params.transition = 1;
	return params;
}

TEST_CASE("a client's dialogue battle waits on the host until it can start, then everyone fights it, and its end names "
		  "the client",
	"[game][battle]")
{
	World world(2);
	world.host->game.can_start = false;
	world.client(0).battle.story_battle_requested(arena_battle("GestralArena_1"));
	CHECK(world.client(0).battle.view().story_battle_asked);
	world.run(3);
	CHECK(world.host->battle.view().story_battles == std::vector<std::uint8_t>{ 1 });
	CHECK_FALSE(world.host->battle.active());

	// A second from the same client takes its place
	world.client(0).battle.story_battle_requested(arena_battle("GestralArena_2"));
	world.run(3);
	CHECK(world.host->battle.view().story_battles == std::vector<std::uint8_t>{ 1 });
	CHECK(world.host->game.duels.empty());

	world.host->game.can_start = true;
	world.run(2);
	REQUIRE(world.host->game.duels == std::vector{ arena_battle("GestralArena_2") });
	CHECK(world.host->battle.active());
	CHECK(world.host->battle.players() == std::vector<net::PlayerId>{ net::host_player, 1, 2 });
	CHECK(world.host->battle.view().story_battles.empty());
	for (int i = 0; i < 2; ++i)
	{
		CHECK(world.client(i).game.started == std::vector{ arena_battle("GestralArena_2") });
	}
	CHECK_FALSE(world.client(0).battle.view().story_battle_asked);

	world.host->battle.ended();
	CHECK(world.asked_by == std::vector<std::optional<net::PlayerId>>{ 1 });
	world.run();
	CHECK(world.host->game.duels.size() == 1);

	// The next battle is nobody's dialogue's
	world.start();
	world.host->battle.ended();
	CHECK(world.asked_by.back() == std::nullopt);
}

TEST_CASE("a client's story event ends with one story_over at its first safe moment after the battle it asked for, "
		  "which releases the host's check",
	"[game][battle]")
{
	World world(2);
	BattlePeer& asker = world.client(0);
	// The client's story event goes on after the battle until it is free
	const auto battle_ends = [&](bool host_first)
	{
		asker.game.busy_with = Busy::game_action;
		if (host_first)
		{
			world.host->battle.ended();
		}
		for (int i = 0; i < 2; ++i)
		{
			world.client(i).battle.ended();
		}
		world.run(3);
	};
	world.host->game.can_start = false;
	asker.battle.story_battle_requested(arena_battle("GestralArena_1"));
	world.run(2);
	world.host->game.can_start = true;
	world.run(2);
	REQUIRE(world.host->battle.active());

	SECTION("after the host's end: the check held for it is released once the story event is over")
	{
		battle_ends(true);
		CHECK(world.asked_by == std::vector<std::optional<net::PlayerId>>{ 1 });
		CHECK(world.story_overs.empty());
		asker.game.busy_with = Busy::dialogue;
		world.run(3);
		CHECK(world.story_overs.empty());
		asker.game.busy_with = Busy::none;
		world.run(3);
		CHECK(world.story_overs == std::vector<net::PlayerId>{ 1 });
		world.run(3);
		CHECK(world.story_overs.size() == 1);
	}
	SECTION("before the host's end: that end sets no hold for it")
	{
		battle_ends(false);
		asker.game.busy_with = Busy::none;
		world.run(3);
		CHECK(world.story_overs.empty());
		world.host->battle.ended();
		CHECK(world.asked_by == std::vector<std::optional<net::PlayerId>>{ std::nullopt });
	}
	SECTION("a later battle while the story event goes on: the asked battle's end still counts")
	{
		battle_ends(true);
		world.start();
		battle_ends(true);
		CHECK(world.asked_by == std::vector<std::optional<net::PlayerId>>{ 1, std::nullopt });
		asker.game.busy_with = Busy::none;
		world.run(3);
		CHECK(world.story_overs == std::vector<net::PlayerId>{ 1 });
	}
	SECTION("its world changes first: the story event went with it, and the host's game comes")
	{
		battle_ends(true);
		asker.battle.world_changed();
		asker.game.busy_with = Busy::none;
		world.run(3);
		CHECK(world.story_overs.empty());
	}
}

TEST_CASE("a client's story_over after a battle the host did not start for it is ignored", "[game][battle]")
{
	World world(1);
	world.host->game.can_start = false;
	world.client(0).battle.story_battle_requested(arena_battle("GestralArena_1"));
	world.run(2);
	// An engage with the client takes the request's place
	world.start();
	CHECK(world.host->battle.view().story_battles.empty());
	world.host->battle.ended();
	world.client(0).battle.ended();
	world.run(3);
	CHECK(world.asked_by == std::vector<std::optional<net::PlayerId>>{ std::nullopt });
	CHECK(world.story_overs.empty());
}

TEST_CASE(
	"a client's dialogue battle is dropped when a battle with the client runs or starts, or when the client is out "
	"of the host's game",
	"[game][battle]")
{
	World world(2);
	world.owners["Maelle"] = 2;
	const auto ask = [&](int client, std::string row)
	{
		world.client(client).battle.story_battle_requested(arena_battle(std::move(row)));
		world.run();
	};
	const auto dropped = [&]
	{
		if (world.host->battle.active())
		{
			world.host->battle.ended();
		}
		world.host->game.can_start = true;
		world.run(3);
		CHECK(world.host->game.duels.empty());
		CHECK(world.host->battle.view().story_battles.empty());
	};

	SECTION("a battle with it runs as it comes: that battle's end completes its dialogue's step")
	{
		world.start();
		ask(0, "GestralArena_1");
		CHECK(world.host->battle.view().story_battles.empty());
		dropped();
	}
	SECTION("a battle with it starts while it waits: an engage")
	{
		world.host->game.can_start = false;
		ask(0, "GestralArena_1");
		REQUIRE(world.host->battle.view().story_battles.size() == 1);
		world.start();
		CHECK(world.host->battle.view().story_battles.empty());
		world.host->battle.ended();
		CHECK(world.asked_by.back() == std::nullopt);
		dropped();
	}
	SECTION("a battle with it starts while it waits: another client's dialogue battle")
	{
		world.host->game.can_start = false;
		ask(1, "GestralArena_2");
		ask(0, "GestralArena_1");
		CHECK(world.host->battle.view().story_battles == std::vector<std::uint8_t>{ 1, 2 });
		world.host->game.can_start = true;
		world.run();
		CHECK(world.host->game.duels == std::vector{ arena_battle("GestralArena_1") });
		CHECK(world.host->battle.view().story_battles.empty());
		world.host->battle.ended();
		CHECK(world.asked_by.back() == 1);
		world.run(3);
		CHECK(world.host->game.duels.size() == 1);
	}
	SECTION("the client is not in the host's game as it comes")
	{
		world.in_game = { 2 };
		ask(0, "GestralArena_1");
		world.in_game = { 1, 2 };
		dropped();
	}
	SECTION("the client leaves the host's game while it waits: sent a snapshot, reconnecting")
	{
		world.host->game.can_start = false;
		ask(0, "GestralArena_1");
		world.in_game = { 2 };
		world.run();
		world.in_game = { 1, 2 };
		dropped();
	}
	SECTION("the client leaves the session while it waits")
	{
		world.host->game.can_start = false;
		ask(0, "GestralArena_1");
		world.star.host.replicator.player_left(1);
		dropped();
	}
	SECTION("the host retries a battle the client did not run: the retried battle has it")
	{
		world.in_game = { 1 };
		world.client(1).game.can_start = false;
		world.start();
		world.in_game = { 1, 2 }; // it joined during the battle
		ask(1, "GestralArena_2");
		REQUIRE(world.host->battle.view().story_battles == std::vector<std::uint8_t>{ 2 });
		world.host->battle.ending(battle_defeat);
		world.client(0).battle.ending(battle_defeat);
		world.host->battle.retry_chosen(false);
		CHECK(world.host->battle.view().story_battles.empty());
		world.star.deliver();
		world.star.deliver();
		// Every client answered: the game's own restart comes a tick after the cleanup, unheld
		world.host->battle.ended();
		world.client(0).battle.ended();
		world.run();
		CHECK(world.host->game.duels.empty());
	}
	SECTION("while this game loads it waits")
	{
		world.host->game.busy_with = Busy::map_change;
		ask(0, "GestralArena_1");
		world.run(3);
		CHECK(world.host->game.duels.empty());
		world.host->game.busy_with = Busy::none;
		world.run();
		CHECK(world.host->game.duels.size() == 1);
	}
}

TEST_CASE("with nobody in the host's game a battle stays the host's own", "[game][battle]")
{
	World world;
	world.in_game.clear();
	world.host->battle.host_starting(world.params);
	CHECK_FALSE(world.host->battle.active());
	CHECK(world.starting == 1); // a snapshot kept for a watcher's load goes all the same

	world.in_game = { 1 };
	world.host->battle.host_starting(world.params);
	CHECK(world.host->battle.active());
	CHECK(world.starting == 2);
}

TEST_CASE("each player controls the heroes it has, the rest go to the players with the fewest", "[game][battle]")
{
	World world(2);
	world.host->game.party.push_back({ monoco, "Monoco" });
	world.owners["Sciel"] = 2; // not in the battle party
	world.start();
	const auto& authority = world.host->peer.replicator.authority();
	CHECK(authority.owner(frey) == net::host_player);
	CHECK(authority.owner(lune) == 1);
	CHECK(authority.owner(maelle) == 2);
	CHECK(authority.owner(monoco) == net::host_player);
	CHECK(world.client(0).battle.controls(lune));
	CHECK_FALSE(world.client(1).battle.controls(lune));

	SECTION("a change during the battle is granted at the next barrier")
	{
		world.owners["Maelle"] = 1;
		world.host->battle.owners_changed();
		world.star.deliver();
		CHECK(authority.owner(maelle) == 2);
		world.turn(frey);
		CHECK(authority.owner(maelle) == 1);
		CHECK(world.client(0).battle.controls(maelle));
	}

	SECTION("a leaving player's heroes go to the host")
	{
		world.star.host.replicator.player_left(1);
		world.star.deliver();
		CHECK(authority.owner(lune) == net::host_player);
		CHECK(world.host->battle.controls(lune));
	}
	SECTION("the battle's end gives every hero back to the host")
	{
		world.host->battle.ended();
		world.star.deliver();
		CHECK(authority.owner(lune) == net::host_player);
		CHECK(world.ended == 1);
	}
}

// What a world enemy's StartBattle gives, as a client reads it from its enemy
BattleParams enemy_engage(std::uint8_t engagement)
{
	BattleParams params;
	params.encounter_table = "/Game/jRPGTemplate/Datatables/DT_jRPG_Encounters.DT_jRPG_Encounters";
	params.encounter_row = "SM_Lancelier";
	params.enemy = { placed_id(L"/Game/Level.Lancelier"), "ObjectID_Enemy_1" };
	params.engagement = engagement;
	params.battle_map = "/Game/BattleMaps/BP_BattleMap_Meadows.BP_BattleMap_Meadows_C";
	params.data_layers = { "/Game/DataLayers/DL_Battle_Meadows.DL_Battle_Meadows" };
	params.flags = BattleParams::camera_intro | BattleParams::allow_reserve_team | BattleParams::resume_music;
	params.level_offset = 2;
	params.music = "/Game/Audio/MUS_Track_Meadows_BT.MUS_Track_Meadows_BT";
	params.ambience_start = "/Game/Audio/DA_Ambience_Cave.DA_Ambience_Cave";
	params.ambience_end = "/Game/Audio/DA_Ambience_Meadows.DA_Ambience_Meadows";
	params.post_battle = "/Game/Levels/WorldMap/GameActions/IWD/DA_GA_IWD_WMSprongKill.DA_GA_IWD_WMSprongKill";
	params.transition = 1;
	return params;
}

TEST_CASE("a client's engage starts the host's battle from the host's own enemy", "[game][battle]")
{
	World world;
	world.client(0).battle.engage_requested(enemy_engage(1));
	world.star.deliver();
	world.run();
	REQUIRE(world.host->game.engaged.size() == 1);
	CHECK(world.host->game.engaged[0].first == enemy_engage(1).enemy);
	CHECK(world.host->game.engaged[0].second == 1);
	CHECK(world.host->game.duels.empty());

	SECTION("not while the host loads")
	{
		for (const Busy busy : { Busy::no_game, Busy::map_change, Busy::area_change })
		{
			world.host->game.busy_with = busy;
			world.client(0).battle.engage_requested(enemy_engage(1));
			world.star.deliver();
			world.run();
		}
		CHECK(world.host->game.engaged.size() == 1);
		world.host->game.busy_with = Busy::dialogue;
		world.client(0).battle.engage_requested(enemy_engage(1));
		world.star.deliver();
		world.run();
		CHECK(world.host->game.engaged.size() == 2);
	}
	SECTION("an engage that names a party is dropped")
	{
		BattleParams named = enemy_engage(1);
		named.party = { { "Lune", 0 } };
		world.client(0).battle.engage_requested(named);
		world.star.deliver();
		world.run();
		CHECK(world.host->game.engaged.size() == 1);
	}
}

TEST_CASE("a client's engage of an enemy the host has not loaded starts the battle from the enemy's parameters",
	"[game][battle]")
{
	World world(2);
	world.host->game.engage_result = BattleGame::Engaged::no_enemy;

	SECTION("every machine starts it with them")
	{
		world.client(0).battle.engage_requested(enemy_engage(0));
		world.run(3);
		REQUIRE(world.host->game.duels == std::vector{ enemy_engage(0) });
		CHECK(world.host->battle.active());
		CHECK(world.host->battle.view().counts.hostless_engages == 1);
		for (int i = 0; i < 2; ++i)
		{
			CHECK(world.client(i).game.started == std::vector{ enemy_engage(0) });
		}
	}
	SECTION("not when the host cannot start a battle")
	{
		world.host->game.can_start = false;
		world.client(0).battle.engage_requested(enemy_engage(0));
		world.run(2);
		CHECK(world.host->game.duels.empty());
		CHECK_FALSE(world.host->battle.active());
		CHECK(world.host->battle.view().counts.hostless_engages == 0);
	}
	SECTION("nor from them when the host's enemy cannot start one")
	{
		world.host->game.engage_result = BattleGame::Engaged::cannot_start;
		world.client(0).battle.engage_requested(enemy_engage(0));
		world.run(2);
		CHECK(world.host->game.engaged.size() == 1);
		CHECK(world.host->game.duels.empty());
	}
}

TEST_CASE("a client that cannot start the battle yet tries again, and gives up in time", "[game][battle]")
{
	World world;
	world.client(0).game.can_start = false;
	world.start();
	world.run(10);
	CHECK(world.client(0).game.started.empty());
	world.client(0).game.can_start = true;
	world.run();
	CHECK(world.client(0).game.started.size() == 1);

	SECTION("never able to")
	{
		World stuck;
		stuck.client(0).game.can_start = false;
		stuck.start();
		stuck.run(1, Battle::start_give_up_us);
		CHECK_FALSE(stuck.client(0).battle.active());

		// The host gives it up at its barrier and checks it after the battle, which it did not play
		stuck.host->battle.turn_requested();
		stuck.run(1, Battle::ready_give_up_us);
		CHECK(stuck.host->peer.replicator.authority().owner(lune) == net::host_player);
		stuck.host->battle.ended();
		CHECK(stuck.ended == 1);
	}
}

TEST_CASE("a client's start waits until its menus are closed, one step a tick, and gives up in time", "[game][battle]")
{
	World world;
	world.client(0).game.menus_open = 3;
	world.start();
	world.run(2);
	CHECK(world.client(0).game.started.empty());
	CHECK(world.client(0).game.menu_steps == 3);
	world.run();
	CHECK(world.client(0).game.started.size() == 1);
	CHECK(world.client(0).game.menu_steps == 3);

	SECTION("menus that never close")
	{
		World stuck;
		stuck.client(0).game.menus_open = 1'000'000;
		stuck.start();
		stuck.run(1, Battle::start_give_up_us);
		CHECK_FALSE(stuck.client(0).battle.active());
		CHECK(stuck.client(0).game.started.empty());
	}
}

TEST_CASE("the host keeps a client's engage or duel until its own menus are closed", "[game][battle]")
{
	World world(2);
	world.host->game.menus_open = 2;
	world.client(0).battle.engage_requested(enemy_engage(1));
	world.star.deliver();
	world.run();
	CHECK(world.host->game.engaged.empty());
	CHECK(world.host->battle.view().kept_start == std::optional<std::uint8_t>(1));

	SECTION("carried out once they are")
	{
		world.run();
		CHECK(world.host->game.engaged.empty());
		world.run();
		REQUIRE(world.host->game.engaged.size() == 1);
		CHECK(world.host->game.engaged[0].first == enemy_engage(1).enemy);
		CHECK(world.host->game.menu_steps == 2);
		CHECK_FALSE(world.host->battle.view().kept_start);
	}
	SECTION("one at a time: a second is dropped")
	{
		world.client(1).battle.engage_requested(enemy_engage(0));
		world.star.deliver();
		world.run(3);
		REQUIRE(world.host->game.engaged.size() == 1);
		CHECK(world.host->game.engaged[0].first == enemy_engage(1).enemy);
	}
	SECTION("dropped when a battle starts meanwhile")
	{
		world.start();
		world.host->battle.ended();
		world.run(3);
		CHECK(world.host->game.engaged.empty());
		CHECK_FALSE(world.host->battle.view().kept_start);
	}
	SECTION("dropped when the host begins loading")
	{
		world.host->game.busy_with = Busy::map_change;
		world.run();
		world.host->game.busy_with = Busy::none;
		world.run(3);
		CHECK(world.host->game.engaged.empty());
	}
	SECTION("the host waits for the save triggered by closing the menu")
	{
		world.run();
		world.host->game.busy_with = Busy::save_or_load;
		world.run(3);
		CHECK(world.host->game.engaged.empty());
		CHECK(world.host->battle.view().kept_start == std::optional<std::uint8_t>(1));
		world.host->game.busy_with = Busy::none;
		world.run();
		REQUIRE(world.host->game.engaged.size() == 1);
		CHECK(world.host->game.engaged[0].first == enemy_engage(1).enemy);
	}
	SECTION("dropped when the client leaves the host's game")
	{
		std::erase(world.in_game, net::PlayerId{ 1 });
		world.run(3);
		CHECK(world.host->game.engaged.empty());
		CHECK_FALSE(world.host->battle.view().kept_start);
	}
	SECTION("a duel is kept the same way")
	{
		World duel;
		duel.host->game.menus_open = 1;
		duel.client(0).battle.duel_requested(merchant_duel("Lune"));
		duel.star.deliver();
		duel.run();
		CHECK(duel.host->game.duels.empty());
		duel.run();
		CHECK(duel.host->game.duels == std::vector{ merchant_duel("Lune") });
	}
}

TEST_CASE("the host queues a client's battle request until the victory screen closes", "[game][battle]")
{
	World world(2);
	world.start();
	world.host->battle.ending(battle_victory);
	// Closing the results screen takes two ticks.
	world.host->game.menus_open = 2;
	world.client(0).battle.engage_requested(enemy_engage(1));
	world.star.deliver();
	world.run(3);
	CHECK(world.host->game.engaged.empty());
	CHECK(world.host->game.menu_steps == 2);
	CHECK(world.host->battle.view().kept_start == std::optional<std::uint8_t>(1));

	world.host->battle.ended();
	world.run();
	REQUIRE(world.host->game.engaged.size() == 1);
	CHECK(world.host->game.engaged[0].first == enemy_engage(1).enemy);
	CHECK_FALSE(world.host->battle.view().kept_start);

	SECTION("a client's story battle also waits for victory cleanup")
	{
		World story(2);
		story.start();
		story.host->battle.ending(battle_victory);
		story.host->game.menus_open = 1;
		story.client(1).battle.story_battle_requested(arena_battle("GestralArena_1"));
		story.star.deliver();
		story.run(2);
		CHECK(story.host->game.menu_steps == 1);
		CHECK(story.host->game.duels.empty());
		story.host->battle.ended();
		story.run();
		CHECK(story.host->game.duels == std::vector{ arena_battle("GestralArena_1") });
	}
	SECTION("the host drops the request after a defeat")
	{
		World running(2);
		running.start();
		running.host->battle.ending(battle_defeat);
		running.client(0).battle.engage_requested(enemy_engage(1));
		running.star.deliver();
		running.run();
		CHECK_FALSE(running.host->battle.view().kept_start);
		running.host->battle.ended();
		running.run(3);
		CHECK(running.host->game.engaged.empty());
	}
}

TEST_CASE("a client's story battle waits for the host's menus too, behind a kept engage", "[game][battle]")
{
	World world(2);
	world.host->game.menus_open = 1;
	world.client(1).battle.story_battle_requested(arena_battle("GestralArena_1"));
	world.client(0).battle.engage_requested(enemy_engage(1));
	world.star.deliver();
	world.run();
	// One step this tick, the engage's
	CHECK(world.host->game.menu_steps == 1);
	CHECK(world.host->game.engaged.empty());
	CHECK(world.host->game.duels.empty());
	world.run();
	CHECK(world.host->game.engaged.size() == 1);
	CHECK(world.host->game.duels == std::vector{ arena_battle("GestralArena_1") });

	SECTION("alone, it waits for them itself")
	{
		World alone;
		alone.host->game.menus_open = 2;
		alone.client(0).battle.story_battle_requested(arena_battle("GestralArena_1"));
		alone.star.deliver();
		alone.run(2);
		CHECK(alone.host->game.duels.empty());
		alone.run();
		CHECK(alone.host->game.duels == std::vector{ arena_battle("GestralArena_1") });
		CHECK(alone.host->game.menu_steps == 2);
	}
}

TEST_CASE("a client whose battle the host ended without it asks for the host's game", "[game][battle]")
{
	World world;
	world.start();
	BattlePeer& client = world.client(0);

	SECTION("its battle goes on: after a grace")
	{
		world.host->battle.ended();
		world.star.deliver();
		world.run();
		CHECK(world.out_of_step == 0);
		CHECK(client.battle.active());
		world.run(1, Battle::end_grace_us);
		CHECK(world.out_of_step == 1);
		CHECK_FALSE(client.battle.active());

		// The host's next battle waits for the host's game to come again
		world.host->battle.host_starting(world.params);
		world.star.deliver();
		world.run();
		CHECK_FALSE(client.battle.active());
		CHECK(client.game.started.size() == 1);
		client.battle.world_changed();
		world.host->battle.ended();
		world.host->battle.host_starting(world.params);
		world.star.deliver();
		world.run();
		CHECK(client.game.started.size() == 2);
	}
	SECTION("a defeat here: at once")
	{
		client.battle.ending(battle_defeat);
		world.host->battle.ended();
		world.star.deliver();
		world.run();
		CHECK(world.out_of_step == 1);
	}
	SECTION("a victory here: its own end comes")
	{
		client.battle.ending(battle_victory);
		world.host->battle.ended();
		world.star.deliver();
		world.run(1, Battle::end_grace_us);
		CHECK(world.out_of_step == 0);
		client.battle.ended();
		world.run(1, Battle::end_grace_us);
		CHECK(world.out_of_step == 0);
		CHECK_FALSE(client.battle.active());
	}
	SECTION("its own end in the grace")
	{
		world.host->battle.ended();
		world.star.deliver();
		world.run();
		client.battle.ended();
		world.run(1, Battle::end_grace_us);
		CHECK(world.out_of_step == 0);
	}
}

TEST_CASE("the host's next battle waits for the end of the client's previous one", "[game][battle]")
{
	World world;
	world.start();
	BattlePeer& client = world.client(0);
	client.battle.ending(battle_victory);
	world.host->battle.ended();
	client.game.can_start = false; // still on its victory screen
	world.host->battle.host_starting(world.params);
	world.star.deliver();
	world.run(3);
	CHECK(client.game.started.size() == 1);

	client.battle.ended();
	CHECK(client.battle.active()); // the host's battle 2, not started here yet
	client.game.can_start = true;
	world.run();
	REQUIRE(client.game.started.size() == 2);
	CHECK(client.battle.view().battle == 2);
	CHECK(world.out_of_step == 0);
}

TEST_CASE("the host drops a client that is no longer in its game", "[game][battle]")
{
	World world;
	world.start();
	world.turn(lune);
	CHECK_FALSE(world.host->battle.player_choice(lune));
	world.in_game.clear(); // it asked for the host's game again
	world.run();
	CHECK(world.host->peer.replicator.authority().owner(lune) == net::host_player);
	CHECK(world.host->game.reopened == 1);
}

TEST_CASE("the barrier waits for every machine, and every machine starts the host's character", "[game][battle]")
{
	World world;
	world.start();
	world.host->battle.turn_requested();
	world.run(3);
	CHECK(world.host->game.next_turns == 0); // the client is not ready yet

	world.client(0).game.turn_character = lune; // the client's own game would pick another
	world.client(0).battle.turn_requested();
	world.star.deliver();
	world.run(2);
	CHECK(world.host->game.next_turns == 1);
	CHECK(world.client(0).game.next_turns == 1);
	CHECK(world.client(0).game.taken == std::vector{ frey });
	CHECK(world.client(0).battle.view().counts.turn_differences == 1);
	CHECK(world.client(0).battle.view().turn == 1);
	CHECK(world.host->battle.view().turn == 1);
}

TEST_CASE(
	"a turn started inside another reaches the client with it, and the next barrier still opens", "[game][battle]")
{
	World world;
	world.start();
	for (BattlePeer* peer : world.everyone())
	{
		peer->game.nested_character = lune;
	}
	world.turn(frey);
	CHECK(world.client(0).game.taken == std::vector{ frey, lune });
	CHECK(world.client(0).battle.view().turn == 2);
	CHECK(world.host->battle.view().turn == 2);

	world.turn(frey);
	CHECK(world.client(0).game.next_turns == 2);
	CHECK(world.client(0).battle.view().turn == 3);
	CHECK(world.client(0).battle.view().counts.turn_differences == 0);
}

TEST_CASE("the host compares every client's battle state at the barrier", "[game][battle]")
{
	World world;
	world.start();
	const auto differences = [&]
	{
		return world.host->battle.view().counts.state_differences;
	};

	SECTION("an equal state is quiet")
	{
		world.turn(frey);
		world.turn(lune);
		CHECK(differences() == 0);
	}
	SECTION("a differing one is logged with its fields")
	{
		world.client(0).game.states[1].hp = 0;
		world.client(0).game.states[1].dead = true;
		world.turn(frey);
		CHECK(differences() == 1);
		const std::string text = world.host->battle.view().state_difference;
		CHECK(text.find("turn 1") != std::string::npos);
		CHECK(text.find("Lune HP 80 here, 0 there, dead false here, true there") != std::string::npos);
		CHECK(text.find("Frey") == std::string::npos);
	}
	SECTION("buffs in another order are the same; a missing character is not")
	{
		auto& client_states = world.client(0).game.states;
		client_states[2].buffs.insert(client_states[2].buffs.begin(), { "BP_BattleBuff_Stun_C", {}, 1, 1 });
		world.host->game.states[2].buffs.push_back({ "BP_BattleBuff_Stun_C", {}, 1, 1 });
		client_states.erase(client_states.begin());
		world.turn(frey);
		CHECK(differences() == 1);
		const std::string text = world.host->battle.view().state_difference;
		CHECK(text.find("Frey not in the battle there") != std::string::npos);
		CHECK(text.find("buffs") == std::string::npos);
	}
	SECTION("a client's state that comes before the host's own is compared once the host's is taken")
	{
		world.client(0).game.states[0].ap = 5;
		world.client(0).battle.turn_requested();
		world.star.deliver();
		world.run();
		CHECK(differences() == 0);
		world.host->battle.turn_requested();
		CHECK(differences() == 1);
		CHECK(world.host->battle.view().state_difference.find("Frey AP 3 here, 5 there") != std::string::npos);
	}
}

TEST_CASE("the state names a hero's mechanic values and the gradient gauge", "[game][battle]")
{
	World world;
	world.start();
	world.client(0).game.states[1].mechanic = { { "StainQueue[0]", 2 } };
	world.host->game.states[1].mechanic = { { "StainQueue[0]", 1 } };
	world.client(0).game.charges = 3;
	world.turn(frey);
	const std::string text = world.host->battle.view().state_difference;
	CHECK(text.find("Lune StainQueue[0] 1 here, 2 there") != std::string::npos);
	CHECK(text.find("the gradient gauge 0 charges") != std::string::npos);
	CHECK(text.find("Burn") == std::string::npos);
}

TEST_CASE("a client's differing battle state is repaired at the barrier, before the turn", "[game][battle]")
{
	World world;
	world.start();
	BattlePeer& client = world.client(0);
	client.game.states[1].hp = 0;
	client.game.states[1].dead = true;
	client.game.charges = 2;

	SECTION("repaired: the host's state is written there, then the turn starts")
	{
		world.turn(frey);
		REQUIRE(client.game.repairs.size() == 1);
		CHECK(client.game.states == world.host->game.states);
		CHECK(client.game.charges == 0);
		CHECK(client.game.events == std::vector<std::string>{ "repair", "turn" });
		CHECK(client.battle.view().counts.repairs == 1);
		CHECK(client.battle.view().repair.find("Lune HP 0 here, 80 there") != std::string::npos);
		CHECK(world.host->battle.view().repair.find("player 1") != std::string::npos);
		CHECK(world.out_of_step == 0);
		world.turn(lune);
		CHECK(client.game.repairs.size() == 1); // equal now: no repair
	}
	SECTION("a field the repair cannot write puts the client out of step")
	{
		client.game.repair_works = false;
		world.turn(frey);
		CHECK(client.game.repairs.size() == 1);
		CHECK(world.out_of_step == 1);
	}
	SECTION("a character in one state only cannot be repaired")
	{
		client.game.states.erase(client.game.states.begin() + 1);
		world.turn(frey);
		CHECK(client.game.repairs.empty());
		CHECK(world.out_of_step == 1);
	}
	SECTION("an enemy dead here and alive on the host cannot be repaired: the game brings none back")
	{
		client.game.states[2] = { goblu, 0, 0, 0, 0, true, {}, {} };
		world.turn(frey);
		CHECK(client.game.repairs.empty());
		CHECK(world.out_of_step == 1);
	}
	SECTION("an enemy alive here and dead on the host dies here")
	{
		world.host->game.states[2] = { goblu, 0, 0, 0, 0, true, {}, {} };
		world.turn(frey);
		REQUIRE(client.game.repairs.size() == 1);
		CHECK(client.game.states[2].dead);
		CHECK(world.out_of_step == 0);
	}
}

TEST_CASE("large buff lists keep the guest in control and repair before the next turn", "[game][battle]")
{
	const int count = GENERATE(64, 65, 255, 256, 600);
	World world;
	world.start();
	auto& host = *world.host;
	auto& guest = world.client(0);
	auto& buffs = host.game.states[1].buffs;
	for (int i = 0; i < count; ++i)
	{
		buffs.push_back(
			{ std::format("/Game/Buffs/Buff_{:04}.Buff_{:04}_C", i, i), i % 2 == 0 ? frey : lune, i % 5 - 1, i + 1 });
	}
	guest.game.states = host.game.states;
	std::ranges::reverse(guest.game.states[1].buffs);
	world.turn(lune);
	REQUIRE(guest.battle.view().turn == 1);
	CHECK(guest.battle.controls(lune));
	CHECK(host.battle.view().counts.state_differences == 0);
	CHECK(guest.game.repairs.empty());

	guest.game.states[1].buffs.front().stacks = 1;
	world.turn(frey);
	REQUIRE(guest.game.repairs.size() == 1);
	CHECK(guest.game.states == host.game.states);
	CHECK(guest.game.events == std::vector<std::string>{ "turn", "repair", "turn" });
	CHECK(guest.battle.controls(lune));
	CHECK(world.out_of_step == 0);
}

TEST_CASE("a large battle state crosses the reliable message limit without losing buffs", "[game][battle]")
{
	World world(2);
	world.start();
	auto& host = *world.host;
	auto& guest = world.client(0);
	auto& other = world.client(1);
	auto& buffs = host.game.states[1].buffs;
	for (int i = 0; i < 600; ++i)
	{
		buffs.push_back({ std::format("/Game/{}/Buff_{:04}.Buff_{:04}_C", std::string(260, 'a'), i, i), lune, 3, 1 });
	}
	other.game.states = host.game.states;
	guest.game.states = host.game.states;
	guest.game.states[1].buffs.pop_back();
	guest.battle.turn_requested();
	other.battle.turn_requested();
	auto& packets = world.star.wires.packets;
	REQUIRE(packets.size() > 2);
	CHECK(std::ranges::all_of(packets,
		[](const auto& packet)
		{
			return packet.data.size() <= net::max_reliable_message && wire::decode(packet.data).has_value();
		}));
	// Interleave the guests' requests without changing either guest's own order.
	const auto first_other = std::ranges::find(packets, other.peer.id, &e33::tests::Packet::from);
	REQUIRE(first_other != packets.end());
	std::rotate(packets.begin() + 1, first_other, first_other + 1);
	world.star.deliver();
	host.battle.turn_requested();
	world.run(2);
	CHECK(guest.game.states == host.game.states);
	CHECK(guest.game.events == std::vector<std::string>{ "repair", "turn" });
	CHECK(other.game.events == std::vector<std::string>{ "turn" });
	CHECK(guest.battle.controls(lune));
	CHECK(world.out_of_step == 0);
}

TEST_CASE("an incomplete battle state cannot open the barrier or apply a partial repair", "[game][battle]")
{
	World world;
	world.start();
	auto& host = *world.host;
	auto& guest = world.client(0);
	host.game.states[1].buffs.resize(600, { std::string(160, 'b'), lune, 3, 1 });
	guest.game.states = host.game.states;
	guest.game.states[1].hp = 50;
	host.battle.turn_requested();
	guest.battle.turn_requested();
	auto& packets = world.star.wires.packets;
	REQUIRE(packets.size() == 2);
	const auto last = std::move(packets.back());
	packets.pop_back();
	world.star.deliver();
	world.run();
	CHECK(host.game.next_turns == 0);
	CHECK(host.battle.view().ready.empty());
	CHECK(guest.game.repairs.empty());
	host.peer.replicator.message(last.from, last.data);
	CHECK(host.battle.view().ready == std::vector<net::PlayerId>{ 1 });
	CHECK(host.battle.view().counts.state_differences == 1);
	REQUIRE(packets.size() == 2);
	SECTION("a missing final repair part")
	{
		packets.pop_back();
	}
	SECTION("a truncated final repair part")
	{
		packets.back().data.pop_back();
	}
	SECTION("a repair part from another turn")
	{
		packets.back().data[7 + sizeof(std::uint32_t)] = std::byte{ 2 };
	}
	world.star.deliver();
	world.run(2);
	CHECK(guest.game.repairs.empty());
	CHECK(guest.game.next_turns == 0);
	CHECK(world.out_of_step == 1);
}

TEST_CASE("invalid buff counts and oversized states never send a partial ready request", "[game][battle]")
{
	World world;
	world.start();
	auto& host = *world.host;
	auto& guest = world.client(0);
	auto& packets = world.star.wires.packets;
	SECTION("a count larger than the available bytes")
	{
		guest.battle.turn_requested();
		REQUIRE(packets.size() == 1);
		auto& bytes = packets.front().data;
		// First character's buff count after the request header, state header, character count and stats.
		constexpr std::size_t count = 3 + 16 + 1 + net_id_size + 2 * sizeof(double) + 3;
		REQUIRE(bytes.size() > count + 1);
		bytes[count] = std::byte{ 0xff };
		bytes[count + 1] = std::byte{ 0x7f };
		world.star.deliver();
		host.battle.turn_requested();
		world.run();
		CHECK(host.battle.view().ready.empty());
		CHECK(host.game.next_turns == 0);
	}
	SECTION("a guest state larger than the assembly limit")
	{
		guest.game.states[1].buffs.resize(1100, { std::string(1024, 'b'), lune, 1, 1 });
		guest.battle.turn_requested();
		CHECK(packets.empty());
		CHECK(world.out_of_step == 1);
	}
	SECTION("the host cannot encode a repair")
	{
		host.game.states[1].buffs.push_back({ std::string(1025, 'b'), lune, 1, 1 });
		world.turn(lune);
		CHECK(guest.game.repairs.empty());
		CHECK(guest.game.next_turns == 0);
		CHECK(world.out_of_step == 1);
	}
}

TEST_CASE("a client that never gets ready is given up", "[game][battle]")
{
	World world;
	world.start();
	world.host->battle.turn_requested();
	world.run(1, Battle::ready_give_up_us);
	CHECK(world.host->game.next_turns == 1);
	CHECK(world.host->peer.replicator.authority().owner(lune) == net::host_player);
}

// Two heroes for three players: the second client controls none, a watcher
void two_heroes(World& world)
{
	for (BattlePeer* peer : world.everyone())
	{
		peer->game.party = { { frey, "Frey" }, { lune, "Lune" } };
	}
}

TEST_CASE(
	"a member that controls no hero holds no barrier and is never given up; given one, it is from the next barrier",
	"[game][battle]")
{
	World world(2);
	two_heroes(world);
	world.start();
	const auto& authority = world.host->peer.replicator.authority();
	REQUIRE(authority.owner(lune) == 1);
	CHECK(world.host->battle.has_hero(1));
	CHECK_FALSE(world.host->battle.has_hero(2));

	// The watcher's battle is behind by its load: the first turn starts without its ready
	world.host->battle.turn_requested();
	world.client(0).battle.turn_requested();
	world.star.deliver();
	world.run(2);
	CHECK(world.host->game.next_turns == 1);
	CHECK(world.client(0).game.next_turns == 1);
	CHECK(world.client(1).game.next_turns == 0);

	// The wait shows the player alone, and the watcher is not given up however long it takes
	world.host->battle.turn_requested();
	world.run(1, Battle::waiting_shown_us);
	CHECK(world.host->battle.view().waiting_for == std::optional<std::uint8_t>{ 1 });
	world.client(0).battle.turn_requested();
	world.star.deliver();
	world.run(1, Battle::ready_give_up_us);
	CHECK(world.host->game.next_turns == 2);
	CHECK(world.host->battle.players() == std::vector<net::PlayerId>{ 0, 1, 2 });

	// Its own game starts each of the host's turns as it gets there
	world.client(1).battle.turn_requested();
	world.star.deliver();
	world.run(2);
	world.client(1).battle.turn_requested();
	world.star.deliver();
	world.run(2);
	CHECK(world.client(1).game.next_turns == 2);
	CHECK(world.client(1).battle.view().turn == 2);

	SECTION("given a hero, it is waited for from the next barrier on, once behind by its load")
	{
		world.owners["Lune"] = 2;
		world.host->battle.owners_changed();
		world.host->battle.turn_requested();
		world.client(0).battle.turn_requested();
		world.star.deliver();
		world.run(2);
		CHECK(world.host->game.next_turns == 3);
		CHECK(authority.owner(lune) == 2);
		CHECK(world.client(1).battle.controls(lune));

		// Now the first client has none and the second holds the barrier: its ready for turn 3, then for turn 4
		world.host->battle.turn_requested();
		world.client(1).battle.turn_requested();
		world.star.deliver();
		world.run(2);
		CHECK(world.host->game.next_turns == 3);
		CHECK(world.client(1).game.next_turns == 3);
		world.client(1).battle.turn_requested();
		world.star.deliver();
		world.run(2);
		CHECK(world.host->game.next_turns == 4);
	}
}

TEST_CASE("the owner's action runs at once there and once on the others, in its turn", "[game][battle]")
{
	World world;
	world.start();
	world.turn(lune); // the client's hero
	const Action attack{ lune, 1, "Attack", { goblu }, false };

	// The host reached the hero's choice; the wheel stays closed there
	CHECK_FALSE(world.host->battle.player_choice(lune));
	CHECK(world.client(0).battle.player_choice(lune));
	world.client(0).battle.chose(attack);
	world.star.deliver();
	world.run();
	CHECK(world.client(0).game.actions.empty());
	REQUIRE(world.host->game.actions.size() == 1);
	CHECK(world.host->game.actions[0] == attack);
	world.run(3);
	CHECK(world.host->game.actions.size() == 1);

	SECTION("an action that arrives before its turn starts waits for it")
	{
		World early;
		early.start();
		early.turn(frey);
		const Action skip{ frey, action_skip_turn, "", {}, false };
		early.host->battle.chose(skip);
		early.star.deliver();
		early.run();
		CHECK(early.client(0).game.actions.empty()); // its hero's choice is not reached there yet
		CHECK_FALSE(early.client(0).battle.player_choice(frey));
		early.run();
		REQUIRE(early.client(0).game.actions.size() == 1);
		CHECK(early.client(0).game.actions[0] == skip);
	}
}

TEST_CASE(
	"the owner's stances reach the others once their turn reaches the choice, before the action", "[game][battle]")
{
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	CHECK(owner.battle.player_choice(lune));
	owner.battle.stance(lune, Stance::choose_skill);
	owner.battle.stance(lune, Stance::start_targeting);
	owner.battle.chose(Action{ lune, 5, "Skill_Electrify", { goblu }, false });
	world.star.deliver();
	world.run();
	CHECK(world.host->game.stances.empty()); // its turn has not reached the choice yet

	CHECK_FALSE(world.host->battle.player_choice(lune));
	world.run();
	CHECK(world.host->game.stances
		  == std::vector{ std::pair{ lune, Stance::choose_skill }, std::pair{ lune, Stance::start_targeting } });
	CHECK(world.host->game.actions.size() == 1);
	CHECK(owner.game.stances.empty());

	world.host->battle.stance(lune, Stance::stop_skill); // not the host's hero: nothing
	world.star.deliver();
	world.run();
	CHECK(owner.game.stances.empty());
}

TEST_CASE("a player who leaves while choosing gives the choice to the host", "[game][battle]")
{
	World world;
	world.start();
	world.turn(lune);
	CHECK_FALSE(world.host->battle.player_choice(lune));

	SECTION("no action came: the host's wheel opens")
	{
		world.star.host.replicator.player_left(1);
		CHECK(world.host->game.reopened == 1);
		CHECK(world.host->battle.controls(lune));
	}
	SECTION("its action came: it runs, no wheel")
	{
		world.client(0).battle.chose(Action{ lune, action_flee, "", {}, false });
		world.star.deliver();
		world.star.host.replicator.player_left(1);
		CHECK(world.host->game.reopened == 0);
		world.run();
		REQUIRE(world.host->game.actions.size() == 1);
		CHECK(world.host->game.actions[0].type == action_flee);
		CHECK(actions_manager_action(action_flee));
	}
}

TEST_CASE("an enemy acts with the host's choice at the host's time", "[game][battle]")
{
	World world;
	world.start();
	world.turn(goblu);
	world.host->battle.enemy_skill(goblu, "Skill_FlowerP2");
	world.client(0).battle.ai_acting(goblu);
	world.client(0).battle.enemy_skill(goblu, "Skill_Other"); // its own AI picked another
	world.star.deliver();
	world.run();
	CHECK(world.client(0).game.enemy_skills.empty()); // not yet at the host's time
	CHECK(world.client(0).battle.view().counts.enemy_differences == 1);
	world.run(5);
	REQUIRE(world.host->game.enemy_skills.size() == 1);
	REQUIRE(world.client(0).game.enemy_skills.size() == 1);
	CHECK(world.client(0).game.enemy_skills[0] == std::pair{ goblu, std::string("Skill_FlowerP2") });
}

TEST_CASE("an enemy's action past its time runs on a client at once, when its turn gets there", "[game][battle]")
{
	World world;
	world.start();
	world.turn(goblu);
	world.host->battle.enemy_skill(goblu, "Skill_FlowerP2");
	world.star.deliver();
	// The client's own AI never picks: the host waits for it only so long
	world.run(static_cast<int>(Battle::enemy_wait_give_up_us / 16'000) - 1);
	CHECK(world.host->game.enemy_skills.empty());
	world.run(8);
	REQUIRE(world.host->game.enemy_skills.size() == 1);
	CHECK(world.host->battle.view().counts.enemy_waits == 1);
	CHECK(world.host->battle.view().counts.enemy_waits_given_up == 1);
	CHECK(world.client(0).game.enemy_skills.empty());
	world.client(0).battle.ai_acting(goblu);
	world.run();
	CHECK(world.client(0).game.enemy_skills.size() == 1);
}

TEST_CASE("the host sends an enemy's choice once every client's own AI has made it", "[game][battle]")
{
	World world(2);
	world.start();
	world.turn(goblu);
	world.host->battle.enemy_skill(goblu, "Skill_FlowerP2");
	world.run(10); // past the time it would have had at the host's pick
	CHECK(world.host->game.enemy_skills.empty());

	world.client(0).battle.ai_acting(goblu);
	world.client(0).battle.enemy_skill(goblu, "Skill_FlowerP2");
	world.star.deliver();
	world.run(10);
	CHECK(world.host->game.enemy_skills.empty()); // the other client's AI is not there yet
	CHECK(world.client(0).game.enemy_skills.empty());

	SECTION("the last client's pick sends it, and every machine runs it at the same host time")
	{
		world.client(1).battle.ai_acting(goblu);
		world.client(1).battle.enemy_skill(goblu, "Skill_FlowerP2");
		world.star.deliver();
		world.run();
		CHECK(world.host->game.enemy_skills.empty());
		world.run(5);
		CHECK(world.host->game.enemy_skills.size() == 1);
		CHECK(world.client(0).game.enemy_skills.size() == 1);
		CHECK(world.client(1).game.enemy_skills.size() == 1);
		CHECK(world.host->battle.view().counts.enemy_waits == 1);
		CHECK(world.host->battle.view().counts.enemy_waits_given_up == 0);
	}
	SECTION("a client that leaves is not waited for")
	{
		world.star.host.replicator.player_left(2);
		world.run(6);
		CHECK(world.host->game.enemy_skills.size() == 1);
		CHECK(world.client(0).game.enemy_skills.size() == 1);
		CHECK(world.host->battle.view().counts.enemy_waits_given_up == 0);
	}
}

TEST_CASE("an enemy's choice waits for no member that controls no hero, which runs it once its own AI gets there",
	"[game][battle]")
{
	World world(2);
	two_heroes(world);
	world.start();
	world.turn(goblu);
	world.host->battle.enemy_skill(goblu, "Skill_FlowerP2");
	world.run(2);
	CHECK(world.host->game.enemy_skills.empty()); // the player's own AI is not there yet

	world.client(0).battle.ai_acting(goblu);
	world.client(0).battle.enemy_skill(goblu, "Skill_FlowerP2");
	world.star.deliver();
	world.run(5);
	CHECK(world.host->game.enemy_skills.size() == 1);
	CHECK(world.client(0).game.enemy_skills.size() == 1);
	CHECK(world.host->battle.view().counts.enemy_waits_given_up == 0);

	CHECK(world.client(1).game.enemy_skills.empty());
	world.client(1).battle.ai_acting(goblu);
	world.run();
	CHECK(world.client(1).game.enemy_skills.size() == 1);
}

TEST_CASE("an enemy's choice the clients' own AI made first goes at the host's pick", "[game][battle]")
{
	World world;
	world.start();
	world.turn(goblu);
	world.client(0).battle.ai_acting(goblu);
	world.client(0).battle.enemy_skill(goblu, "Skill_FlowerP2");
	world.star.deliver();
	world.run();

	SECTION("the same call")
	{
		world.host->battle.enemy_skill(goblu, "Skill_FlowerP2");
		world.star.deliver();
		world.run(5);
		CHECK(world.host->game.enemy_skills.size() == 1);
		CHECK(world.client(0).game.enemy_skills.size() == 1);
		CHECK(world.host->battle.view().counts.enemy_waits == 0);
	}
	SECTION("a pick of an earlier turn counts for nothing")
	{
		world.turn(goblu);
		world.host->battle.enemy_skill(goblu, "Skill_FlowerP2");
		world.run(10);
		CHECK(world.host->game.enemy_skills.empty());
		CHECK(world.host->battle.view().counts.enemy_waits == 1);
	}
}

TEST_CASE("an enemy's hit waits for the other owner's defense", "[game][battle]")
{
	World world;
	world.start();
	world.turn(goblu);
	const std::vector<NetId> touched{ frey, lune };

	// The host is there first: Lune is the client's. Frey jumps at the hit, which lands here only when the client's
	// guard comes, after the jump: the host's own guard from the hit goes on with the client's
	const auto host_hit = world.host->battle.hit(goblu, touched, { jumping(frey) });
	CHECK_FALSE(host_hit);
	world.run();
	CHECK(world.host->game.released.empty());

	const auto client_hit = world.client(0).battle.hit(goblu, touched, { parrying(lune) });
	REQUIRE(client_hit); // the host's defense is there already
	CHECK(client_hit->guards == std::vector{ jumping(frey) });
	world.star.deliver();
	world.run();
	REQUIRE(world.host->game.released.size() == 1);
	CHECK(world.host->game.released[0].guards == std::vector{ jumping(frey), parrying(lune) });
	CHECK(world.host->game.released[0].cleared.empty());

	SECTION("no hold when every touched hero is this machine's")
	{
		CHECK(world.host->battle.hit(goblu, std::vector{ frey }, { Guard{ frey, 0, 0, 0 } }));
	}
	SECTION("an owner whose heroes are all dead still answers: a hit can touch a hero an earlier one killed")
	{
		CHECK_FALSE(world.host->battle.hit(goblu, touched, { Guard{ frey, 0, 0, 0 } }));
		world.run();
		CHECK(world.client(0).battle.hit(goblu, touched, {}));
		world.star.deliver();
		world.run();
		REQUIRE(world.host->game.released.size() == 2);
		CHECK(world.host->game.released[1].guards == std::vector{ Guard{ frey, 0, 0, 0 } });
		CHECK(world.host->game.released[1].cleared == std::vector{ lune });
	}
	SECTION("no timeout: the host waits, and gives up an owner silent for 20 s")
	{
		CHECK_FALSE(world.host->battle.hit(goblu, touched, { Guard{ frey, 0, 0, 0 } }));
		world.run(1, 500'000);
		CHECK(world.host->game.released.size() == 1);
		world.run(1, Battle::hold_give_up_us);
		world.run();
		CHECK(world.host->game.released.size() == 2);
		CHECK(world.host->peer.replicator.authority().owner(lune) == net::host_player);
		CHECK(world.out_of_step == 0);
	}
	SECTION("a client that waits 20 s for the host is out of step")
	{
		CHECK_FALSE(world.client(0).battle.hit(goblu, touched, { parrying(lune) }));
		world.run(1, Battle::hold_give_up_us);
		CHECK(world.out_of_step == 1);
		CHECK_FALSE(world.client(0).battle.active());
	}
	SECTION("a leaving owner ends the wait")
	{
		CHECK_FALSE(world.host->battle.hit(goblu, touched, { Guard{ frey, 0, 0, 0 } }));
		world.star.host.replicator.player_left(1);
		world.run();
		CHECK(world.host->game.released.size() == 2);
	}
}

TEST_CASE("an enemy's sequence: its followers play it at half the rate until they trail its decider by the frames on a "
		  "guard's way, then find its guard at their hit",
	"[game][battle]")
{
	World world(2);
	world.start();
	world.turn(goblu);
	BattlePeer& decider = world.client(0); // Lune's
	BattlePeer& host = *world.host;
	BattlePeer& third = world.client(1);
	const std::vector<NetId> touched{ lune };

	// A follower sends nothing; the decider's start goes to the host, whose network thread forwards it
	const std::size_t sent = world.star.wires.packets.size();
	host.battle.sequence_started(goblu, touched);
	third.battle.sequence_started(goblu, touched);
	CHECK(world.star.wires.packets.size() == sent);
	decider.battle.sequence_started(goblu, touched);
	CHECK(world.star.wires.packets.size() == sent + 1);

	CHECK(decider.game.rates.empty());
	CHECK(decider.battle.view().counts.trails == 0);
	for (BattlePeer* follower : { &host, &third })
	{
		CHECK(follower->game.rates == std::vector{ std::pair{ goblu, Battle::trail_rate } });
		CHECK(follower->battle.view().counts.trails == 1);
		CHECK_FALSE(follower->battle.view().trail.empty());
	}

	// Each run is a 16 ms frame. Both have the start in the first run's delivery, the third through the host's forward
	// with no host tick on its way: 16 ms after its own, plus the decider's frame and its own, 48 ms of lag at half the
	// rate
	std::map<BattlePeer*, int> caught_up;
	for (int run = 1; run <= 20; ++run)
	{
		world.run();
		for (BattlePeer* follower : { &host, &third })
		{
			if (follower->game.rates.size() == 2 && !caught_up.contains(follower))
			{
				caught_up[follower] = run;
			}
		}
	}
	CHECK(caught_up[&host] == 6);
	CHECK(caught_up[&third] == 6);
	for (BattlePeer* follower : { &host, &third })
	{
		CHECK(follower->game.rates.back() == std::pair{ goblu, 1.0f });
		CHECK(follower->battle.view().trail.empty());
	}

	CHECK(decider.battle.hit(goblu, touched, { parrying(lune) }));
	world.star.deliver();
	for (BattlePeer* follower : { &host, &third })
	{
		const auto released = follower->battle.hit(goblu, touched, {});
		REQUIRE(released);
		CHECK(released->guards == std::vector{ parrying(lune) });
		CHECK(follower->battle.view().counts.holds == 0);
	}
}

TEST_CASE(
	"a sequence whose decider's start came first by the lead is not slowed; the starts are numbered anew each turn",
	"[game][battle]")
{
	World world(2);
	world.start();
	world.turn(goblu);
	const std::vector<NetId> touched{ lune };
	world.client(0).battle.sequence_started(goblu, touched);
	world.run(10);
	world.client(0).battle.sequence_started(goblu, touched);
	world.run(10);
	for (BattlePeer* follower : { world.host.get(), &world.client(1) })
	{
		// The first start is long here: the follower's own first trails it at once
		follower->battle.sequence_started(goblu, touched);
		follower->battle.sequence_started(goblu, touched);
		CHECK(follower->game.rates.empty());
		CHECK(follower->battle.view().counts.trails == 0);
	}

	world.turn(goblu);
	world.client(0).battle.sequence_started(goblu, touched);
	world.run(10);
	world.host->battle.sequence_started(goblu, touched);
	CHECK(world.host->game.rates.empty());
	// Another sequence than the decider's waits for its start
	world.host->battle.sequence_started(goblu, touched);
	CHECK(world.host->game.rates == std::vector{ std::pair{ goblu, Battle::trail_rate } });
}

TEST_CASE("a hero's skill: every machine but its owner's trails it; a hold, its sequence's end or its turn's end ends "
		  "the trail",
	"[game][battle]")
{
	World world(2);
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& host = *world.host;
	BattlePeer& third = world.client(1);
	// The skill's targets do not count: Lune's owner decides
	const std::vector<NetId> targets{ goblu };
	owner.battle.sequence_started(lune, targets);
	host.battle.sequence_started(lune, targets);
	third.battle.sequence_started(lune, targets);
	CHECK(owner.game.rates.empty());
	CHECK(host.game.rates == std::vector{ std::pair{ lune, Battle::trail_rate } });
	CHECK(third.game.rates == std::vector{ std::pair{ lune, Battle::trail_rate } });

	SECTION("a hit held before the follower trails ends it, its sequence at rate 1 before the hold")
	{
		CHECK_FALSE(host.battle.hero_hit(lune, 0));
		CHECK(host.game.rates.back() == std::pair{ lune, 1.0f });
		CHECK(host.battle.view().trail.empty());
		CHECK(host.battle.view().counts.holds == 1);
		CHECK(host.battle.view().counts.follower_holds == 1);
		CHECK(host.battle.view().counts.decider_holds == 0);
		CHECK(third.game.rates.size() == 1);
	}
	SECTION("its sequence's end ends it with no rate set: the next sequence is another")
	{
		host.battle.sequence_ended(lune);
		CHECK(host.game.rates.size() == 1);
		CHECK(host.battle.view().trail.empty());
	}
	SECTION("the turn's end ends it")
	{
		world.turn(goblu);
		CHECK(host.game.rates.back() == std::pair{ lune, 1.0f });
		CHECK(third.game.rates.back() == std::pair{ lune, 1.0f });
	}
	SECTION("another character's sequence than the current one's is not followed")
	{
		host.battle.sequence_ended(lune);
		host.battle.sequence_started(frey, targets); // a counter
		CHECK(host.game.rates.size() == 1);
	}
}

TEST_CASE("a watcher follows every sequence; a decider's leave ends the wait for it", "[game][battle]")
{
	World world(2);
	for (BattlePeer* peer : world.everyone())
	{
		peer->game.party = { { frey, "Frey" }, { lune, "Lune" } };
	}
	world.start();
	world.turn(goblu);
	BattlePeer& watcher = world.client(1);
	REQUIRE_FALSE(watcher.battle.has_hero(2));
	const std::vector<NetId> touched{ frey, lune };
	world.host->battle.sequence_started(goblu, touched);
	watcher.battle.sequence_started(goblu, touched);
	CHECK(world.host->game.rates.empty());
	CHECK(watcher.game.rates == std::vector{ std::pair{ goblu, Battle::trail_rate } });

	// The host's start came, Lune's owner's never does; the host's grant of Lune tells the watcher it left
	world.run(20);
	CHECK(watcher.game.rates.size() == 1);
	world.star.host.replicator.player_left(1);
	world.star.deliver();
	world.run();
	CHECK(watcher.game.rates.back() == std::pair{ goblu, 1.0f });
}

TEST_CASE("a hit on heroes of two players holds on each of their machines as their decider's; a follower's own hero "
		  "targeted later ends its trail",
	"[game][battle]")
{
	World world(2);
	world.start();
	world.turn(goblu);
	BattlePeer& host = *world.host;
	BattlePeer& third = world.client(1); // Maelle's

	host.battle.sequence_started(goblu, std::vector{ frey, lune });
	world.client(0).battle.sequence_started(goblu, std::vector{ frey, lune });
	third.battle.sequence_started(goblu, std::vector{ frey, lune });
	CHECK(host.game.rates.empty());
	CHECK_FALSE(host.battle.hit(goblu, std::vector{ frey, lune }, { parrying(frey) }));
	CHECK(host.battle.view().counts.decider_holds == 1);
	CHECK(host.battle.view().counts.follower_holds == 0);

	REQUIRE(third.game.rates.size() == 1);
	CHECK(third.battle.hit(goblu, std::vector{ maelle }, { parrying(maelle) }));
	CHECK(third.game.rates.back() == std::pair{ goblu, 1.0f });
	CHECK(third.battle.view().trail.empty());
}

TEST_CASE("a projectile's hit holds like the others, counted in the attacker's ordinal", "[game][battle]")
{
	World world;
	world.start();
	world.turn(goblu);
	CHECK_FALSE(world.host->battle.hit(goblu, std::vector{ lune }, {}, HoldPoint::projectile));
	CHECK(world.host->battle.view().counts.projectile_holds == 1);
	CHECK(world.host->battle.view().hold.find("hit 1 (projectile)") != std::string::npos);
	REQUIRE(world.client(0).battle.hit(goblu, std::vector{ lune }, { parrying(lune) }, HoldPoint::projectile));
	world.star.deliver();
	world.run();
	REQUIRE(world.host->game.released.size() == 1);
	CHECK(world.host->game.released[0].guards == std::vector{ parrying(lune) });
	CHECK_FALSE(world.host->battle.hit(goblu, std::vector{ lune }, {}));
	CHECK(world.host->battle.view().hold.find("hit 2") != std::string::npos);
}

TEST_CASE("a hit from the attacker's own flow holds like the others, counted with them", "[game][battle]")
{
	World world;
	world.start();
	world.turn(goblu);
	CHECK_FALSE(world.host->battle.hit(goblu, std::vector{ lune }, {}, HoldPoint::flow));
	CHECK(world.host->battle.view().counts.flow_holds == 1);
	CHECK(world.host->battle.view().hold.find("hit 1 (flow)") != std::string::npos);
	REQUIRE(world.client(0).battle.hit(goblu, std::vector{ lune }, { parrying(lune) }, HoldPoint::flow));
	world.star.deliver();
	world.run();
	REQUIRE(world.host->game.released.size() == 1);
	CHECK(world.host->game.released[0].guards == std::vector{ parrying(lune) });
	CHECK_FALSE(world.host->battle.hit(goblu, std::vector{ lune }, {}));
	CHECK(world.host->battle.view().hold.find("hit 2") != std::string::npos);
}

TEST_CASE("an attacker's code its latent actions resume while its hit is held waits behind the hit, in order",
	"[game][battle]")
{
	// The Luster's Unleash Fury: its next part's dash and target come from latent actions of its own, not from the hit
	World world;
	world.start();
	world.turn(goblu);
	const std::wstring graph = L"ExecuteUbergraph_BP_EnemyBattle_Luster";
	FakeBattleGame& host = world.host->game;
	CHECK_FALSE(world.host->battle.hit(goblu, std::vector{ lune }, {}, HoldPoint::flow));
	CHECK(world.host->battle.defer_entry(goblu, graph, 360)); // the dash's poll, which takes the next target
	CHECK(world.host->battle.defer_entry(goblu, graph, 3176)); // the next part's start
	CHECK_FALSE(world.host->battle.defer_entry(frey, graph, 360)); // no hit of its held
	CHECK(world.host->battle.view().counts.entries_deferred == 2);
	world.run();
	CHECK(host.entries_run.empty());

	SECTION("they run after the hit, in the order they came")
	{
		REQUIRE(world.client(0).battle.hit(goblu, std::vector{ lune }, { parrying(lune) }, HoldPoint::flow));
		world.star.deliver();
		world.run();
		REQUIRE(host.released.size() == 1);
		CHECK(host.entries_run == std::vector<FakeBattleGame::EntryRun>{ { graph, 360, 1 }, { graph, 3176, 1 } });
		CHECK_FALSE(world.host->battle.defer_entry(goblu, graph, 868)); // nothing held any more
	}
	SECTION("an entry that reaches the attacker's next hit holds it again, the rest behind it")
	{
		world.run();
		host.hit_entries = { 3839 };
		host.entry_targets = { lune };
		CHECK(world.host->battle.defer_entry(goblu, graph, 3839));
		REQUIRE(world.client(0).battle.hit(goblu, std::vector{ lune }, { parrying(lune) }, HoldPoint::flow));
		world.star.deliver();
		world.run();
		CHECK(host.entries_run
			  == std::vector<FakeBattleGame::EntryRun>{ { graph, 360, 1 }, { graph, 3176, 1 }, { graph, 3839, 1 } });
		CHECK(world.host->battle.view().hold.find("hit 2 (flow)") != std::string::npos);
		CHECK(world.host->battle.defer_entry(goblu, graph, 4434));
		REQUIRE(world.client(0).battle.hit(goblu, std::vector{ lune }, { parrying(lune) }, HoldPoint::flow));
		world.star.deliver();
		world.run();
		REQUIRE(host.released.size() == 2);
		REQUIRE(host.entries_run.size() == 4);
		CHECK(host.entries_run[3] == FakeBattleGame::EntryRun{ graph, 4434, 2 });
	}
	SECTION("a hold given up after 20 s lets them run too")
	{
		world.run(1, Battle::hold_give_up_us);
		world.run();
		REQUIRE(host.released.size() == 1);
		CHECK(host.entries_run.size() == 2);
	}
	SECTION("nothing waits on a machine where the hit went on at once")
	{
		REQUIRE(world.client(0).battle.hit(goblu, std::vector{ lune }, { parrying(lune) }, HoldPoint::flow));
		CHECK_FALSE(world.client(0).battle.defer_entry(goblu, graph, 360));
	}
}

TEST_CASE("a held attack's slow motion starts at its share of the rate and drifts a bounded time", "[game][battle]")
{
	CHECK(Battle::slow_factor(0) == Approx(Battle::slow_rate));
	// The session's holds: 20 to 33 ms at the median, 62 to 71 at p90, 137 to 165 at p99
	CHECK(Battle::slow_factor(30'000) > 0.2f);
	CHECK(Battle::slow_factor(70'000) > 0.15f);
	CHECK(Battle::slow_factor(165'000) > 0.1f);
	double drift_us = 0;
	float last = Battle::slow_rate;
	for (std::uint64_t at = 0; at < Battle::hold_give_up_us; at += 1'000)
	{
		const float factor = Battle::slow_factor(at);
		CHECK(factor <= last);
		last = factor;
		drift_us += factor * 1'000.0;
	}
	// The sum at each millisecond's start passes the decay's integral by less than a millisecond at the first rate
	CHECK(drift_us <= Battle::slow_rate * static_cast<double>(Battle::slow_decay_us + 1'000));
}

TEST_CASE("a held hit plays its attack on slowly until its guards come", "[game][battle]")
{
	World world;
	world.start();
	world.turn(goblu);
	FakeBattleGame& host = world.host->game;
	CHECK_FALSE(world.host->battle.hit(goblu, std::vector{ lune }, {}));
	world.run(3);
	REQUIRE(host.slows.size() == 3);
	for (std::size_t i = 0; i < host.slows.size(); ++i)
	{
		CHECK(host.slows[i].first == goblu);
		CHECK(host.slows[i].second == Approx(Battle::slow_factor(16'000 * (i + 1))));
	}
	CHECK(host.slows[2].second < host.slows[0].second);
	CHECK(host.slows[2].second > 0.0f);
	CHECK(world.host->battle.view().slow.find(" at ") != std::string::npos);

	// Released before the tick's slow motion: nothing slows the attack after its hit went on
	REQUIRE(world.client(0).battle.hit(goblu, std::vector{ lune }, { parrying(lune) }));
	world.star.deliver();
	world.run(3);
	CHECK(host.released.size() == 1);
	CHECK(host.slows.size() == 3);
	CHECK(world.host->battle.view().slow.empty());
	// Where it went on at once, nothing slowed
	CHECK(world.client(0).game.slows.empty());
}

TEST_CASE("what a held attack's slow motion reaches waits behind the hold, in order, the attack standing still",
	"[game][battle]")
{
	World world;
	world.start();
	world.turn(goblu);
	const std::wstring graph = L"ExecuteUbergraph_BP_EnemyBattle_Luster";
	FakeBattleGame& host = world.host->game;
	CHECK_FALSE(world.host->battle.hit(goblu, std::vector{ lune }, {}));
	CHECK(world.host->battle.defer_entry(goblu, graph, 360));
	world.run();
	REQUIRE(host.slows.size() == 1);
	CHECK(host.slows.back().second > 0.0f); // a latent resume is no keyframe: the sequence plays on
	CHECK(world.host->battle.defer_call(goblu, 1)); // its next hit's keyframe
	CHECK(world.host->battle.defer_call(goblu, 2)); // its sequence's end
	CHECK_FALSE(world.host->battle.defer_call(frey, 3)); // nothing of Frey's is held
	CHECK(world.host->battle.view().counts.calls_deferred == 2);
	world.run();
	CHECK(host.slows.back() == std::pair{ goblu, 0.0f });
	CHECK(world.host->battle.view().slow.find("standing still") != std::string::npos);
	CHECK(host.behind.empty());

	SECTION("they are made after the hit, in the order they came")
	{
		REQUIRE(world.client(0).battle.hit(goblu, std::vector{ lune }, { parrying(lune) }));
		world.star.deliver();
		world.run();
		REQUIRE(host.released.size() == 1);
		CHECK(host.behind == std::vector<std::string>{ "entry 360", "call 1", "call 2" });
		CHECK_FALSE(world.host->battle.defer_call(goblu, 4)); // nothing held any more
	}
	SECTION("a kept hit holds the attacker again, the rest behind it")
	{
		host.hit_calls = { 1 };
		host.entry_targets = { lune };
		REQUIRE(world.client(0).battle.hit(goblu, std::vector{ lune }, { parrying(lune) }));
		world.star.deliver();
		world.run();
		CHECK(host.behind == std::vector<std::string>{ "entry 360", "call 1" });
		CHECK(world.host->battle.view().hold.find("hit 2") != std::string::npos);
		// The end its sequence reached still waits: it stands still
		CHECK(host.slows.back() == std::pair{ goblu, 0.0f });
		REQUIRE(world.client(0).battle.hit(goblu, std::vector{ lune }, { parrying(lune) }));
		world.star.deliver();
		world.run();
		CHECK(host.released.size() == 2);
		CHECK(host.behind == std::vector<std::string>{ "entry 360", "call 1", "call 2" });
	}
	SECTION("a battle that ends forgets them")
	{
		world.host->battle.reset();
		world.run();
		CHECK(host.behind.empty());
		CHECK(world.host->battle.view().slow.empty());
	}
}

TEST_CASE("a hero's sequence end its slow motion reaches waits behind its held hit", "[game][battle]")
{
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& other = *world.host;
	owner.game.histories[lune] = { { true }, { false } };
	CHECK_FALSE(other.battle.hero_hit(lune, 0));
	CHECK_FALSE(owner.battle.defer_call(lune, 1)); // the owner holds nothing
	CHECK(other.battle.defer_call(lune, 1));
	world.run();
	CHECK(other.game.slows.back() == std::pair{ lune, 0.0f });
	CHECK(owner.game.slows.empty());
	CHECK(owner.battle.hero_hit(lune, 0));
	world.star.deliver();
	world.run();
	CHECK(other.game.hero_hits_released.size() == 1);
	CHECK(other.game.calls_made == std::vector<std::uint32_t>{ 1 });
}

TEST_CASE("an attacker's next hit waits for the jump verdict of another player's hero", "[game][battle]")
{
	World world;
	world.start();
	world.turn(goblu);
	for (BattlePeer* peer : world.everyone())
	{
		peer->battle.jump_window(lune, goblu);
	}
	// Frey alone is touched, the host's own: only the verdict holds the hit
	CHECK_FALSE(world.host->battle.hit(goblu, std::vector{ frey }, { Guard{ frey, 0, 0, 0 } }));
	world.run();
	CHECK(world.host->game.released.empty());

	SECTION("pressed: the counter is replayed, then the hit goes on")
	{
		world.client(0).battle.jump_countered(lune, goblu);
		world.star.deliver();
		world.run();
		CHECK(world.host->game.jump_counters == std::vector{ std::pair{ lune, goblu } });
		CHECK(world.host->game.released.size() == 1);
		CHECK(world.client(0).game.jump_counters.empty());
	}
	SECTION("missed: the hit goes on, nothing replayed")
	{
		world.client(0).battle.jump_missed(lune, goblu);
		world.star.deliver();
		world.run();
		CHECK(world.host->game.jump_counters.empty());
		CHECK(world.host->game.released.size() == 1);
	}
	SECTION("only the owner sends its hero's verdict")
	{
		world.host->battle.jump_countered(lune, goblu);
		world.star.deliver();
		world.run();
		CHECK(world.client(0).game.jump_counters.empty());
		CHECK(world.host->game.released.empty());
	}
}

TEST_CASE("a jump counter is its hero's own: the hit's other targets hold nothing back", "[game][battle]")
{
	World world;
	world.start();
	world.turn(goblu);
	BattlePeer& host = *world.host;
	BattlePeer& client = world.client(0);
	// The hit touches Frey and Lune; only Lune jumps it, Frey takes it
	CHECK_FALSE(host.battle.hit(goblu, std::vector{ frey, lune }, { Guard{ frey, 0, 0, 0 } }));
	CHECK_FALSE(client.battle.hit(goblu, std::vector{ frey, lune }, { jumping(lune) }));
	world.star.deliver();
	world.run();
	REQUIRE(host.game.released.size() == 1);
	REQUIRE(client.game.released.size() == 1);
	for (BattlePeer* peer : world.everyone())
	{
		peer->battle.jump_window(lune, goblu);
	}
	client.battle.jump_countered(lune, goblu);
	world.star.deliver();
	world.run();
	CHECK(host.game.jump_counters == std::vector{ std::pair{ lune, goblu } });
	CHECK(client.game.jump_counters.empty());
	// Lune's verdict is in and Frey opened no window: the next hit waits for no verdict
	CHECK(host.battle.hit(goblu, std::vector{ frey }, { Guard{ frey, 0, 0, 0 } }));
}

TEST_CASE("an owner's counter that comes before its window opens here is replayed once it has", "[game][battle]")
{
	World world;
	world.start();
	world.turn(goblu);
	BattlePeer& host = *world.host;
	BattlePeer& client = world.client(0);

	SECTION("the window had not opened")
	{
		client.battle.jump_window(lune, goblu);
		client.battle.jump_countered(lune, goblu);
	}
	SECTION("the window open was answered: the verdict is for the next")
	{
		for (BattlePeer* peer : world.everyone())
		{
			peer->battle.jump_window(lune, goblu);
		}
		client.battle.jump_missed(lune, goblu);
		world.star.deliver();
		REQUIRE(host.battle.hit(goblu, std::vector{ frey }, { Guard{ frey, 0, 0, 0 } }));
		client.battle.jump_window(lune, goblu);
		client.battle.jump_countered(lune, goblu);
	}
	SECTION("two windows ahead: each verdict waits for its own")
	{
		client.battle.jump_window(lune, goblu);
		client.battle.jump_missed(lune, goblu);
		client.battle.jump_window(lune, goblu);
		client.battle.jump_countered(lune, goblu);
		world.star.deliver();
		world.run();
		host.battle.jump_window(lune, goblu);
		world.run();
		CHECK(host.game.jump_counters.empty());
		REQUIRE(host.battle.hit(goblu, std::vector{ frey }, { Guard{ frey, 0, 0, 0 } }));
	}
	world.star.deliver();
	world.run();
	CHECK(host.game.jump_counters.empty());
	host.battle.jump_window(lune, goblu);
	CHECK(host.game.jump_counters.empty()); // not inside the game's call of the hit
	world.run();
	CHECK(host.game.jump_counters == std::vector{ std::pair{ lune, goblu } });
	// Its verdict is in: the next hit does not wait for it
	CHECK(host.battle.hit(goblu, std::vector{ frey }, { Guard{ frey, 0, 0, 0 } }));
}

TEST_CASE(
	"the owner's free aim is replayed: its start at the choice, its shots in order at their pace, the cancel last",
	"[game][battle]")
{
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& other = *world.host;
	CHECK(owner.battle.player_choice(lune));
	owner.battle.free_aim_started(lune);
	world.run(1, 100'000);
	Shot first;
	first.hero = lune;
	first.hit = Shot::Hit::character;
	first.target = goblu;
	first.component = "Head";
	owner.battle.shot_fired(first);
	world.run(1, 300'000);
	Shot second = first;
	second.hit = Shot::Hit::none;
	owner.battle.shot_fired(second);
	owner.battle.free_aim_cancelled(lune);
	world.star.deliver();
	world.run();
	CHECK(other.game.actions.empty()); // its turn has not reached the choice yet

	CHECK_FALSE(other.battle.player_choice(lune));
	world.run();
	REQUIRE(other.game.actions.size() == 1);
	CHECK(other.game.actions[0].type == action_free_aim);

	SECTION("at the owner's pace")
	{
		world.run(1, 100'000);
		REQUIRE(other.game.shots.size() == 1);
		CHECK(other.game.shots[0].ordinal == 1);
		CHECK(other.game.shots[0].component == "Head");
		world.run(1, 100'000);
		CHECK(other.game.shots.size() == 1); // the owner's were 0.3 s apart
		CHECK(other.game.cancels.empty());
		world.run(1, 250'000);
		REQUIRE(other.game.shots.size() == 2);
		CHECK(other.game.shots[1].ordinal == 2);
		CHECK(other.game.shots[1].hit == Shot::Hit::none);
		world.run();
		CHECK(other.game.cancels == std::vector{ lune });
		CHECK(owner.game.shots.empty());
	}
	SECTION("a replay waits for the shooter")
	{
		other.game.shooter_ready = false;
		world.run(1, 500'000);
		CHECK(other.game.shots.empty());
		other.game.shooter_ready = true;
		world.run();
		CHECK(other.game.shots.size() == 1);
	}
	SECTION("another player's shots and cancel are not this player's to send")
	{
		other.battle.shot_fired(first);
		other.battle.free_aim_cancelled(lune);
		CHECK(world.star.wires.packets.empty());
		world.star.deliver();
		world.run();
		CHECK(owner.game.shots.empty());
	}
}

TEST_CASE(
	"after a replayed free aim its owner's next action and stances run once the free aim ended there", "[game][battle]")
{
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& other = *world.host;
	CHECK(owner.battle.player_choice(lune));
	owner.battle.free_aim_started(lune);
	world.run(1, 100'000);
	owner.battle.free_aim_cancelled(lune); // 0.1 s after its start
	// Its turn is back at its choice there: a skill this time
	const Action skill{ lune, action_skill, "Skill_Electrify", { goblu }, true };
	owner.battle.stance(lune, Stance::choose_skill);
	owner.battle.chose(skill);
	world.star.deliver();
	world.run();

	CHECK_FALSE(other.battle.player_choice(lune));
	world.run();
	REQUIRE(other.game.actions.size() == 1);
	CHECK(other.game.actions[0].type == action_free_aim);
	CHECK(other.game.cancels.empty()); // no sooner than the owner's
	world.run(1, 100'000);
	CHECK(other.game.cancels == std::vector{ lune });
	world.run(3);
	CHECK(other.game.actions.size() == 1); // its free aim has not ended there yet
	CHECK(other.game.stances.empty());

	other.battle.free_aim_ended(lune);
	world.run();
	CHECK(other.game.stances == std::vector{ std::pair{ lune, Stance::choose_skill } });
	REQUIRE(other.game.actions.size() == 2);
	CHECK(other.game.actions[1] == skill);

	SECTION("the owner's own free aim ending changes nothing")
	{
		owner.battle.free_aim_ended(lune);
		world.run();
		CHECK(owner.game.actions.empty());
	}
}

TEST_CASE("the owner's turn waits on a machine whose engine is paused and runs there in order once it runs again",
	"[game][battle]")
{
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& other = *world.host;
	CHECK(owner.battle.player_choice(lune));
	owner.battle.stance(lune, Stance::start_targeting);
	owner.battle.free_aim_started(lune);
	world.run(1, 100'000);
	Shot shot;
	shot.hero = lune;
	owner.battle.shot_fired(shot);
	world.star.deliver();

	other.game.engine_paused = true;
	CHECK_FALSE(other.battle.player_choice(lune));
	world.run(3, 200'000);
	CHECK(other.game.stances.empty());
	CHECK(other.game.actions.empty());
	CHECK(other.game.shots.empty());

	other.game.engine_paused = false;
	world.run();
	CHECK(other.game.stances == std::vector{ std::pair{ lune, Stance::start_targeting } });
	REQUIRE(other.game.actions.size() == 1);
	CHECK(other.game.actions[0].type == action_free_aim);
	CHECK(other.game.shots.empty()); // no sooner than the owner's 0.1 s after its start

	SECTION("a pause in the free aim holds its shots")
	{
		other.game.engine_paused = true;
		world.run(2, 100'000);
		CHECK(other.game.shots.empty());
		other.game.engine_paused = false;
		world.run();
		CHECK(other.game.shots.size() == 1);
	}
	SECTION("unpaused, at the owner's pace")
	{
		world.run(1, 100'000);
		CHECK(other.game.shots.size() == 1);
	}
}

TEST_CASE("a free aim's steps wait for that free aim: the next one's cancel does not end the one still ending there",
	"[game][battle]")
{
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& other = *world.host;
	CHECK(owner.battle.player_choice(lune));
	owner.battle.free_aim_started(lune);
	world.run(1, 100'000);
	owner.battle.free_aim_cancelled(lune);
	world.run(1, 100'000);
	// Back at its choice there, it aims again and cancels at once
	owner.battle.free_aim_started(lune);
	owner.battle.free_aim_cancelled(lune);
	world.star.deliver();

	CHECK_FALSE(other.battle.player_choice(lune));
	world.run();
	REQUIRE(other.game.actions.size() == 1);
	world.run(1, 100'000);
	CHECK(other.game.cancels == std::vector{ lune });
	world.run(3, 100'000); // the cancelled free aim has not ended here yet
	CHECK(other.game.cancels.size() == 1);
	CHECK(other.game.actions.size() == 1);

	other.battle.free_aim_ended(lune);
	world.run();
	REQUIRE(other.game.actions.size() == 2);
	CHECK(other.game.actions[1].type == action_free_aim);
	world.run();
	CHECK(other.game.cancels == std::vector{ lune, lune });
}

TEST_CASE("the owner's look reaches the others on its free aim's clock, held at a shot until it is replayed",
	"[game][battle]")
{
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& other = *world.host;
	CHECK(owner.battle.player_choice(lune));
	owner.battle.free_aim_started(lune);
	owner.game.looks[lune] = Look{ 0, 0 };
	world.run(1, 100'000); // 0.1 s
	owner.game.looks[lune] = Look{ 20, 10 };
	world.run(1, 100'000); // 0.2 s
	Shot shot;
	shot.hero = lune;
	owner.battle.shot_fired(shot);
	owner.game.looks[lune] = Look{ 40, 10 };
	world.run(1, 100'000); // 0.3 s
	owner.game.looks.erase(lune); // its free aim is over
	world.run(1, 100'000);
	CHECK(other.game.shown_looks.empty()); // its turn has not reached the choice there yet

	other.game.shooter_ready = false;
	CHECK_FALSE(other.battle.player_choice(lune));
	world.run(1, 16'000);
	REQUIRE(other.game.actions.size() == 1);
	REQUIRE_FALSE(other.game.shown_looks.empty());
	CHECK(other.game.shown_looks.back() == std::pair{ lune, Look{ 0, 0 } });
	world.run(1, 150'000); // 0.15 s
	CHECK(other.game.shown_looks.back().second.x == Approx(10).margin(0.01));
	CHECK(other.game.shown_looks.back().second.y == Approx(5).margin(0.01));
	world.run(1, 150'000);
	CHECK(other.game.shots.empty());
	CHECK(other.game.shown_looks.back().second == Look{ 20, 10 }); // held at the shot's 0.2 s

	other.game.shooter_ready = true;
	world.run(1, 16'000);
	REQUIRE(other.game.shots.size() == 1);
	world.run(1, 50'000); // 0.25 s
	CHECK(other.game.shown_looks.back().second.x == Approx(30).margin(0.01));
	world.run(1, 200'000);
	CHECK(other.game.shown_looks.back().second == Look{ 40, 10 }); // the last, held
	CHECK(owner.game.shown_looks.empty());

	other.battle.free_aim_ended(lune);
	const std::size_t shown = other.game.shown_looks.size();
	world.run();
	CHECK(other.game.shown_looks.size() == shown);
}

TEST_CASE("a battle followed at the trace level goes as it does without", "[game][battle]")
{
	namespace elog = e33::core::log;
	elog::set_level(elog::Level::trace);
	struct Closed
	{
		~Closed()
		{
			e33::core::log::close();
		}
	} closed;
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	CHECK(owner.battle.player_choice(lune));
	owner.battle.stance(lune, Stance::choose_skill);
	owner.battle.free_aim_started(lune);
	Shot shot;
	shot.hero = lune;
	shot.hit = Shot::Hit::character;
	shot.target = goblu;
	shot.component = "Head";
	owner.battle.shot_fired(shot);
	owner.battle.free_aim_cancelled(lune);
	owner.battle.chose(Action{ lune, 1, "Attack", { goblu }, false });
	world.star.deliver();
	world.run();
	CHECK_FALSE(world.host->battle.player_choice(lune));
	world.run(3);
	world.host->battle.free_aim_ended(lune);
	world.run();
	CHECK(world.host->game.actions.size() == 2);
	CHECK(world.host->battle.draw(42, lune, {}));
	CHECK_FALSE(world.host->battle.hit(goblu, std::vector{ lune }, { Guard{ frey, 0, 0, 0 } }, HoldPoint::flow));
	REQUIRE(owner.battle.hit(goblu, std::vector{ lune }, { parrying(lune) }, HoldPoint::flow));
	owner.battle.combo_window_pre(lune, 0, false);
	owner.battle.combo_window_start(lune, 0);
	owner.battle.combo_pressed(lune, 0, true, false);
	CHECK(owner.battle.combo_window_end(lune, 0));
	world.star.deliver();
	world.run();
	CHECK(world.host->game.released.size() == 1);
	world.turn(goblu);
}

TEST_CASE("a retry on the host reaches a client on its game-over screen; the next battle starts with the host's",
	"[game][battle]")
{
	World world;
	world.start();
	world.host->battle.ending(battle_defeat);

	SECTION("on its game-over screen: it retries and waits for the host's start")
	{
		world.client(0).battle.ending(battle_defeat);
		world.host->battle.retry_chosen(false);
		world.star.deliver();
		CHECK(world.client(0).game.retries == 1);
		CHECK(world.client(0).battle.retry_pending());
		// Each game's retry cleans its battle up; the host's end comes after its retry
		world.host->battle.ended();
		world.client(0).battle.ended();
		world.star.deliver();
		world.run(1, Battle::end_grace_us);
		CHECK(world.out_of_step == 0);
		// It followed before the host's restart came: nothing holds the start
		CHECK_FALSE(world.host->battle.hold_restart());
		world.host->battle.host_starting(world.params);
		world.star.deliver();
		world.run();
		REQUIRE(world.client(0).game.started.size() == 2);
		CHECK(world.client(0).game.retried == std::vector{ false, true });
		CHECK_FALSE(world.client(0).battle.retry_pending());
		CHECK(world.host->game.restarts == 0);
	}
	SECTION("its end arriving before its own cleanup does not put it out of step")
	{
		world.client(0).battle.ending(battle_defeat);
		world.host->battle.retry_chosen(false);
		world.host->battle.ended();
		world.star.deliver();
		world.run(1, Battle::end_grace_us);
		CHECK(world.out_of_step == 0);
	}
	SECTION("not on one: the host gives it its game, once, unasked")
	{
		world.host->battle.retry_chosen(false);
		world.star.deliver();
		CHECK(world.game_coming == 1);
		CHECK(world.client(0).game.retries == 0);
		world.star.deliver();
		CHECK(world.given_game == std::vector<net::PlayerId>{ 1 });
		world.host->battle.ended();
		world.star.deliver();
		world.run(1, Battle::end_grace_us);
		CHECK(world.out_of_step == 0);
		CHECK(world.game_coming == 1);
	}
}

TEST_CASE("a retry's restart waits until every client follows or has the host's game again", "[game][battle]")
{
	World world(2);
	world.start();
	world.host->battle.ending(battle_defeat);
	world.client(0).battle.ending(battle_defeat);
	// Client 1's battle went on: its turn never ended, and the host gave it up
	world.host->battle.retry_chosen(false);
	world.star.deliver();
	CHECK(world.client(0).game.retries == 1);
	CHECK(world.game_coming == 1);
	world.star.deliver();
	REQUIRE(world.given_game == std::vector<net::PlayerId>{ 2 });
	std::erase(world.in_game, net::PlayerId{ 2 }); // its resync begins
	world.host->battle.ended();
	world.client(0).battle.ended();
	world.star.deliver();

	// The world controller's restart starts the battle a tick after its cleanup
	CHECK(world.host->battle.hold_restart());
	world.run(3);
	CHECK(world.host->game.restarts == 0);

	SECTION("once the host's game is loaded there, the restart starts, with both clients")
	{
		world.client(1).battle.world_changed();
		world.in_game.push_back(2);
		world.run();
		REQUIRE(world.host->game.restarts == 1);
		CHECK_FALSE(world.host->battle.hold_restart());
		// The restart's start, made again: the hook sees it as any start of the host's
		world.host->battle.host_starting(world.params);
		world.star.deliver();
		world.run();
		REQUIRE(world.client(0).game.started.size() == 2);
		CHECK(world.client(0).game.retried.back());
		REQUIRE(world.client(1).game.started.size() == 2);
		CHECK_FALSE(world.client(1).game.retried.back());
		CHECK(world.client(1).battle.active());
	}
	SECTION("a client that leaves meanwhile no longer holds it")
	{
		world.host->battle.player_left(2);
		world.run();
		CHECK(world.host->game.restarts == 1);
	}
	SECTION("a dialogue waiting on the battle holds the host's snapshot: the restart does not wait for it")
	{
		world.host->game.busy_with = Busy::dialogue;
		world.run();
		CHECK(world.host->game.restarts == 1);
	}
	SECTION("the host's session ends meanwhile: the restart starts there alone")
	{
		world.host->peer.replicator.stop();
		CHECK(world.host->game.restarts == 1);
		CHECK_FALSE(world.host->battle.hold_restart());
	}
}

TEST_CASE(
	"a retry's restart waits for a client already getting the host's game, which answers nothing", "[game][battle]")
{
	World world;
	world.start();
	world.host->battle.ending(battle_defeat);
	// It went out of step during the battle and asked for the host's game, which waits for the battle's end
	world.client(0).peer.replicator.hold();
	world.in_game.clear();
	world.coming = { 1 };
	world.host->battle.retry_chosen(false);
	world.star.deliver();
	world.star.deliver();
	CHECK(world.given_game.empty());
	world.host->battle.ended();
	world.star.deliver();
	CHECK(world.host->battle.hold_restart());
	world.run(3);
	CHECK(world.host->game.restarts == 0);

	world.coming.clear();
	world.in_game = { 1 };
	world.run();
	CHECK(world.host->game.restarts == 1);
	CHECK_FALSE(world.host->battle.hold_restart());
}

TEST_CASE("a retry's restart waits for no client that controls no hero to have the host's game", "[game][battle]")
{
	World world(2);
	two_heroes(world);
	world.start();
	world.host->battle.ending(battle_defeat);
	world.client(0).battle.ending(battle_defeat);
	// A watcher joining, and the watcher in the battle, whose battle is behind: it answers that it needs the game
	world.coming = { 3 };
	world.host->battle.retry_chosen(false);
	world.star.deliver();
	CHECK(world.client(0).game.retries == 1);
	world.star.deliver();
	REQUIRE(world.given_game == std::vector<net::PlayerId>{ 2 });
	std::erase(world.in_game, net::PlayerId{ 2 });
	world.host->battle.ended();
	world.client(0).battle.ended();
	world.star.deliver();
	CHECK(world.host->battle.hold_restart());

	SECTION("their loads are not waited for")
	{
		world.run();
		CHECK(world.host->game.restarts == 1);
	}
	SECTION("one given a party member of the battle meanwhile is")
	{
		world.owners["Lune"] = 2;
		world.run(3);
		CHECK(world.host->game.restarts == 0);
		world.in_game.push_back(2);
		world.run();
		CHECK(world.host->game.restarts == 1);
	}
}

TEST_CASE("a retry: a client that did not run the battle starts the retried one as any", "[game][battle]")
{
	World world(2);
	world.in_game = { 1 };
	world.client(1).game.can_start = false;
	world.start();
	world.in_game = { 1, 2 }; // it joined during the battle
	world.host->battle.ending(battle_defeat);
	world.client(0).battle.ending(battle_defeat);
	world.host->battle.retry_chosen(false);
	world.star.deliver();
	world.star.deliver();
	world.run();
	CHECK(world.game_coming == 0);
	CHECK(world.given_game.empty());
	CHECK_FALSE(world.host->battle.hold_restart());
}

TEST_CASE("a retry that reloads the battle's save: the clients wait for its travel", "[game][battle]")
{
	World world;
	world.start();
	world.host->battle.ending(battle_defeat);
	world.client(0).battle.ending(battle_defeat);
	world.host->battle.retry_chosen(true);
	world.star.deliver();
	CHECK(world.client(0).game.retries == 0);
	CHECK_FALSE(world.host->battle.hold_restart());
	// The host's end comes with its map change
	world.host->battle.ended();
	world.star.deliver();
	world.run(1, Battle::end_grace_us);
	CHECK(world.out_of_step == 0);
	CHECK(world.game_coming == 0);
}

TEST_CASE("the host's no to a retry: a client back to exploration follows, one that reloads its last save does not",
	"[game][battle]")
{
	World world;
	world.start();
	world.host->battle.ending(battle_defeat);

	SECTION("back to exploration: it goes too, and the host's end does not put it out of step")
	{
		world.client(0).battle.ending(battle_defeat);
		world.client(0).game.back_to_exploration = true;
		world.host->battle.decline_chosen();
		world.star.deliver();
		CHECK(world.client(0).game.declines == 1);
		world.host->battle.ended();
		world.star.deliver();
		world.run(1, Battle::end_grace_us);
		CHECK(world.out_of_step == 0);
		world.client(0).battle.ended();
		world.run(1, Battle::end_grace_us);
		CHECK(world.out_of_step == 0);
	}
	SECTION("the host reloads its last save: out of step at the host's end, the load following")
	{
		world.client(0).battle.ending(battle_defeat);
		world.host->battle.decline_chosen();
		world.star.deliver();
		CHECK(world.client(0).game.declines == 1);
		world.host->battle.ended();
		world.star.deliver();
		world.run();
		CHECK(world.out_of_step == 1);
	}
	SECTION("not on a game-over screen: its game is not asked")
	{
		world.host->battle.decline_chosen();
		world.star.deliver();
		CHECK(world.client(0).game.declines == 0);
	}
}

TEST_CASE("a member loading the host's map change leaves the battle without a warning; one that left does not",
	"[game][battle]")
{
	const bool traveling = GENERATE(true, false);
	namespace elog = e33::core::log;
	struct Closed
	{
		~Closed()
		{
			elog::close();
		}
	} closed;
	elog::close(); // what other cases wrote before any open
	const e33::tests::TempDir temp;
	const auto log = elog::open({ .directory = temp.path() });
	REQUIRE(log);

	World world;
	world.start();
	world.host->battle.ending(battle_defeat);
	world.client(0).battle.ending(battle_defeat);
	world.host->battle.decline_chosen();
	world.star.deliver();
	// The host's load of its last save: its client loads the travel, out of the host's game until it arrives
	world.traveling = traveling;
	world.in_game.clear();
	world.run();
	CHECK(world.host->peer.replicator.authority().owner(lune) == net::host_player);

	elog::close();
	std::ifstream stream(*log, std::ios::binary);
	const std::string text{ std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };
	// The line that has the message, from its start
	const auto line_of = [&](std::string_view message)
	{
		const std::size_t at = text.find(message);
		if (at == std::string::npos)
		{
			return std::string_view{};
		}
		const std::size_t newline = text.rfind('\n', at);
		const std::size_t start = newline == std::string::npos ? 0 : newline + 1;
		return std::string_view(text).substr(start, at - start);
	};
	if (traveling)
	{
		CHECK(
			line_of("battle: player 1 is out of battle 1: it loads the host's map change with it").contains("[info]"));
		CHECK_FALSE(text.contains("[warn]"));
	}
	else
	{
		CHECK(line_of("battle: player 1 is out of battle 1: it waits for the host's game").contains("[warn]"));
	}
}

TEST_CASE("the host's reserve team and abandon reach the clients; a client's own abandon is refused", "[game][battle]")
{
	World world;
	world.start();
	world.host->battle.reserve_chosen(true);
	world.host->battle.abandon_chosen();
	world.star.deliver();
	CHECK(world.client(0).game.reserves == std::vector{ true });
	CHECK(world.client(0).game.abandons == 1);
	world.client(0).battle.abandon_refused();
	CHECK(world.client(0).battle.view().abandon_refused_us != 0);
	world.client(0).battle.reserve_chosen(false); // not the host's: nothing
	world.star.deliver();
	CHECK(world.host->game.reserves.empty());

	// The reserve team's heroes get owners, the player with the fewest first
	const std::vector<Hero> reserve{ { monoco, "Monoco" } };
	for (BattlePeer* peer : world.everyone())
	{
		peer->battle.heroes_changed(reserve);
	}
	world.star.deliver();
	CHECK(world.host->peer.replicator.authority().owner(monoco) == 1);
	CHECK(world.client(0).battle.controls(monoco));
}

TEST_CASE("abandon cancels a guest's pending start without abandoning a different battle", "[game][battle]")
{
	World world;
	auto& guest = world.client(0);
	guest.game.can_start = false;
	world.start();
	REQUIRE(guest.battle.active());
	REQUIRE(guest.game.started.empty());
	world.host->battle.abandon_chosen();
	world.star.deliver();
	guest.game.can_start = true;
	world.run();
	CHECK_FALSE(guest.battle.active());
	CHECK(guest.game.started.empty());
	CHECK(guest.game.abandons == 0);
}

TEST_CASE("abandoning a pending retry leaves the next encounter free to start normally", "[game][battle]")
{
	World world;
	world.start();
	auto& guest = world.client(0);
	world.host->battle.ending(battle_defeat);
	guest.battle.ending(battle_defeat);
	world.host->battle.retry_chosen(false);
	world.star.deliver();
	world.host->battle.ended();
	guest.battle.ended();
	world.star.deliver();
	guest.game.can_start = false;
	world.start();
	REQUIRE(guest.battle.retry_pending());
	world.host->battle.abandon_chosen();
	world.host->battle.ended();
	world.star.deliver();
	guest.game.can_start = true;
	world.start();
	CHECK(guest.game.retried == std::vector{ false, false });
	CHECK(guest.game.abandons == 0);
}

TEST_CASE("abandoning a pending story battle releases the host's check", "[game][battle]")
{
	World world;
	auto& guest = world.client(0);
	guest.game.can_start = false;
	guest.battle.story_battle_requested(arena_battle("GestralArena_1"));
	world.star.deliver();
	world.run(2);
	REQUIRE(guest.battle.active());
	REQUIRE(guest.game.started.empty());
	world.host->battle.abandon_chosen();
	world.host->battle.ended();
	world.star.deliver();
	world.run(2);
	CHECK(world.story_overs == std::vector<net::PlayerId>{ 1 });
	CHECK(guest.game.abandons == 0);
}

TEST_CASE("an owner's defensive move is replayed on the others", "[game][battle]")
{
	World world;
	world.start();
	world.turn(goblu);
	world.client(0).battle.defended(lune, Move::parry);
	world.client(0).battle.defended(frey, Move::parry); // not its own: nothing
	world.star.deliver();
	CHECK(world.host->game.defenses == std::vector{ std::pair{ lune, Move::parry } });
	CHECK(world.client(0).game.defenses.empty());
}

TEST_CASE("a client's battle data reaches another client through the host's forward, with no host tick between and "
		  "no event of the host's",
	"[game][battle]")
{
	World world(2);
	world.start();
	world.turn(goblu);
	BattlePeer& owner = world.client(0); // Lune's
	BattlePeer& other = world.client(1);
	BattlePeer& host = *world.host;

	const std::set<std::uint8_t> relayed{ 5, 7, 8, 9, 10, 12, 13, 14, 23, 24, 27 };
	for (int type = 0; type < 256; ++type)
	{
		CHECK(host.battle.forwarded(static_cast<std::uint8_t>(type))
			  == relayed.contains(static_cast<std::uint8_t>(type)));
	}

	const auto battle_events = [&]
	{
		const auto view = host.peer.replicator.view();
		return std::ranges::find(view.subsystems, std::string("battle"), &Replicator::SubsystemView::name)->events_out;
	};
	const std::uint64_t emitted = battle_events();
	const std::size_t forwarded = world.star.forwarded_messages;
	// The press, then the guard of its hit
	owner.battle.defended(lune, Move::parry);
	CHECK(owner.battle.hit(goblu, std::vector{ lune }, { parrying(lune) }));
	world.star.deliver();

	CHECK(world.star.forwarded_messages == forwarded + 2);
	CHECK(battle_events() == emitted);
	CHECK(host.game.defenses == std::vector{ std::pair{ lune, Move::parry } });
	CHECK(other.game.defenses == std::vector{ std::pair{ lune, Move::parry } });
	const auto released = other.battle.hit(goblu, std::vector{ lune }, {});
	REQUIRE(released);
	CHECK(released->guards == std::vector{ parrying(lune) });
	CHECK(other.battle.view().counts.holds == 0);
}

TEST_CASE("a forwarded message for another battle or a hero its origin does not own is dropped", "[game][battle]")
{
	World world(2);
	world.start();
	world.turn(goblu);
	REQUIRE(world.star.wires.packets.empty());
	world.client(0).battle.defended(lune, Move::parry);
	REQUIRE(world.star.wires.packets.size() == 1);
	const auto decoded = wire::decode(world.star.wires.packets.front().data);
	world.star.wires.packets.clear();
	REQUIRE(decoded);
	wire::Request request = std::get<wire::Request>(*decoded);
	BattlePeer& other = world.client(1);
	const auto forward = [&](net::PlayerId origin, const wire::Request& forwarded)
	{
		other.peer.replicator.message(net::host_player, wire::encode(wire::Forwarded{ origin, forwarded }));
	};

	SECTION("its own hero in this battle")
	{
		forward(1, request);
		CHECK(other.game.defenses == std::vector{ std::pair{ lune, Move::parry } });
	}
	SECTION("a hero of another player's")
	{
		forward(net::host_player, request);
		CHECK(other.game.defenses.empty());
	}
	SECTION("another battle")
	{
		request.payload[0] ^= std::byte{ 0x80 };
		forward(1, request);
		CHECK(other.game.defenses.empty());
	}
}

TEST_CASE(
	"a combo press is replayed as soon as its window is open here, and a window end waits for it", "[game][battle]")
{
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& other = *world.host;

	owner.battle.combo_window_pre(lune, 0, false);
	owner.battle.combo_window_start(lune, 0);
	world.run(5); // 80 ms
	owner.battle.combo_pressed(lune, 0, true, true);
	world.star.deliver();
	world.run(1);
	CHECK(other.game.presses.empty()); // the other machine runs behind the owner: no window here yet
	other.battle.combo_window_pre(lune, 0, false);
	world.run(1);
	CHECK(other.game.presses.empty()); // a success waits for the window to open
	other.battle.combo_window_start(lune, 0);
	// Not at the owner's 80 ms: this machine's sequence may reach the window's hit sooner
	world.run(1);
	REQUIRE(other.game.presses.size() == 1);
	CHECK((other.game.presses[0].flags & (Combo::pressed | Combo::success | Combo::perfect)) == 7);
	CHECK(owner.battle.combo_window_end(lune, 0));
	CHECK(other.battle.combo_window_end(lune, 0));

	SECTION("a window end with no result yet is held until it comes")
	{
		other.battle.combo_window_pre(lune, 0, false);
		other.battle.combo_window_start(lune, 0);
		owner.battle.combo_window_pre(lune, 0, false);
		owner.battle.combo_window_start(lune, 0);
		CHECK_FALSE(other.battle.combo_window_end(lune, 0));
		CHECK(owner.battle.combo_window_end(lune, 0)); // missed
		world.star.deliver();
		world.run();
		CHECK(other.game.windows_released == std::vector{ std::pair{ lune, std::uint8_t{ 0 } } });
		CHECK(other.game.presses.size() == 1);
	}
	SECTION("a late press is replayed at once, then the held window goes on")
	{
		other.battle.combo_window_pre(lune, 0, false);
		other.battle.combo_window_start(lune, 0);
		owner.battle.combo_window_pre(lune, 0, false);
		owner.battle.combo_window_start(lune, 0);
		CHECK_FALSE(other.battle.combo_window_end(lune, 0));
		owner.battle.combo_pressed(lune, 0, true, false);
		world.star.deliver();
		world.run();
		CHECK(other.game.presses.size() == 2);
		CHECK(other.game.windows_released.size() == 1);
	}
	SECTION("no result at all: no timeout; an owner silent for 20 s is given up, then the window goes on")
	{
		other.battle.combo_window_pre(lune, 0, false);
		other.battle.combo_window_start(lune, 0);
		CHECK_FALSE(other.battle.combo_window_end(lune, 0));
		world.run(1, 500'000);
		CHECK(other.game.windows_released.empty());
		world.run(1, Battle::hold_give_up_us);
		world.run();
		CHECK(other.game.windows_released.size() == 1);
		CHECK(other.peer.replicator.authority().owner(lune) == net::host_player);
	}
}

TEST_CASE("pressing too early cancels all remaining combo windows for every player", "[game][battle]")
{
	// Waiting for a result from a cancelled window would stall the host.
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& other = *world.host;

	owner.battle.combo_window_pre(lune, 0, false);
	owner.battle.combo_pressed(lune, 0, false, false);
	world.star.deliver();
	world.run();
	CHECK(other.game.presses.empty()); // no window here yet
	other.battle.combo_window_pre(lune, 0, false);
	world.run(1);
	// Before the window opens here too, so the next window's input finds the combo failed
	REQUIRE(other.game.presses.size() == 1);
	CHECK(other.game.presses[0].flags == Combo::pressed);
	CHECK(other.game.presses[0].window == 1);
	owner.battle.combo_window_start(lune, 0);
	other.battle.combo_window_start(lune, 0);
	CHECK(owner.battle.combo_window_end(lune, 0));
	CHECK(owner.battle.view().counts.combos == 1); // the press is the window's result: no "missed" after it
	CHECK(other.battle.combo_window_end(lune, 0));

	// Every timeline of the skill is interrupted on both machines: the next pre keyframe begins no window
	owner.battle.combo_window_pre(lune, 1, true);
	other.battle.combo_window_pre(lune, 1, true);
	CHECK(owner.battle.view().counts.combos == 2);
	world.star.deliver();
	world.run();
	world.run(1, Battle::hold_give_up_us);
	world.run();
	CHECK(other.game.presses.size() == 1);
	CHECK(other.game.interrupts.empty()); // the replayed press failed the combo here already
	CHECK(other.game.windows_released.empty());
	CHECK(other.peer.replicator.authority().owner(lune) == 1);
}

TEST_CASE("a combo that fails after its window's result: the next window, which never opens on its owner's machine, "
		  "fails it on the others",
	"[game][battle]")
{
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& other = *world.host;

	// A second press after a success fails the combo on the owner's machine; the window's result is sent already
	owner.battle.combo_window_pre(lune, 0, false);
	owner.battle.combo_window_start(lune, 0);
	owner.battle.combo_pressed(lune, 0, true, false);
	owner.battle.combo_pressed(lune, 0, false, false);
	CHECK(owner.battle.combo_window_end(lune, 0));
	other.battle.combo_window_pre(lune, 0, false);
	other.battle.combo_window_start(lune, 0);
	world.star.deliver();
	world.run();
	REQUIRE(other.game.presses.size() == 1);
	CHECK((other.game.presses[0].flags & Combo::success) != 0);
	CHECK(other.battle.combo_window_end(lune, 0));

	SECTION("this machine runs ahead: its window began, and its end goes on with the combo failed here")
	{
		other.battle.combo_window_pre(lune, 1, false);
		other.battle.combo_window_start(lune, 1);
		CHECK_FALSE(other.battle.combo_window_end(lune, 1));
		owner.battle.combo_window_pre(lune, 1, true);
		world.star.deliver();
		world.run();
		CHECK(other.game.interrupts == std::vector{ lune });
		CHECK(other.game.windows_released == std::vector{ std::pair{ lune, std::uint8_t{ 1 } } });
	}
	SECTION("this machine runs behind: the combo fails here before the window's input begins")
	{
		owner.battle.combo_window_pre(lune, 1, true);
		world.star.deliver();
		world.run();
		CHECK(other.game.interrupts.empty());
		other.battle.combo_window_pre(lune, 1, false);
		CHECK(other.game.interrupts == std::vector{ lune });
		// The game's pre keyframe then begins nothing: no end comes, nothing is held
		world.run(1, Battle::hold_give_up_us);
		world.run();
		CHECK(other.game.windows_released.empty());
		CHECK(other.peer.replicator.authority().owner(lune) == 1);
	}
	CHECK(other.game.presses.size() == 1);
}

TEST_CASE("peers wait for combo history from the hero's owner before resolving a hit", "[game][battle]")
{
	// A hit can end the skill before the normal window close event records the final input.
	World world(2);
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& host = *world.host;
	BattlePeer& third = world.client(1);
	const ComboHistory pressed{ { true }, { true } };

	owner.battle.combo_window_pre(lune, 0, false);
	owner.battle.combo_window_start(lune, 0);
	owner.battle.combo_pressed(lune, 0, true, true);
	for (BattlePeer* other : { &host, &third })
	{
		other->battle.combo_window_pre(lune, 0, false);
		other->battle.combo_window_start(lune, 0);
	}
	world.star.deliver();
	world.run(2);
	REQUIRE(host.game.presses.size() == 1);
	REQUIRE(third.game.presses.size() == 1);

	SECTION("a hit before the history is held; then the window still open on its track ends and the history is written")
	{
		CHECK_FALSE(host.battle.hero_hit(lune, 0));
		CHECK_FALSE(third.battle.hero_hit(lune, 0));
		world.run(1);
		CHECK(host.game.hero_hits_released.empty());
		CHECK(host.battle.view().hold == "Lune's hit 1 on track 0");

		// The owner's window is still open at its hit too: it ends first, then the histories go
		owner.game.histories[lune] = pressed;
		CHECK(owner.battle.hero_hit(lune, 0));
		CHECK(owner.game.combo_steps == std::vector<std::string>{ "end", "read" });
		CHECK(owner.battle.view().counts.combo_histories == 1);
		CHECK(owner.battle.view().counts.combos == 1); // the press: no "missed" after it
		world.star.deliver();
		world.run(2);
		for (BattlePeer* other : { &host, &third })
		{
			CHECK(other->game.combo_steps == std::vector<std::string>{ "end", "write", "release" });
			CHECK(other->game.written == std::vector{ std::pair{ lune, pressed } });
			CHECK(other->game.hero_hits_released == std::vector{ std::pair{ lune, std::uint8_t{ 0 } } });
			CHECK(other->game.presses.size() == 1);
			CHECK(other->battle.view().counts.windows_ended_at_hit == 1);
		}
	}
	SECTION("a history that came first lets the hit go on at once")
	{
		owner.game.histories[lune] = pressed;
		CHECK(owner.battle.hero_hit(lune, 0));
		world.star.deliver();
		world.run(2);
		CHECK(host.battle.hero_hit(lune, 0));
		CHECK(host.game.combo_steps == std::vector<std::string>{ "end", "write" });
		CHECK(host.game.hero_hits_released.empty());
	}
}

TEST_CASE("a hero's hits: a window on another track is left, a missed one ends first, the numbering is anew each turn",
	"[game][battle]")
{
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& other = *world.host;
	owner.game.histories[lune] = { { false }, { false } };

	// Track 1's window is open at track 0's hit on both machines: tracks overlap, so it is left
	for (BattlePeer* peer : { &owner, &other })
	{
		peer->battle.combo_window_pre(lune, 1, false);
		peer->battle.combo_window_start(lune, 1);
	}
	CHECK(owner.battle.hero_hit(lune, 0));
	CHECK_FALSE(other.battle.hero_hit(lune, 0));
	world.star.deliver();
	world.run();
	CHECK(owner.game.windows_ended.empty());
	CHECK(other.game.windows_ended.empty());
	CHECK(other.game.hero_hits_released.size() == 1);

	// Its own track's hit, the window missed: the owner's "missed" goes before the history, and it ends on both
	// machines
	CHECK(owner.battle.hero_hit(lune, 1));
	CHECK(owner.battle.view().counts.combos == 1);
	CHECK(owner.game.windows_ended == std::vector{ std::pair{ lune, std::uint8_t{ 1 } } });
	CHECK_FALSE(other.battle.hero_hit(lune, 1));
	world.star.deliver();
	world.run();
	CHECK(other.game.windows_ended == std::vector{ std::pair{ lune, std::uint8_t{ 1 } } });
	CHECK(other.game.hero_hits_released.size() == 2);
	CHECK(other.game.written.size() == 2);
	CHECK(other.game.presses.empty());

	// The next turn numbers its hits from 1 again: its first hit waits for this turn's history, not the last one's
	world.turn(lune);
	CHECK_FALSE(other.battle.hero_hit(lune, 0));
	world.run();
	CHECK(other.battle.view().hold == "Lune's hit 1 on track 0");
	CHECK(other.game.hero_hits_released.size() == 2);
	CHECK(owner.battle.hero_hit(lune, 0));
	world.star.deliver();
	world.run();
	CHECK(other.game.hero_hits_released.size() == 3);
}

TEST_CASE("two tracks' hits in another order on each machine take their own histories", "[game][battle]")
{
	// The game ticks a hero's timelines in track order, one keyframe each a tick: track 1's hit just before track 0's
	// comes after it on a machine whose frame covers both
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& other = *world.host;
	const ComboHistory first{ { true }, { false } };
	const ComboHistory second{ { true, false }, { false, false } };

	owner.game.histories[lune] = first;
	CHECK(owner.battle.hero_hit(lune, 1));
	owner.game.histories[lune] = second;
	CHECK(owner.battle.hero_hit(lune, 0));
	CHECK_FALSE(other.battle.hero_hit(lune, 0));
	CHECK_FALSE(other.battle.hero_hit(lune, 1));
	world.star.deliver();
	world.run();
	CHECK(other.game.written == std::vector{ std::pair{ lune, second }, std::pair{ lune, first } });
	CHECK(other.game.hero_hits_released
		  == std::vector{ std::pair{ lune, std::uint8_t{ 0 } }, std::pair{ lune, std::uint8_t{ 1 } } });
}

TEST_CASE(
	"a keyframe its track's held hit or window end lets through fires after it, in the owner's order", "[game][battle]")
{
	// The paused sequence's time had reached it in the frame of the hold. Verso's LightHolder has a window's pre 50 ms
	// and an exit point 67 ms after a hit on its track 1
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& other = *world.host;

	SECTION("a pre after a held hit: the window begins after the hit, which waits for no result of it")
	{
		CHECK(keyframe(owner.battle, lune, 1, hit_keyframe));
		CHECK(keyframe(owner.battle, lune, 1, pre_keyframe));
		CHECK_FALSE(keyframe(other.battle, lune, 1, hit_keyframe));
		CHECK_FALSE(keyframe(other.battle, lune, 1, pre_keyframe));
		CHECK(keyframe(other.battle, lune, 0, pre_keyframe)); // another track's
		CHECK(other.battle.view().counts.keyframes_deferred == 1);
		world.star.deliver();
		world.run();
		CHECK(other.game.combo_steps == std::vector<std::string>{ "write", "release", "replay 1" });
		CHECK(other.game.windows_ended.empty());
		CHECK(other.battle.view().hold.empty());
	}
	SECTION("a hit and an exit point after a held hit: the hit numbered and held in turn, the exit point behind it")
	{
		owner.game.successful[{ lune, 0 }] = true;
		CHECK(keyframe(owner.battle, lune, 0, hit_keyframe));
		CHECK_FALSE(keyframe(other.battle, lune, 0, hit_keyframe));
		CHECK_FALSE(keyframe(other.battle, lune, 0, hit_keyframe));
		CHECK_FALSE(keyframe(other.battle, lune, 0, exit_keyframe));
		world.star.deliver();
		world.run();
		CHECK(other.game.combo_steps == std::vector<std::string>{ "write", "release", "replay 4" });
		CHECK(other.battle.view().hold == "Lune's hit 2 on track 0");

		CHECK(keyframe(owner.battle, lune, 0, hit_keyframe));
		CHECK(keyframe(owner.battle, lune, 0, exit_keyframe));
		world.star.deliver();
		world.run();
		CHECK(other.game.combo_steps
			  == std::vector<std::string>{ "write", "release", "replay 4", "write", "release", "replay 5", "goes on" });
		CHECK(other.game.written.size() == 2);
		CHECK(other.battle.view().counts.keyframes_deferred == 2);
	}
	SECTION("a hit after a held window end: numbered once the end goes on, after the owner's press")
	{
		owner.game.histories[lune] = { { true }, { false } };
		for (BattlePeer* peer : { &owner, &other })
		{
			CHECK(keyframe(peer->battle, lune, 0, pre_keyframe));
			peer->battle.combo_window_start(lune, 0);
		}
		CHECK_FALSE(other.battle.combo_window_end(lune, 0));
		CHECK_FALSE(keyframe(other.battle, lune, 0, hit_keyframe));
		owner.battle.combo_pressed(lune, 0, true, false);
		CHECK(owner.battle.combo_window_end(lune, 0));
		CHECK(keyframe(owner.battle, lune, 0, hit_keyframe));
		world.star.deliver();
		world.run();
		CHECK(other.game.presses.size() == 1);
		CHECK(other.game.combo_steps == std::vector<std::string>{ "release window", "replay 4", "write" });
		CHECK(other.game.hero_hits_released.empty());
	}
}

TEST_CASE("an exit point takes its owner's verdict; the others hold it until it comes", "[game][battle]")
{
	// Verso's StrikeStorm has its exit points 0.11 s into its windows: a machine whose sequence reaches one before the
	// owner's press is replayed there would stop the skill alone
	World world(2);
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& host = *world.host;
	BattlePeer& third = world.client(1);
	owner.game.successful[{ lune, 0 }] = true;

	SECTION("a verdict that came first: the exit point goes on at once with it")
	{
		CHECK(keyframe(owner.battle, lune, 0, exit_keyframe));
		CHECK(owner.game.combo_steps == std::vector<std::string>{ "read verdict" });
		CHECK(owner.battle.view().counts.exit_points == 1);
		world.star.deliver();
		world.run(2);
		for (BattlePeer* other : { &host, &third })
		{
			CHECK(keyframe(other->battle, lune, 0, exit_keyframe));
			CHECK(other->game.combo_steps == std::vector<std::string>{ "goes on" });
			CHECK(other->game.successful[{ lune, 0 }]);
			CHECK(other->game.exit_points_released.empty());
		}
	}
	SECTION("an exit point before the verdict is held, the track's next keyframe behind it")
	{
		CHECK_FALSE(keyframe(host.battle, lune, 0, exit_keyframe));
		CHECK_FALSE(keyframe(host.battle, lune, 0, hit_keyframe));
		world.run(1);
		CHECK(host.game.exit_points_released.empty());
		CHECK(host.battle.view().hold == "Lune's exit point 1 on track 0");

		CHECK(keyframe(owner.battle, lune, 0, exit_keyframe));
		CHECK(keyframe(owner.battle, lune, 0, hit_keyframe));
		world.star.deliver();
		world.run(2);
		CHECK(host.game.combo_steps == std::vector<std::string>{ "goes on", "release exit", "replay 4", "write" });
		CHECK(host.game.exit_points_released == std::vector{ std::pair{ lune, std::uint8_t{ 0 } } });
		CHECK(host.battle.view().hold.empty());
		CHECK(keyframe(third.battle, lune, 0, exit_keyframe));
		CHECK(third.game.combo_steps == std::vector<std::string>{ "goes on" });
	}
}

TEST_CASE(
	"an exit point that stops the skill: every machine skips the hero's later keyframes in the turn", "[game][battle]")
{
	// The stop lands at the next tick: Verso's StrikeStorm has a hit 52 ms after its exit points, which one machine's
	// frame reaches before the stop and another's does not
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& other = *world.host;
	owner.game.successful[{ lune, 1 }] = false;

	CHECK_FALSE(keyframe(other.battle, lune, 1, exit_keyframe));
	CHECK_FALSE(keyframe(other.battle, lune, 1, hit_keyframe));
	CHECK(keyframe(owner.battle, lune, 1, exit_keyframe));
	CHECK_FALSE(keyframe(owner.battle, lune, 0, hit_keyframe));
	CHECK(owner.game.combo_steps == std::vector<std::string>{ "read verdict" });
	CHECK(owner.battle.view().counts.keyframes_after_stop == 1);
	world.star.deliver();
	world.run(2);
	CHECK(other.game.combo_steps == std::vector<std::string>{ "stops", "release exit", "replay 4" });
	CHECK(other.game.hero_hits_released.empty());
	CHECK(other.battle.view().hold.empty());
	CHECK_FALSE(keyframe(other.battle, lune, 0, pre_keyframe));
	CHECK(other.battle.view().counts.keyframes_after_stop == 2);

	// Anew the next turn
	world.turn(lune);
	CHECK(keyframe(owner.battle, lune, 0, hit_keyframe));
	CHECK(owner.game.combo_steps == std::vector<std::string>{ "read verdict", "read" });
}

TEST_CASE("a stopping verdict ends the hold of the hero's hit on another track that its owner skipped; one its owner "
		  "had goes on",
	"[game][battle]")
{
	// While the exit point waits for the verdict here, the hero's other tracks run on into keyframes the owner's stop
	// skipped
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& other = *world.host;
	owner.game.successful[{ lune, 1 }] = false;
	CHECK_FALSE(keyframe(other.battle, lune, 1, exit_keyframe));
	CHECK_FALSE(keyframe(other.battle, lune, 0, hit_keyframe));

	SECTION("skipped by the owner: the hold ends without the hit")
	{
		CHECK(keyframe(owner.battle, lune, 1, exit_keyframe));
		CHECK_FALSE(keyframe(owner.battle, lune, 0, hit_keyframe));
		world.star.deliver();
		world.run(2);
		CHECK(other.game.combo_steps == std::vector<std::string>{ "stops", "release exit", "drop" });
		CHECK(other.game.hero_hits_released.empty());
		CHECK(other.battle.view().hold.empty());
		world.run(1, Battle::hold_give_up_us);
		CHECK(other.peer.replicator.authority().owner(lune) != net::host_player);
	}
	SECTION("the owner's hit before its stop: it goes on")
	{
		CHECK(keyframe(owner.battle, lune, 0, hit_keyframe));
		CHECK(keyframe(owner.battle, lune, 1, exit_keyframe));
		world.star.deliver();
		world.run(2);
		CHECK(other.game.combo_steps == std::vector<std::string>{ "stops", "release exit", "write", "release" });
		CHECK(other.game.hero_hits_released == std::vector{ std::pair{ lune, std::uint8_t{ 0 } } });
		CHECK(other.battle.view().hold.empty());
	}
}

TEST_CASE(
	"a window open at its owner's stop has no result: its end goes on without one, the owner kept", "[game][battle]")
{
	// The stop ends the skill's timelines at the next tick: the owner's window never ends. Verso's FromFire has its
	// exit point 0.1 s before its window's real-time end, which a longer hold here lets through
	World world;
	world.start();
	world.turn(lune);
	BattlePeer& owner = world.client(0);
	BattlePeer& other = *world.host;
	owner.game.successful[{ lune, 0 }] = false;
	for (BattlePeer* peer : { &owner, &other })
	{
		CHECK(keyframe(peer->battle, lune, 0, pre_keyframe));
		peer->battle.combo_window_start(lune, 0);
	}

	SECTION("the end deferred behind the held exit point goes on when it fires again after the stop")
	{
		CHECK_FALSE(keyframe(other.battle, lune, 0, exit_keyframe));
		CHECK(other.battle.defer_keyframe(lune, 0, window_end));
		CHECK(keyframe(owner.battle, lune, 0, exit_keyframe));
		world.star.deliver();
		world.run(2);
		CHECK(other.game.combo_steps == std::vector<std::string>{ "stops", "release exit", "replay 3" });
		CHECK(other.battle.combo_window_end(lune, 0));
	}
	SECTION("an end before the exit point here, held, goes on at the stopping verdict")
	{
		CHECK_FALSE(other.battle.combo_window_end(lune, 0));
		CHECK(keyframe(owner.battle, lune, 0, exit_keyframe));
		world.star.deliver();
		world.run(2);
		CHECK(other.game.windows_released == std::vector{ std::pair{ lune, std::uint8_t{ 0 } } });
		CHECK(keyframe(other.battle, lune, 0, exit_keyframe));
		CHECK(other.game.combo_steps == std::vector<std::string>{ "release window", "stops" });
	}
	CHECK(other.battle.view().hold.empty());
	world.run(1, Battle::hold_give_up_us);
	CHECK(other.peer.replicator.authority().owner(lune) != net::host_player);
}

TEST_CASE("an exit point held 20 s for its owner's verdict: the host gives the owner up and decides it, a client goes "
		  "out of step",
	"[game][battle]")
{
	World world;
	world.start();

	SECTION("the host")
	{
		world.turn(lune);
		BattlePeer& host = *world.host;
		host.game.successful[{ lune, 0 }] = true;
		CHECK_FALSE(host.battle.hero_exit_point(lune, 0));
		world.run(1, 500'000);
		CHECK(host.game.exit_points_released.empty());
		world.run(1, Battle::hold_give_up_us);
		world.run();
		CHECK(host.peer.replicator.authority().owner(lune) == net::host_player);
		CHECK(host.game.combo_steps == std::vector<std::string>{ "read verdict", "release exit" });
		CHECK(host.battle.view().counts.exit_points == 1);
	}
	SECTION("a client")
	{
		world.turn(frey);
		CHECK_FALSE(world.client(0).battle.hero_exit_point(frey, 0));
		world.run(1, Battle::hold_give_up_us);
		CHECK(world.out_of_step == 1);
	}
}

TEST_CASE(
	"a hero's hit held 20 s for its owner's history: the host gives the owner up and goes on as the hero's owner, "
	"a client goes out of step",
	"[game][battle]")
{
	World world;
	world.start();

	SECTION("the host")
	{
		world.turn(lune);
		BattlePeer& host = *world.host;
		host.game.histories[lune] = { { true }, { false } };
		CHECK_FALSE(host.battle.hero_hit(lune, 0));
		world.run(1, 500'000);
		CHECK(host.game.hero_hits_released.empty());
		world.run(1, Battle::hold_give_up_us);
		world.run();
		CHECK(host.peer.replicator.authority().owner(lune) == net::host_player);
		CHECK(host.game.combo_steps == std::vector<std::string>{ "read", "release" });
		CHECK(host.battle.view().counts.combo_histories == 1);
	}
	SECTION("a client")
	{
		world.turn(frey);
		CHECK_FALSE(world.client(0).battle.hero_hit(frey, 0));
		world.run(1, Battle::hold_give_up_us);
		CHECK(world.out_of_step == 1);
	}
}

TEST_CASE("the same draws give the same seeds everywhere, other calls other seeds", "[game][battle]")
{
	World world;
	world.start();
	world.turn(frey);
	const auto host_first = world.host->battle.draw(0x1234, frey, {});
	const auto host_second = world.host->battle.draw(0x1234, frey, {});
	const auto client_first = world.client(0).battle.draw(0x1234, frey, {});
	const auto client_second = world.client(0).battle.draw(0x1234, frey, {});
	REQUIRE(host_first);
	CHECK(host_first == client_first);
	CHECK(host_second == client_second);
	CHECK(host_first != host_second);
	CHECK(world.host->battle.draw(0x1235, frey, {}) != world.host->battle.draw(0x1234, lune, {}));
	CHECK(world.host->battle.draw(0x1236, goblu, frey) != world.host->battle.draw(0x1236, goblu, lune));

	world.turn(lune);
	CHECK(world.host->battle.draw(0x1234, frey, {}) != host_first); // another turn

	world.host->battle.ended();
	CHECK_FALSE(world.host->battle.draw(0x1234, frey, {}));
}

// A random call's cost in a battle outside the trace, which the game's damage makes hundreds of in a frame: run by hand
// in Debug and Release (e33_game_tests "[perf]"), it prints the figure.
TEST_CASE("A battle draw's cost", "[.][perf]")
{
	World world;
	world.start();
	world.turn(frey);
	// As many sites and callers as a battle's damage has met
	constexpr std::uint64_t sites = 300;
	const std::array contexts{ frey, lune, goblu };
	for (std::uint64_t site = 0; site < sites; ++site)
	{
		for (const NetId context : contexts)
		{
			REQUIRE(world.host->battle.draw(site, context, {}));
		}
	}
	constexpr std::size_t draws = 100'000;
	const auto start = std::chrono::steady_clock::now();
	for (std::size_t i = 0; i < draws; ++i)
	{
		(void)world.host->battle.draw(i % sites, contexts[i % contexts.size()], goblu);
	}
	const auto time = std::chrono::steady_clock::now() - start;
	std::printf("battle draw: %.0f ns a draw\n",
		static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(time).count()) / draws);
}

TEST_CASE("hits that heroes land at once draw alike in whatever order each machine applies them", "[game][battle]")
{
	World world;
	world.start();
	world.turn(goblu);
	// Two jump counters on the enemy: each machine applies its own hero's at once, the other's when its verdict comes,
	// and the crit roll is drawn by the enemy's damage object
	const auto host_frey = world.host->battle.draw(0x1234, goblu, frey);
	const auto host_lune = world.host->battle.draw(0x1234, goblu, lune);
	const auto client_lune = world.client(0).battle.draw(0x1234, goblu, lune);
	const auto client_frey = world.client(0).battle.draw(0x1234, goblu, frey);
	REQUIRE(host_frey);
	CHECK(host_frey == client_frey);
	CHECK(host_lune == client_lune);
	CHECK(host_frey != host_lune);
}
