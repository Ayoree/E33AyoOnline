#pragma once

#include "net_id.hpp"
#include "replicator.hpp"
#include "subsystem.hpp"

#include <e33/core/log.hpp>
#include <e33/game/battle_view.hpp>
#include <e33/game/coop.hpp>
#include <e33/net/serialize.hpp>

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

// The shared battle: the same battle on every machine, its turns, actions, enemy actions, defense and combos, and the
// seeded draws; jump counters, free aim, the repair at the barrier and the defeat flows. No UE: the game side is a
// BattleGame.
namespace e33::game
{

inline constexpr std::size_t max_battle_name = 256;
inline constexpr std::size_t max_battle_list = 64;

// The defensive moves a hero's owner replays on the other machines.
enum class Move : std::uint8_t
{
	parry = 1,
	dodge,
	jump,
	gradient_parry,
	count,
};

// The hero's stance while its owner chooses: the character functions the owner's wheel and targeting call
// (EBattleTurnState pushed and popped).
enum class Stance : std::uint8_t
{
	choose_skill = 1, // OnStartChoosingSkill
	choose_item, // OnStartChoosingItem
	choose_ultimate, // OnStartChoosingUltimate
	stop_skill, // OnStopChoosingMagic
	stop_item, // OnStopChoosingItem
	stop_ultimate, // OnStopChoosingUltimate
	start_targeting, // OnStartTargeting
	stop_targeting, // OnStopTargeting
	count,
};

// A world enemy: its placed ID when it is placed in a level, else its EnemyGlobalID.
struct WorldEnemy
{
	NetId placed;
	std::string global_id;
	friend bool operator==(const WorldEnemy&, const WorldEnemy&) = default;
};

// One member of a battle party the start names (S_jRPG_PartySlot).
struct PartySlot
{
	std::string character; // CharacterHardcodedName
	std::uint8_t formation = 0; // E_jRPG_FormationType
	friend bool operator==(const PartySlot&, const PartySlot&) = default;
};

// What the battle's end gives (S_BattleRewardParameters).
struct BattleRewards
{
	double experience = 1.0;
	double gold = 1.0;
	bool progress_luminas = true;
	bool override_loot = false;
	std::vector<std::pair<std::string, std::int32_t>> loot; // AdditionalLootItems: an item's name and its count
	friend bool operator==(const BattleRewards&, const BattleRewards&) = default;
};

// What every machine needs to start the host's battle (FBattleStartParams).
struct BattleParams
{
	enum Flags : std::uint8_t
	{
		camera_intro = 1,
		flee_impossible = 2,
		back_to_exploration_on_lost = 4,
		allow_reserve_team = 8,
		resume_music = 16, // MusicParameters.ResumeExplorationMusicAfterBattle
	};
	std::string encounter_table; // the composite encounter table's path
	std::string encounter_row;
	WorldEnemy enemy;
	std::uint8_t engagement = 0; // E_jRPG_EngageTypes
	std::string battle_map; // the battle map actor's path, its soft reference
	std::vector<std::string> data_layers;
	std::uint8_t flags = 0;
	std::int32_t level_offset = 0;
	std::vector<PartySlot> party; // OverrideParty: a merchant's duel; empty, the game's party
	std::string music; // MusicParameters.Music, a soft reference; empty, the encounter's
	// AmbienceParameters' two BP_DataAsset_Ambience_C, by their paths; empty, none
	std::string ambience_start;
	std::string ambience_end;
	std::string post_battle; // GameActionPostBattle, a BP_PDT_GameAction_C asset's path; empty, none
	std::uint8_t transition = 0; // EBattleTransitionType
	// PostBattleGameFlowTransitionRequest: S_GameFlowTransitionType (0 none, 1 a black screen) and its fade-in
	std::uint8_t exit_transition = 0;
	double exit_fade_in = 0.0;
	BattleRewards rewards;
	friend bool operator==(const BattleParams&, const BattleParams&) = default;
};

struct Hero
{
	NetId id;
	std::string name; // CharacterHardcodedName
	friend bool operator==(const Hero&, const Hero&) = default;
};

// A hero's chosen action: the battle manager's SelectedAction and SelectedSecondaryAction, and the targets.
struct Action
{
	NetId hero;
	std::uint8_t type = 0; // E_jRPG_ActionType
	std::string secondary;
	std::vector<NetId> targets;
	// A skill's overcharge as its owner's skill wheel left it (BP_SkillState_C.IsOvercharged): only the owner's UI
	// updates it, and the skill reads it to consume a mechanic's resources (Lune's stains) or make its own
	bool overcharged = false;
	friend bool operator==(const Action&, const Action&) = default;
};
inline constexpr std::uint8_t action_defend = 2;
inline constexpr std::uint8_t action_flee = 4;
inline constexpr std::uint8_t action_skill = 5;
inline constexpr std::uint8_t action_skip_turn = 6;
// Not an E_jRPG_ActionType: the owner's free aim (StartFreeAimFromUI), replayed as an action is.
inline constexpr std::uint8_t action_free_aim = 0xFF;
// The actions the battle's actions manager runs itself (SelectAction), not RequestActionExecution.
[[nodiscard]] constexpr bool actions_manager_action(std::uint8_t type) noexcept
{
	return type == action_defend || type == action_flee || type == action_skip_turn;
}

// EBattleEndResult as StartBattleEndFlow gets it (CheckBattleEnd).
inline constexpr std::uint8_t battle_victory = 1;
inline constexpr std::uint8_t battle_defeat = 2;

// A hero's defense state at a hit, its immunity window relative to the sender's game time at the hit.
struct Guard
{
	enum Flags : std::uint8_t
	{
		parrying = 1,
		dodging = 2,
		jumping = 4,
		gradient_parrying = 8,
	};
	NetId hero;
	std::uint8_t flags = 0;
	float window_start_s = 0;
	float window_end_s = 0;
	friend bool operator==(const Guard&, const Guard&) = default;
};

// Where an enemy's hit waits for its owners' defense.
enum class HoldPoint : std::uint8_t
{
	keyframe, // an ActionEffect keyframe of the attacker's timeline
	director, // a sequence director's event on the attacker
	projectile, // a timeline event of an actor the attacker's hit is bound to
	flow, // an entry into the attacker's own code whose flow reaches a hit
};

// A character's battle state between two turns.
struct CharacterState
{
	struct Buff
	{
		std::string name; // its class's path
		NetId source; // the battle character of its instigator
		std::int32_t turns = 0; // TurnDuration
		std::int32_t stacks = 0;
		friend auto operator<=>(const Buff&, const Buff&) = default;
	};
	// One value of a hero's unique mechanic, named for the component's field
	struct Value
	{
		std::string name;
		std::int64_t value = 0;
		friend auto operator<=>(const Value&, const Value&) = default;
	};
	NetId id;
	double hp = 0;
	double ap = 0;
	std::int32_t shields = 0;
	std::int64_t break_bar = 0;
	bool dead = false;
	std::vector<Buff> buffs; // sorted
	std::vector<Value> mechanic; // in the component's order
	friend bool operator==(const CharacterState&, const CharacterState&) = default;
};

struct BattleState
{
	std::vector<CharacterState> characters;
	std::int64_t gradient_charges = 0;
	double gradient_progress = 0;
	friend bool operator==(const BattleState&, const BattleState&) = default;
};

// The owner's result in one combo window of its hero's skill.
struct Combo
{
	enum Flags : std::uint8_t
	{
		pressed = 1, // no press: the window was missed
		success = 2,
		perfect = 4,
		unopened = 8, // the skill's combo failed before the window's input began: it never opened
	};
	NetId hero;
	std::uint8_t track = 0;
	std::uint16_t window = 0;
	std::uint8_t flags = 0;
	float offset_s = 0; // the press's offset from the window's start; 0 before it
	friend bool operator==(const Combo&, const Combo&) = default;
};

// A hero's combo histories at one of its hits: the character's ComboSuccessHistory and ComboPerfectHistory, which the
// skill reads there.
struct ComboHistory
{
	std::vector<bool> successes;
	std::vector<bool> perfects;
	friend bool operator==(const ComboHistory&, const ComboHistory&) = default;
};

// One of the owner's free aim shots and what it hit.
struct Shot
{
	enum class Hit : std::uint8_t
	{
		none,
		character,
		external, // a free aim target a battle character registered
		scenery,
		count,
	};
	NetId hero;
	std::uint16_t ordinal = 0; // the hero's shots in this turn, from 1
	float gap_s = 0; // since the owner's previous shot
	Hit hit = Hit::none;
	NetId target; // the character hit, or the one that registered the external target
	std::uint8_t external = 0; // the target's index in that character's ExternalFreeAimTargetActors
	std::string component;
	std::array<double, 3> location{};
	std::array<double, 3> impact_point{};
	std::array<double, 3> normal{};
	std::array<double, 3> impact_normal{};
	std::string bone;
	friend bool operator==(const Shot&, const Shot&) = default;
};

// Where a hero aims in free aim: its LookX (yaw from its battle spot's facing) and LookY (pitch), degrees.
struct Look
{
	float x = 0;
	float y = 0;
	friend bool operator==(const Look&, const Look&) = default;
};

// The owner's look on the clock of its free aim, the one its shots' gaps run on: an entry of the aim stream.
struct LookSample
{
	std::uint32_t battle = 0;
	std::uint32_t turn = 0;
	std::uint8_t aim = 0; // the hero's free aims in that turn, from 1
	float clock_s = 0; // since that free aim's start
	Look look;
	friend bool operator==(const LookSample&, const LookSample&) = default;
};

// What the battle needs from the game. Game thread. Every call the mod makes this way passes the mod's own hooks.
class BattleGame
{
public:
	BattleGame() = default;
	BattleGame(const BattleGame&) = delete;
	BattleGame& operator=(const BattleGame&) = delete;
	virtual ~BattleGame() = default;

	// A client: start the host's battle; false when the game cannot start one now. `retried`: the game's own retry
	// kept the battle's parameters (its restart's start was held).
	[[nodiscard]] virtual bool start(const BattleParams& params, bool retried) = 0;
	enum class Engaged : std::uint8_t
	{
		started,
		no_enemy, // this game has no such world enemy
		cannot_start,
	};
	// The host: start a battle from its own world enemy, as the enemy does.
	[[nodiscard]] virtual Engaged engage(const WorldEnemy& enemy, std::uint8_t engagement) = 0;
	// The host: start a battle a client asked for with the parameters it sent (a merchant's duel, a story battle, an
	// engage of a world enemy this game has not loaded); false when it cannot.
	[[nodiscard]] virtual bool duel(const BattleParams& params) = 0;
	// Before a battle starts here: the next step of closing this game's menus, a victory's results screen first, one a
	// tick; true when none is open.
	[[nodiscard]] virtual bool close_menus() = 0;
	// What the game is busy with now (GameAdapter::busy).
	[[nodiscard]] virtual Busy busy() = 0;
	// Whether this machine's engine is paused (its pause menu, a tutorial card): its free aim does not start then.
	[[nodiscard]] virtual bool paused() = 0;
	// The battle party's heroes in party order.
	[[nodiscard]] virtual std::vector<Hero> heroes() = 0;
	// Every character in the battle with its state, and the battle's own, between two turns.
	[[nodiscard]] virtual BattleState state() = 0;
	// A client at its barrier: the host's state written over this machine's.
	virtual void repair(const BattleState& host) = 0;
	// Every tick of a shared battle, before the battle's own work.
	virtual void tick() = 0;
	// Start the next turn: the call the barrier held (AddInitativeToAllCharacters).
	virtual void next_turn() = 0;
	// Another player's action, in the current turn of its hero.
	virtual void run_action(const Action& action) = 0;
	// The host's choice for an enemy: its skill by debug name.
	virtual void run_enemy_skill(NetId character, const std::string& skill) = 0;
	// Another player's defensive move for its hero.
	virtual void defend(NetId hero, Move move) = 0;
	// A held hit goes on: these states put on, these heroes' defense cleared, then the hit.
	virtual void release_hit(NetId attacker, std::span<const Guard> guards, std::span<const NetId> cleared) = 0;
	// An AI attacker's code that a latent action resumed while its hit was held here runs, as the latent action
	// resumes it: `function` at `entry`.
	virtual void replay_entry(NetId attacker, const std::wstring& function, std::int32_t entry) = 0;
	// Another player's press in a combo window of its hero, with the owner's result.
	virtual void press_combo(const Combo& combo) = 0;
	// Another player's hero's combo failed before a window of its skill began: the hero's combo fails here too, so that
	// window and those after it do not open.
	virtual void interrupt_combos(NetId hero) = 0;
	// A held combo window end goes on.
	virtual void release_combo_window(NetId hero, std::uint8_t track) = 0;
	// A hero's combo window still open on `track` at that track's hit ends first, as its end phase would have; the
	// end's own step is taken already.
	virtual void end_combo_window(NetId hero, std::uint8_t track) = 0;
	// A hero's combo histories as they stand here, and its owner's written over them.
	[[nodiscard]] virtual ComboHistory combo_history(NetId hero) = 0;
	virtual void write_combo_history(NetId hero, const ComboHistory& history) = 0;
	// A held hit of a hero on `track` goes on.
	virtual void release_hero_hit(NetId hero, std::uint8_t track) = 0;
	// A keyframe of a hero's track that waited behind a hold on that track fires, as the track's timeline fires one.
	virtual void replay_keyframe(NetId hero, std::uint8_t track, std::uint8_t type) = 0;
	// Whether a hero's skill goes on at an exit point of `track` here (its timeline's IsSkillComboSuccessful), and its
	// owner's verdict written over it.
	[[nodiscard]] virtual bool combo_successful(NetId hero, std::uint8_t track) = 0;
	virtual void write_combo_successful(NetId hero, std::uint8_t track, bool successful) = 0;
	// A held exit point of a hero on `track` goes on.
	virtual void release_exit_point(NetId hero, std::uint8_t track) = 0;
	// A follower's trail: the character's current sequence plays at `rate`; a held one takes it at its release.
	virtual void set_sequence_rate(NetId character, float rate) = 0;
	// Each tick while a hold of the character's stands here, its held sequences play at `factor` of the rate they had
	// before its first hold: a slow motion, 0 once their time reached a call that waits behind the hold.
	virtual void slow_hold(NetId character, float factor) = 0;
	// A call of the character's that the game kept behind its hold (Battle::defer_call) is made now, through its hook.
	virtual void replay_call(NetId character, std::uint32_t call) = 0;
	// A held hit or exit point of a hero on `track` whose skill stopped: its hold ends without its call.
	virtual void drop_held_keyframe(NetId hero, std::uint8_t track) = 0;
	// Another player's hero takes the stance its owner's wheel or targeting gave it.
	virtual void stance(NetId hero, Stance stance) = 0;
	// The host: the current hero's choice was another player's, who is gone: the wheel opens here.
	virtual void reopen_choice() = 0;
	// Another player's hero counters its jump's attacker, its window put on first.
	virtual void jump_counter(NetId hero, NetId attacker) = 0;
	// Another player's free aim: whether its hero can shoot now, one shot with the owner's hit, the cancel.
	[[nodiscard]] virtual bool can_shoot(NetId hero) = 0;
	virtual void shoot(const Shot& shot) = 0;
	virtual void cancel_free_aim(NetId hero) = 0;
	// A hero's look while it aims here; nullopt when it does not.
	[[nodiscard]] virtual std::optional<Look> look(NetId hero) = 0;
	// Another player's hero aiming here takes its owner's look.
	virtual void set_look(NetId hero, Look look) = 0;
	// A client follows the host's choices after a defeat.
	virtual void retry() = 0;
	// The host: start the retried battle with the parameters its restart kept, the start its hold skipped; false when
	// the game cannot.
	[[nodiscard]] virtual bool restart() = 0;
	// The host did not retry: true when this game's encounter goes back to exploration on a loss and it went too (else
	// the host loads its last save, which reaches this game).
	[[nodiscard]] virtual bool decline() = 0;
	virtual void send_reserve(bool send) = 0;
	virtual void abandon() = 0;
	// The battle's foremost enemy's name in the game's language: the first boss, else the enemy of the lowest battle
	// spot; empty while none is spawned.
	[[nodiscard]] virtual std::string enemy_name() = 0;
};

class Battle final : public Subsystem
{
public:
	static constexpr std::uint8_t subsystem_id = 4;
	static constexpr std::uint8_t aim_stream = 5; // the owner's look in free aim
	static constexpr std::size_t max_looks = 4096;
	static constexpr std::uint64_t start_give_up_us = 20'000'000;
	static constexpr std::uint64_t ready_give_up_us = 20'000'000;
	// A hold waits for its owner's message with no timeout; an owner silent this long is out of the battle.
	static constexpr std::uint64_t hold_give_up_us = 20'000'000;
	static constexpr std::uint64_t enemy_lead_margin_us = 30'000;
	// The host sends an enemy's choice once every client's own AI made it too, or after this.
	static constexpr std::uint64_t enemy_wait_give_up_us = 500'000;
	static constexpr std::uint64_t waiting_shown_us = 200'000;
	static constexpr std::uint64_t end_grace_us = 3'000'000;
	// A follower plays a sequence's start at this rate until it trails its deciders by the lead.
	static constexpr float trail_rate = 0.5f;
	// A held attack plays on at this share of its rate, decaying with this time constant, so its drift past the held
	// hit stays under their product of sequence time.
	static constexpr float slow_rate = 0.25f;
	static constexpr std::uint64_t slow_decay_us = 200'000;
	// The share of its rate a held attack plays at `held_us` into its hold.
	[[nodiscard]] static float slow_factor(std::uint64_t held_us) noexcept;

	struct Callbacks
	{
		std::function<std::uint64_t()> host_time_us; // the host's clock (a client's estimate)
		std::function<std::uint64_t()> now_us; // this machine's steady clock
		// The host: the clients in its game, and the largest one-way latency among them.
		std::function<std::vector<net::PlayerId>()> clients_in_game;
		std::function<std::uint64_t()> largest_one_way_us;
		// The host: the clients on their way into its game (joining, or getting it again).
		std::function<std::vector<net::PlayerId>()> clients_coming;
		// The host: its own map change is under way, the clients in its game loading the destination with it.
		std::function<bool()> traveling;
		// The player that has a party member.
		std::function<std::optional<net::PlayerId>(std::string_view)> owner_of;
		// The host: a shared battle ended here with clients in its game; the check after it may start. `asked_by`: the
		// client whose story event asked for the battle and goes on after it.
		std::function<void(std::optional<net::PlayerId> asked_by)> ended;
		// The host: that client's story event is over after the battle it asked for; the check no longer waits for it.
		std::function<void(net::PlayerId)> story_over;
		// A client: its battle went another way than the host's, which is over; the host's game must come again.
		std::function<void()> out_of_step;
		// The host: a client that cannot follow its retry gets the host's game again, unasked.
		std::function<void(net::PlayerId)> give_game;
		// A client: the host gives this game its own without being asked (a retry it cannot follow).
		std::function<void()> game_coming;
		// The host: a battle starts here, with clients in its game or none.
		std::function<void()> starting;
	};

	Battle(Replicator& replicator, BattleGame& game, Callbacks callbacks);

	[[nodiscard]] std::uint8_t id() const noexcept override
	{
		return subsystem_id;
	}
	[[nodiscard]] std::string_view name() const noexcept override
	{
		return "battle";
	}

	// In a shared battle on this machine: the mod's hooks act only then.
	[[nodiscard]] bool active() const noexcept
	{
		return m_active;
	}
	// The shared battle's number while active().
	[[nodiscard]] std::uint32_t number() const noexcept
	{
		return m_battle;
	}
	[[nodiscard]] std::vector<net::PlayerId> players() const; // the host first, then the battle's clients
	// This machine's player owns `hero` (the ownership table).
	[[nodiscard]] bool controls(NetId hero) const;
	// `player` owns one of the battle's heroes. A member with none is waited for at no barrier, enemy pick or restart.
	[[nodiscard]] bool has_hero(net::PlayerId player) const;
	// A hero's name, else the NetId's text.
	[[nodiscard]] std::string name_of(NetId id) const;

	// --- What the game side reports ---

	// The host: the game is starting a battle, before it runs; with a client in its game a shared battle begins.
	void host_starting(const BattleParams& params);
	// A client: its own world enemy wants a battle with these parameters, as its StartBattle builds them; the host
	// starts it from its own enemy, else from them.
	void engage_requested(const BattleParams& params);
	// A client: its merchant starts a duel with these parameters; the host is asked.
	void duel_requested(const BattleParams& params);
	// A client: its dialogue or a game action starts a battle with these parameters; the host is asked and starts it
	// once it can.
	void story_battle_requested(const BattleParams& params);
	// A merchant's duel may offer `character` to this machine's player: in a session, only the player's own.
	[[nodiscard]] bool duel_choice(std::string_view character) const;
	// The battle ended on this machine.
	void ended();
	// The game started the battle's end flow (StartBattleEndFlow) with this EBattleEndResult.
	void ending(std::uint8_t result);
	// This machine's game changed map: any battle it had is over, and any start the host sent with it.
	void world_changed();
	// The host: the party's members changed hands; the battle's heroes follow at the next turn's barrier.
	void owners_changed();
	// The battle's heroes changed (the reserve team came); the host gives the new ones their owners.
	void heroes_changed(const std::vector<Hero>& heroes);
	// The game wants the next turn; its call was held.
	void turn_requested();
	// A turn starts with `character`: the character it must have.
	[[nodiscard]] NetId turn_starting(NetId character);
	// A hero's turn reaches its choice: true when this player chooses (the wheel opens), false when another player's
	// action comes instead.
	[[nodiscard]] bool player_choice(NetId hero);
	// The owner chose an action for its hero.
	void chose(const Action& action);
	// The owner's wheel or targeting changed its hero's stance.
	void stance(NetId hero, Stance stance);
	// An AI character's turn reached its action (PerformActionByAI_Internal).
	void ai_acting(NetId character);
	// The game is about to run an enemy's skill; its call was held.
	void enemy_skill(NetId character, const std::string& skill);
	// An own hero's defensive move succeeded.
	void defended(NetId hero, Move move);
	// A sequence of a character started here (OnBattleSequenceStarts), with the heroes it may touch as its start
	// targets them. The current character's in its turn: a decider (an own hero's, or an AI's touching an own hero)
	// sends started, a follower trails the deciders.
	void sequence_started(NetId character, std::span<const NetId> touched);
	// That character's sequence ended here.
	void sequence_ended(NetId character);
	// An enemy's hit at a hold point: the heroes it may touch, and this machine's own heroes' states. The guards of
	// other owners to put on before the hit goes on now, or nullopt: the hit is held until release_hit.
	struct HitRelease
	{
		std::vector<Guard> guards;
	};
	[[nodiscard]] std::optional<HitRelease> hit(
		NetId attacker, std::span<const NetId> touched, std::vector<Guard> own, HoldPoint point = HoldPoint::keyframe);
	// A latent action of an AI attacker resumes its code (`function` at `entry`) while one of its hits is held here:
	// true defers it, its call skipped, and it runs through replay_entry once the attacker's holds go on, in order
	// with the others deferred, a later hold of that attacker keeping the rest behind it. The attacker's own script
	// then waits behind its held hit as its sequence does: the next part of an attack must not take the held hit's
	// target and flags, or end the action before it.
	[[nodiscard]] bool defer_entry(NetId attacker, std::wstring function, std::int32_t entry);
	// A call the game keeps (`call`, its own number) that a held character's slow motion reached: an AI attacker's
	// keyframe or director event while one of its hits is held here, any character's sequence end while one of its
	// holds stands. True defers it: it is made through replay_call once the character's holds go on, in order with
	// its deferred entries, a later hold keeping the rest behind it; until then its sequence stands still.
	[[nodiscard]] bool defer_call(NetId character, std::uint32_t call);
	// A hero's jump counter window opened here, against `attacker`.
	void jump_window(NetId hero, NetId attacker);
	// The owner: its hero countered, or its window closed with no counter.
	void jump_countered(NetId hero, NetId attacker);
	void jump_missed(NetId hero, NetId attacker);
	// The owner's free aim: it started, a shot (its ordinal and gap are the battle's), the cancel.
	void free_aim_started(NetId hero);
	void shot_fired(Shot shot);
	void free_aim_cancelled(NetId hero);
	// A hero's free aim ended here and its turn went back to its choice.
	void free_aim_ended(NetId hero);
	// A combo window of a hero's skill here: its input begins (its pre keyframe; interrupted: the skill's combo failed
	// here before it, so it never opens), it starts, it ends; at the end false holds it until release_combo_window.
	void combo_window_pre(NetId hero, std::uint8_t track, bool interrupted);
	void combo_window_start(NetId hero, std::uint8_t track);
	[[nodiscard]] bool combo_window_end(NetId hero, std::uint8_t track);
	// The owner pressed in its hero's combo window (its TryActivate result).
	void combo_pressed(NetId hero, std::uint8_t track, bool success, bool perfect);
	// A hit of a hero here (an ActionEffect keyframe of its timeline on `track`): true when it goes on now, a window
	// still open on that track ended first and the owner's combo histories sent or written; false holds it until
	// release_hero_hit. Numbered per track: the game ticks the timelines in track order, so two tracks' hits within
	// one frame come in another order than on a machine that runs them in two.
	[[nodiscard]] bool hero_hit(NetId hero, std::uint8_t track);
	// A keyframe of a hero's track that fires while a hit, an exit point or a window's end of that track is held here
	// (the paused sequence's time had reached it): true defers it, its call skipped, and it fires again through
	// replay_keyframe once the hold goes on, in order with the others deferred, a later hold of that track keeping the
	// rest behind it.
	[[nodiscard]] bool defer_keyframe(NetId hero, std::uint8_t track, std::uint8_t type);
	// An exit point of a hero here (a ComboExitPoint keyframe on `track`), numbered per track in the turn as its hits:
	// true when it goes on now, the owner's verdict (whether the skill goes on there) sent or written; false holds it
	// until release_exit_point.
	[[nodiscard]] bool hero_exit_point(NetId hero, std::uint8_t track);
	// A pre, hit or exit point keyframe of a hero whose skill an exit point stopped in this turn: true skips it, as
	// every machine does, the stop landing only at the next tick.
	[[nodiscard]] bool stopped_keyframe(NetId hero, std::uint8_t track);
	// A draw of a Kismet random function: the seed for the C runtime, or nullopt outside a shared battle. `source`: the
	// character whose hit is being applied, none outside one, so hits that several players' heroes land at once draw
	// alike whatever order each machine applies them in.
	[[nodiscard]] std::optional<std::uint32_t> draw(std::uint64_t site, NetId context, NetId source);
	// A defendable hit on another player's hero came outside every hold point: its local outcome stands.
	void outside_hold_point(NetId hero);
	// The host chose after a defeat: every client follows. `reload`: the retry loads the save its trigger zone's game
	// action made rather than restarting on the spot (RequestRestartCurrentEncounter).
	void retry_chosen(bool reload);
	// The host: its retry's restart is starting the battle. True while a client in its game is not ready for it: the
	// call is skipped and made again once every one is.
	[[nodiscard]] bool hold_restart();
	void decline_chosen();
	void reserve_chosen(bool send);
	void abandon_chosen();
	// A client: its own abandon was refused (the corner notice).
	void abandon_refused();
	// A client: the game's own retry runs; its restart's start waits for the host's.
	[[nodiscard]] bool retry_pending() const noexcept
	{
		return m_retrying;
	}

	// Every tick: the barrier, the scheduled enemy actions and replays, the holds and their give-ups.
	void update();

	void on_event(const wire::Event& event) override;
	void on_request(net::PlayerId from, const wire::Request& request) override;
	[[nodiscard]] bool forwarded(std::uint8_t type) const noexcept override;
	void on_forwarded(net::PlayerId origin, const wire::Request& request) override;
	void on_state(NetId id, std::uint8_t stream, std::span<const std::byte> bytes, std::uint64_t host_time_us) override;
	void write_state(std::vector<wire::StateEntry>& out) override;
	void reset() override;
	void player_left(net::PlayerId player) override;

	[[nodiscard]] BattleView view() const;

private:
	enum class Type : std::uint8_t
	{
		start = 1, // event
		engage = 2, // request
		ready = 3, // request
		turn = 4, // event
		action = 5, // request, forwarded
		enemy_action = 6, // event
		defense = 7, // request, forwarded
		guard = 8, // request, forwarded
		combo = 9, // request, forwarded
		stance = 10, // request, forwarded
		end = 11, // event
		jump = 12, // request, forwarded
		free_aim = 13, // request, forwarded
		shot = 14, // request, forwarded
		repair = 15, // event, to one client
		retry = 16, // event
		reserve = 17, // event
		abandon = 18, // event
		decline = 19, // event
		duel = 20, // request
		retried = 21, // request
		story_battle = 22, // request
		combo_history = 23, // request, forwarded
		combo_exit = 24, // request, forwarded
		story_over = 25, // request
		enemy_picked = 26, // request
		started = 27, // request, forwarded
	};
	enum class FreeAim : std::uint8_t
	{
		start = 1,
		cancel,
	};
	enum class Jump : std::uint8_t
	{
		pressed = 1,
		missed,
	};

	struct EnemyChoice
	{
		std::uint32_t turn = 0;
		NetId character;
		std::uint32_t ordinal = 0; // the character's skill calls in that turn, from 1
		std::string skill;
		std::uint64_t at_us = 0; // host time
		bool ran = false;
		bool sent = true; // the host: false while it waits for the clients' own picks
		std::uint64_t picked_us = 0; // the host: its own pick, on its steady clock
	};
	using HitKey = std::tuple<std::uint32_t, NetId, std::uint16_t>; // turn, attacker, hit
	using WindowKey = std::pair<NetId, std::uint8_t>; // hero, track
	using ComboKey = std::tuple<std::uint32_t, NetId, std::uint8_t, std::uint16_t>; // turn, hero, track, window
	// A random call's site, the battle character it runs for and the hit it is in: hashed, as every draw looks it up
	struct DrawKey
	{
		std::uint64_t site = 0;
		NetId context;
		NetId source;
		friend bool operator==(const DrawKey&, const DrawKey&) = default;
	};
	struct DrawKeyHash
	{
		[[nodiscard]] std::size_t operator()(const DrawKey& key) const noexcept
		{
			const NetIdHash id;
			return static_cast<std::size_t>(key.site * 0x9E37'79B9'7F4A'7C15ull) ^ id(key.context)
				   ^ (id(key.source) << 1);
		}
	};
	struct HeldHit
	{
		NetId attacker;
		std::uint16_t ordinal = 0;
		std::set<net::PlayerId> needed; // the other owners of the heroes it may touch
		std::vector<NetId> touched;
		std::uint64_t since_us = 0;
		HoldPoint point = HoldPoint::keyframe;
	};
	struct JumpWindow
	{
		NetId attacker;
		bool verdict = false; // the owner's came
	};
	struct EarlyJump
	{
		NetId hero;
		NetId attacker;
		Jump result = Jump::missed;
	};
	// Another player's free aim, step by step: a shot, or the cancel after the shots before it (its gap the shot's)
	struct AimStep
	{
		std::uint32_t turn = 0;
		std::uint32_t after = 0; // the hero's actions that came before it in the turn, its free aim's start the last
		bool cancel = false;
		Shot shot;
	};
	struct Window
	{
		std::uint16_t ordinal = 0; // the track's windows in this turn, from 1, counted at their pre keyframes
		std::uint64_t started_us = 0; // local
		bool input = false; // from its pre keyframe to its end: a press then is this window's
		bool open = false; // from its start
		bool pressed = false; // the owner pressed in it
		bool replayed = false; // another player's result was replayed here
		bool held = false;
		std::uint64_t held_since_us = 0;
	};
	// Another player's hero's hit, held for its owner's combo histories, or its exit point, for its owner's verdict
	struct HeldHeroHit
	{
		NetId hero;
		std::uint8_t track = 0;
		std::uint16_t ordinal = 0;
		std::uint64_t since_us = 0;
		bool exit_point = false;
	};
	// A latent resume of the attacker's ubergraph `function` at `entry`, or a call the game keeps
	struct DeferredEntry
	{
		std::wstring function;
		std::int32_t entry = 0;
		std::optional<std::uint32_t> call;
	};
	// The host's on-the-spot retry: its restart's start waits until every client in its game at the retry has answered
	// and every one in or on its way into it with a hero follows it or has the host's game
	struct Restart
	{
		std::uint32_t battle = 0;
		std::set<net::PlayerId> clients; // in or coming into the host's game at the retry, until they leave the session
		std::set<net::PlayerId> unanswered;
		bool held = false; // the restart's start came and was skipped
		std::vector<std::string> heroes; // the battle's, by name
		std::set<net::PlayerId> owners; // the clients with a hero at the retry
	};
	// The host: a client's engage or duel, kept until this game's menus are closed
	struct KeptStart
	{
		net::PlayerId from = 0;
		Type type = Type::engage;
		BattleParams params;
	};
	using SequenceKey = std::tuple<std::uint32_t, NetId, std::uint16_t>; // turn, character, sequence
	// A decider's start of a sequence as it came here, and the decider's frame it crossed
	struct Started
	{
		std::uint64_t at_us = 0;
		std::uint64_t frame_us = 0;
	};
	// The sequence this machine follows, at trail_rate since its start here
	struct Trail
	{
		NetId character;
		std::uint16_t sequence = 0;
		std::set<net::PlayerId> deciders;
		std::uint64_t since_us = 0;
	};
	enum class Role : std::uint8_t
	{
		none,
		decider,
		follower,
	};

	[[nodiscard]] bool is_host() const noexcept;
	[[nodiscard]] net::PlayerId local() const noexcept;
	void begin(std::uint32_t battle, std::uint64_t seed, const BattleParams& params);
	// The host: each hero to the player that has it, the rest to the players with the fewest.
	void assign_owners(bool starting);
	void new_turn(std::uint32_t turn, NetId character);
	void forget_started_turns();
	void finish();
	// The host emits it to everyone, a client asks the host, whose network thread forwards a forwarded type.
	void send(Type type, const std::vector<std::byte>& payload);
	void send_combo(Combo combo);
	// The owner's result for a window that has begun here: its press replayed, or its combo failed as it did before.
	void replay_combo(NetId hero, std::uint8_t track, Window& window, const Combo& combo, std::string_view when);
	// Before a hero's hit goes on: a window still open on its track ends, then the owner sends its combo histories or
	// the others write the owner's.
	void before_hero_hit(NetId hero, std::uint8_t track, std::uint16_t ordinal);
	// The owner's histories for that hit and the result of the window open on its track are here (always for the
	// owner).
	[[nodiscard]] bool hero_hit_ready(NetId hero, std::uint8_t track, std::uint16_t ordinal) const;
	// Before a hero's exit point goes on: the owner sends its verdict or the others write the owner's; one that stops
	// the skill skips the hero's later keyframes.
	void at_exit_point(NetId hero, std::uint8_t track, std::uint16_t ordinal);
	[[nodiscard]] bool exit_point_ready(NetId hero, std::uint8_t track, std::uint16_t ordinal) const;
	// An exit point stopped the hero's skill in this turn, here or, by its verdict here, on its owner's machine. The
	// stop ends the skill's timelines at the next tick, so a window open at it has no result.
	[[nodiscard]] bool owner_stopped(NetId hero) const;
	// A hit, an exit point or a window's end of that track is held here.
	[[nodiscard]] bool track_held(NetId hero, std::uint8_t track) const;
	// After a hold of the track went on: its deferred keyframes fire in order until one is held again.
	void replay_deferred(NetId hero, std::uint8_t track);
	// A hit of that AI attacker is held here.
	[[nodiscard]] bool attacker_held(NetId attacker) const;
	// A hit of that character, an exit point or a window's end of one of its tracks is held here.
	[[nodiscard]] bool holding(NetId character) const;
	// After a hold of the character went on: its deferred entries and calls run in order until it holds again.
	void replay_entries(NetId character);
	// Each held character's slow motion for this tick.
	void update_slow();
	// Another player's forwarded type: the host's own as an event, a client's as its request or forwarded.
	[[nodiscard]] bool received(net::PlayerId origin, Type type, net::Reader& reader);
	void accept_action(net::PlayerId origin, std::uint32_t turn, Action action);
	void accept_defense(net::PlayerId origin, NetId hero, Move move);
	void accept_guards(
		net::PlayerId origin, std::uint32_t turn, NetId attacker, std::uint16_t ordinal, std::vector<Guard> guards);
	void accept_combo(net::PlayerId origin, std::uint32_t turn, Combo combo);
	void accept_history(net::PlayerId origin, std::uint32_t turn, NetId hero, std::uint8_t track, std::uint16_t ordinal,
		ComboHistory history);
	void accept_exit(
		net::PlayerId origin, std::uint32_t turn, NetId hero, std::uint8_t track, std::uint16_t ordinal, bool went_on);
	void accept_stance(net::PlayerId origin, std::uint32_t turn, NetId hero, Stance stance);
	void accept_started(
		net::PlayerId origin, std::uint32_t turn, NetId character, std::uint16_t sequence, std::uint32_t frame_us);
	// The trail's lag (the sequence time its rate lost) covers each decider's start as it came here, from the trail's
	// own start, plus the frames on a guard's way: the decider's and this machine's
	[[nodiscard]] bool trailing(const Trail& trail) const;
	void update_trail();
	// The trail ends; `restore`: its sequence plays at rate 1 again
	void end_trail(std::string_view why, bool restore = true);
	// A hold of that character's, counted by this machine's role in its sequence; it ends a trail of that sequence
	void count_hold(NetId character);
	// Another player's actions for its hero in that turn that came here so far.
	[[nodiscard]] std::uint32_t actions_came(std::uint32_t turn, NetId hero) const;
	void accept_jump(net::PlayerId origin, std::uint32_t turn, NetId hero, NetId attacker, Jump result);
	void accept_free_aim(net::PlayerId origin, std::uint32_t turn, NetId hero, FreeAim kind, float gap_s);
	void accept_shot(net::PlayerId origin, std::uint32_t turn, Shot shot);
	// Another player's jump windows against `attacker` whose verdict has not come.
	[[nodiscard]] std::vector<NetId> pending_jumps(NetId attacker) const;
	[[nodiscard]] bool hit_complete(const HeldHit& held) const;
	void give_up(net::PlayerId player, std::string_view why, core::log::Level level = core::log::Level::warn);
	// A client: its battle cannot follow the host's any more; the host's game must come again, asked for unless the
	// host sends it anyway.
	void go_out_of_step(std::string_view why, bool ask = true);
	// A ready request or repair can span several ordered messages.
	bool send_turn_state(net::PlayerId player, std::uint32_t turn, BattleState& state);
	bool receive_turn_state(net::PlayerId player, net::Reader& reader);
	// The host: a client's battle state against its own for the same turn; a difference sends the client a repair.
	void compare_state(net::PlayerId player, std::uint32_t turn, const BattleState& theirs);
	// A client: the host's state for the next turn, written here.
	void apply_repair(std::uint32_t turn, const BattleState& host);
	// The battle state of this machine, its buffs in order.
	[[nodiscard]] BattleState own_state();
	// The fields that differ between two battle states, named for the log.
	[[nodiscard]] std::vector<std::string> differences(const BattleState& here, const BattleState& there) const;
	void host_ended(std::uint32_t battle);
	void update_host_end();
	// The restart waits for that client to play: it had a hero at the retry, or a party member of its is a hero
	[[nodiscard]] bool restart_waits(const Restart& restart, net::PlayerId client) const;
	void update_restart();
	// The host: a client's engage or duel kept, one at a time
	void keep_start(KeptStart kept);
	// The host: the kept engage or duel dropped once it cannot start, carried out once this game's menus are closed
	void update_kept_start();
	void start_for(const KeptStart& kept);
	// The host: the clients' story battles out of its game dropped, the first started once this game can
	void update_story_battles();
	// A client: story_over at the first safe moment after the battle its request started
	void update_story_over();
	void drop_members();
	// The host: the members with a hero not ready for `turn`
	[[nodiscard]] std::vector<net::PlayerId> late_members(std::uint32_t turn) const;
	void update_barrier();
	void update_actions();
	void update_stances();
	// The host: send each enemy choice every client's own AI has made too, or that waited enemy_wait_give_up_us.
	void send_enemy_choices();
	void update_enemy_choices();
	void update_hits();
	void update_windows();
	void update_hero_hits();
	void update_jumps();
	void update_aim();
	void update_look();
	[[nodiscard]] const Guard* find_guard(const HitKey& key, net::PlayerId owner, NetId hero) const;
	[[nodiscard]] bool has_guards(net::PlayerId owner, const HitKey& key) const;
	void release(const HeldHit& held);
	// For the trace
	[[nodiscard]] static std::string_view type_name(Type type) noexcept;
	[[nodiscard]] static std::string kept_text(const KeptStart& kept);
	[[nodiscard]] std::string names_of(std::span<const NetId> ids) const;
	[[nodiscard]] std::string action_text(const Action& action) const;
	[[nodiscard]] std::string guards_text(std::span<const Guard> guards) const;
	[[nodiscard]] std::string shot_text(const Shot& shot) const;

	Replicator& m_replicator;
	BattleGame& m_game;
	Callbacks m_callbacks;

	bool m_active = false;
	std::uint32_t m_battle = 0; // the host: the last battle's number; a client: the current one
	std::uint64_t m_seed = 0;
	std::vector<Hero> m_heroes;
	std::string m_enemy; // the battle's foremost enemy's name, once spawned
	std::set<net::PlayerId> m_members; // the clients in the battle
	bool m_owners_changed = false; // the host: grant the heroes again at the next barrier
	std::optional<BattleParams> m_pending_start; // a client: the host's battle, not started here yet
	std::uint64_t m_start_since_us = 0;
	std::uint32_t m_local_battle = 0; // a client: the host's battle this game runs, until it ends here
	std::uint32_t m_ran_battle = 0; // a client: the last host battle this game ran, after its end too
	std::uint8_t m_end_flow = 0; // the EBattleEndResult of this game's end flow, 0 before it
	std::optional<std::uint64_t> m_host_ended_us; // a client: the host's end of m_local_battle came then
	bool m_out_of_step = false; // a client: its battle went another way; none until the host's game comes again

	std::uint32_t m_turn = 0; // the turn running here
	NetId m_turn_character;
	bool m_ready = false; // this machine asked for turn m_turn + 1
	std::uint64_t m_ready_since_us = 0;
	std::map<net::PlayerId, std::uint32_t> m_ready_for; // the host: the turn each client asked for
	// The host: its own battle state at the barrier before a turn, and a client's that came before it
	std::optional<std::pair<std::uint32_t, BattleState>> m_own_state;
	std::map<net::PlayerId, std::pair<std::uint32_t, BattleState>> m_early_states;
	struct PartialState
	{
		std::uint32_t turn = 0;
		std::uint32_t size = 0;
		std::vector<std::byte> bytes;
	};
	std::map<net::PlayerId, PartialState> m_partial_states;
	std::string m_state_difference; // the last one
	std::string m_repair; // the last repair: sent (the host) or written (a client)
	bool m_retrying = false; // a client: the game's own retry runs, its restart waits for the host's start
	bool m_declining = false; // a client: it follows the host back to exploration after a defeat
	bool m_reloading = false; // a client: the host's retry loads the battle's save, which comes here as a travel
	std::optional<Restart> m_restart;
	std::optional<KeptStart> m_kept_start;
	std::map<net::PlayerId, BattleParams> m_story_battles; // the host: clients' story battles not started yet
	std::optional<net::PlayerId> m_starting_for; // the host: the client whose story battle it is starting
	std::optional<net::PlayerId> m_asked_by; // the host: the client whose story event asked for the battle running
	std::map<net::PlayerId, std::uint32_t>
		m_asked_battles; // the host: each client's asked battle, until its story_over
	bool m_story_battle_asked = false; // a client: its story event's battle waits for the host's start
	std::optional<std::uint32_t> m_story_battle; // a client: the battle that started while it waited, until story_over
	bool m_story_battle_ended = false; // a client: m_story_battle ended here
	// A client: the host's turns not started here yet, in order. A turn can start inside another's (the game's base
	// PerformActionByAI starts the next one), so two can come at once.
	std::deque<std::pair<std::uint32_t, NetId>> m_next;
	bool m_choice_ready = false; // another player's hero reached its choice here, its action not run yet
	bool m_choice_reached = false; // the same for the whole turn: its stances may come
	std::set<NetId> m_ai_acting; // the AI characters whose action began in this turn

	std::vector<std::pair<std::uint32_t, Action>> m_actions; // others' actions waiting for their turn here
	// Others' stances, in order, the same way; each with the count of its hero's actions that came before it
	std::vector<std::tuple<std::uint32_t, NetId, Stance, std::uint32_t>> m_stances;
	std::map<std::pair<std::uint32_t, NetId>, std::uint32_t> m_actions_came; // others' actions by turn and hero
	std::uint32_t m_actions_run = 0; // others' actions run here in this turn
	std::vector<EnemyChoice> m_enemy_choices;
	std::map<std::tuple<std::uint32_t, NetId, std::uint32_t>, std::string> m_local_choices; // a client's own AI
	// The host: the clients whose own AI made that pick (turn, character, call)
	std::map<std::tuple<std::uint32_t, NetId, std::uint32_t>, std::set<net::PlayerId>> m_enemy_picks;
	std::map<NetId, std::uint32_t> m_enemy_calls; // the enemy skill calls of this turn, by character
	std::map<NetId, std::uint16_t> m_hit_ordinals;
	std::map<HitKey, std::map<net::PlayerId, std::vector<Guard>>> m_guards;
	std::vector<HeldHit> m_held_hits;
	std::map<WindowKey, Window> m_windows;
	std::map<ComboKey, Combo> m_combos; // others' results
	std::map<WindowKey, std::uint16_t> m_hero_hits; // each hero's hits on each track in this turn
	std::map<ComboKey, ComboHistory> m_histories; // others' combo histories, by turn, hero, track and hit
	std::map<WindowKey, std::uint16_t> m_exit_points; // each hero's exit points on each track in this turn
	std::map<ComboKey, bool> m_verdicts; // others' exit point verdicts (went on), by turn, hero, track and exit point
	std::set<NetId> m_stopped; // the heroes whose skill an exit point stopped in this turn
	std::vector<HeldHeroHit> m_held_hero_hits;
	std::map<WindowKey, std::deque<std::uint8_t>> m_deferred; // keyframe types behind a held hit or window end
	// AI attackers' latent resumes behind a held hit, and the calls a held character's slow motion reached
	std::map<NetId, std::deque<DeferredEntry>> m_deferred_entries;
	std::map<NetId, float> m_slowed; // each held character's slow motion at the last update
	std::unordered_map<DrawKey, std::uint32_t, DrawKeyHash> m_draw_counts;
	std::map<NetId, JumpWindow> m_jump_windows; // the windows opened in this turn, by hero
	std::deque<EarlyJump> m_early_jumps; // verdicts that came before their window opened here, in order
	std::vector<std::pair<NetId, NetId>> m_jump_replays; // others' counters to replay at the next tick: hero, attacker
	std::map<NetId, std::uint16_t> m_shots_fired; // the owner: its heroes' shots in this turn
	std::uint64_t m_last_shot_us = 0; // the owner: its previous shot
	std::deque<AimStep> m_aim_steps; // others' free aim, in order
	NetId m_aiming; // the hero whose free aim was replayed here in this turn
	std::uint64_t m_last_replay_us = 0;
	std::uint8_t m_aims_replayed = 0; // in this turn
	bool m_aim_replaying = false; // from its start to its end here
	float m_aim_clock_s = 0; // the owner's clock at the last step replayed
	std::deque<LookSample> m_looks; // others' looks, in their order
	NetId m_own_aim; // the owner: its hero in free aim
	std::uint8_t m_own_aims = 0; // in this turn
	std::uint64_t m_own_aim_us = 0; // its start
	std::uint64_t m_last_update_us = 0;
	std::uint64_t m_frame_us = 0; // this machine's last frame: the time between its last two updates
	std::uint16_t m_sequences = 0; // the current character's sequence starts in this turn
	Role m_role = Role::none; // this machine's in the current character's last sequence
	std::optional<Trail> m_trail;
	std::map<SequenceKey, std::map<net::PlayerId, Started>> m_started; // the deciders' starts that came here

	BattleView::Counts m_counts;
	std::uint64_t m_abandon_refused_us = 0;
};

[[nodiscard]] std::string_view to_string(Move move) noexcept;
[[nodiscard]] std::string_view to_string(Stance stance) noexcept;

} // namespace e33::game
