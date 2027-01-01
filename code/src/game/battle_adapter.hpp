#pragma once

#include "battle.hpp"
#include "game_adapter.hpp"
#include "game_over_adapter.hpp"
#include "reflected.hpp"

#include <e33/ue/hooks.hpp>
#include <e33/ue/maps.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/script.hpp>

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// The shared battle on the real game: the hooks on the battle manager, the battle characters, their sequence timelines,
// the projectiles and the world enemies; holding an attack at a hit; the seeded draws of the Kismet random functions;
// jump counters, free aim, the battle state and its repair, the defeat flows. Game thread only.
namespace e33::game
{

class Avatars;

class BattleAdapter final : public BattleGame
{
public:
	using AddHook = std::function<void(std::wstring_view path, ue::Pre pre, ue::Post post)>;
	// A hook on every Blueprint function of a class and its subclasses, or only on those whose names end with one of
	// the suffixes or start with one of the prefixes.
	using AddClassHook = std::function<void(std::wstring_view path, std::vector<std::wstring> suffixes,
		std::vector<std::wstring> prefixes, ue::Pre pre, ue::Post post)>;
	struct Callbacks
	{
		// The battle party's names, in party order (GI.CurrentParty).
		std::function<std::vector<std::string>()> party;
		// A placed actor by its NetId (the registry).
		std::function<ue::UObject*(NetId)> placed;
		// A client's game-over wait (GameOverAdapter): this machine is a client in the host's game, its link up or
		// down; the wait's texts; leaving the session.
		std::function<bool()> in_host_game;
		std::function<GameOverTexts()> game_over_texts;
		std::function<void()> leave;
	};

	BattleAdapter(GameAdapter& game, Avatars& avatars, const Replicator& replicator, Callbacks callbacks);
	~BattleAdapter() override;

	void attach(Battle& battle) noexcept
	{
		m_battle = &battle;
	}
	void add_hooks(const AddHook& add, const AddClassHook& add_class);
	// A map change: whatever was held went with the level.
	void world_changed();

	[[nodiscard]] bool start(const BattleParams& params, bool retried) override;
	[[nodiscard]] Engaged engage(const WorldEnemy& enemy, std::uint8_t engagement) override;
	[[nodiscard]] bool duel(const BattleParams& params) override;
	[[nodiscard]] bool close_menus() override;
	[[nodiscard]] Busy busy() override;
	[[nodiscard]] bool paused() override;
	[[nodiscard]] std::vector<Hero> heroes() override;
	[[nodiscard]] BattleState state() override;
	void repair(const BattleState& host) override;
	void tick() override;
	void next_turn() override;
	void run_action(const Action& action) override;
	void run_enemy_skill(NetId character, const std::string& skill) override;
	void defend(NetId hero, Move move) override;
	void release_hit(NetId attacker, std::span<const Guard> guards, std::span<const NetId> cleared) override;
	void press_combo(const Combo& combo) override;
	void interrupt_combos(NetId hero) override;
	void release_combo_window(NetId hero, std::uint8_t track) override;
	void end_combo_window(NetId hero, std::uint8_t track) override;
	[[nodiscard]] ComboHistory combo_history(NetId hero) override;
	void write_combo_history(NetId hero, const ComboHistory& history) override;
	void release_hero_hit(NetId hero, std::uint8_t track) override;
	void replay_keyframe(NetId hero, std::uint8_t track, std::uint8_t type) override;
	void replay_entry(NetId attacker, const std::wstring& function, std::int32_t entry) override;
	[[nodiscard]] bool combo_successful(NetId hero, std::uint8_t track) override;
	void write_combo_successful(NetId hero, std::uint8_t track, bool successful) override;
	void release_exit_point(NetId hero, std::uint8_t track) override;
	void set_sequence_rate(NetId character, float rate) override;
	void slow_hold(NetId character, float factor) override;
	void replay_call(NetId character, std::uint32_t call) override;
	void drop_held_keyframe(NetId hero, std::uint8_t track) override;
	void stance(NetId hero, Stance stance) override;
	void reopen_choice() override;
	void jump_counter(NetId hero, NetId attacker) override;
	[[nodiscard]] bool can_shoot(NetId hero) override;
	void shoot(const Shot& shot) override;
	void cancel_free_aim(NetId hero) override;
	[[nodiscard]] std::optional<Look> look(NetId hero) override;
	void set_look(NetId hero, Look look) override;
	void retry() override;
	[[nodiscard]] bool restart() override;
	[[nodiscard]] bool decline() override;
	void send_reserve(bool send) override;
	void abandon() override;
	[[nodiscard]] std::string enemy_name() override;

	// The dev Battle window: this machine's first alive hero loses 10 HP here only, for the next barrier to repair.
	void take_hp_here();
	[[nodiscard]] GameOverAdapter& game_over() noexcept
	{
		return m_game_over;
	}

private:
	// An attack held at a keyframe (its timeline and the keyframe type), at a director's event call on the attacker
	// (the director, its function and the parameter that took the attacker), at a projectile's timeline event (the
	// actor, its function and its timeline component) or at an entry into the attacker's own code (the attacker, its
	// ubergraph and the entry), and the sequence player's rate to restore. Also a call kept behind a hold: those, or a
	// sequence actor's end (`end`, the actor in `timeline`).
	struct Held
	{
		bool end = false;
		HoldPoint point = HoldPoint::keyframe;
		NetId character;
		std::uint8_t type = 0;
		std::uint8_t track = 0;
		ue::Weak timeline; // or the director, or the projectile
		ue::Weak player;
		float rate = 1;
		std::wstring function;
		std::wstring parameter;
		ue::Weak bound;
		ue::Weak component; // the projectile's timeline
		float component_rate = 1;
		std::int32_t entry = 0;
	};
	// Sets a flag for the mod's own call through a hooked function, so that its hook lets the call through.
	class Own
	{
	public:
		explicit Own(bool& flag) noexcept : m_flag(flag)
		{
			m_flag = true;
		}
		~Own()
		{
			m_flag = false;
		}
		Own(const Own&) = delete;
		Own& operator=(const Own&) = delete;

	private:
		bool& m_flag;
	};

	[[nodiscard]] bool hosting() const noexcept;
	[[nodiscard]] bool client_in_game() const noexcept;
	[[nodiscard]] bool active() const noexcept;

	void on_start_battle(ue::Call& call);
	void on_world_enemy_start(ue::Call& call);
	// GetCharacterCollectionLeftToRight's result while a merchant's duel selector loads it
	void on_duel_choice(ue::Call& call);
	void on_next_turn(ue::Call& call);
	void on_turn_start(ue::Call& call);
	void on_player_choice(ue::Call& call);
	void on_request_action(ue::Call& call);
	void on_actions_select(ue::Call& call);
	void on_stance(ue::Call& call, Stance stance);
	void on_ai(ue::Call& call);
	void on_enemy_skill(ue::Call& call);
	void on_defense(ue::Call& call, Move move, bool post);
	void on_keyframe(ue::Call& call);
	void enter_hold_call(const ue::Call& call);
	void leave_hold_call(ue::Call& call);
	void on_director_event(ue::Call& call);
	void on_timeline_event(ue::Call& call);
	void on_ubergraph(ue::Call& call);
	void on_try_activate(ue::Call& call);
	void on_sequence_start(ue::Call& call);
	void on_sequence_end(ue::Call& call);
	// The sequence actor's ProcessSequenceEndedInternal: the end of its character's sequence, which waits behind that
	// character's holds
	void on_sequence_actor_end(ue::Call& call);
	void on_combo_input(ue::Call& call, bool on_manager);
	void on_jump_window(ue::Call& call);
	void on_jump_trigger(ue::Call& call);
	void on_free_aim_start(ue::Call& call);
	void on_shoot_input(ue::Call& call);
	void on_cancel_aim(ue::Call& call, bool on_manager);
	void on_free_aim_end(ue::Call& call);
	void on_look_input(ue::Call& call);
	void on_enable_wheel(ue::Call& call);
	void on_raycast(ue::Call& call, bool post);
	void on_collision(ue::Call& call);
	void on_game_over_choice(ue::Call& call);
	void on_retry_choice(ue::Call& call);
	void on_reserve_choice(ue::Call& call);
	void on_abandon(ue::Call& call);
	void on_backup_loaded();
	// AudioModulationStatics::DeactivateBusMix of the game-over screen's ControlBusMix; nothing when it is not active.
	void release_game_over_mix(ue::UObject* screen);
	void on_end_flow(ue::Call& call);
	void on_receive_damage(ue::Call& call);
	void on_received_damage(ue::Call& call);
	void on_cleanup();
	void on_random(ue::Call& call);
	// The trace: the game's battle functions with their parameters
	void add_trace_hooks(const AddClassHook& add_class);
	void trace_call(const ue::Call& call, std::span<const std::wstring> functions, bool post);
	// A battle character by its name, a component by its character's and its own, anything else by its name.
	[[nodiscard]] std::string who(ue::UObject* object);

	[[nodiscard]] ue::UObject* manager();
	[[nodiscard]] ue::UObject* actions_manager();
	// The state of the skill the battle manager's selected action names (BP_SkillState_C), or null
	[[nodiscard]] ue::UObject* selected_skill_state();
	[[nodiscard]] bool can_start_battle();
	[[nodiscard]] std::vector<ue::UObject*> characters();
	[[nodiscard]] std::optional<NetId> id_of(ue::UObject* character);
	[[nodiscard]] ue::UObject* character_of(NetId id);
	// The hero in free aim, while it aims here; null otherwise.
	[[nodiscard]] ue::UObject* aiming(NetId hero);
	// Also the dead the manager keeps apart.
	[[nodiscard]] ue::UObject* any_character_of(NetId id);
	// Its class overrides TryPerformLastStand.
	[[nodiscard]] static bool has_own_last_stand(ue::UObject* enemy);
	[[nodiscard]] std::vector<ue::UObject*> components_of(ue::UObject* actor);
	[[nodiscard]] static ue::UObject* component_of(
		std::span<ue::UObject* const> components, std::wstring_view class_name);
	// The AI battle character bound to one of the actor's multicast delegates, or null.
	[[nodiscard]] ue::UObject* bound_attacker(ue::UObject* actor);
	// The heroes an attacker's hit may touch: its acquired targets, or every alive hero.
	[[nodiscard]] std::vector<NetId> touched_by(ue::UObject* attacker);
	[[nodiscard]] std::vector<CharacterState::Value> mechanic_of(ue::UObject* hero);
	void repair_mechanic(ue::UObject* hero, const CharacterState& have, const CharacterState& want);
	void repair_buffs(ue::UObject* stats, const CharacterState& have, const CharacterState& want);
	[[nodiscard]] NetId source_of(ue::UObject* buff);
	[[nodiscard]] ue::UClass* load_class(const std::string& path);
	void collide(ue::UObject* projectile, const Shot& shot);
	[[nodiscard]] bool is_ai(ue::UObject* character);
	[[nodiscard]] bool is_alive(ue::UObject* character);
	[[nodiscard]] WorldEnemy world_enemy_of(ue::UObject* enemy);
	[[nodiscard]] ue::UObject* find_world_enemy(const WorldEnemy& enemy);
	[[nodiscard]] std::optional<double> game_time();
	[[nodiscard]] ue::UObject* sequence_player(ue::UObject* timeline);
	// The player of the sequence the character plays, if one does.
	[[nodiscard]] ue::UObject* character_sequence_player(ue::UObject* character);
	[[nodiscard]] bool start_retried();
	// Presses a victory's results screen's Continue (close_menus); false when the call failed.
	[[nodiscard]] bool press_results(ue::UObject* results);
	[[nodiscard]] bool retry_reloads();
	[[nodiscard]] BattleParams read_params(const std::byte* params);
	// The parameters the world enemy's StartBattle(engagement) would give StartBattleNEW: its fields over
	// FBattleStartParams' defaults.
	[[nodiscard]] BattleParams enemy_params(ue::UObject* enemy, std::uint8_t engagement);
	// An asset by its object path, loaded when it is not here; null for an empty path or one that does not load.
	[[nodiscard]] ue::UObject* asset(const std::string& path);
	[[nodiscard]] bool start_directly(const BattleParams& params);
	// FBattleStartParams.BattleRewardParameters.AdditionalLootItems: the start's parameters in the battle manager,
	// the rewards in them, and the map
	struct LootMap
	{
		std::size_t params_offset = 0;
		std::size_t rewards_offset = 0;
		ue::maps::Map map;
	};
	[[nodiscard]] std::optional<LootMap> loot_map();
	// The loot into the battle manager's own parameters once the battle started; it reads them at the end
	void put_loot(const BattleRewards& rewards);
	// An enemy's hit at a hold point: the guards to put on now, or nullopt to hold it.
	[[nodiscard]] std::optional<Battle::HitRelease> hit_at(ue::UObject* attacker, NetId id, HoldPoint point);
	// The flow from this entry into an AI character's ubergraph reaches a hit.
	[[nodiscard]] bool flow_hits(ue::UObject* character, ue::UObject* ubergraph, std::int32_t entry);
	// Whether one of the ubergraph's latent actions resumes it at `entry`.
	[[nodiscard]] bool latent_resume(ue::UObject* ubergraph, std::int32_t entry);
	[[nodiscard]] ue::script::Rules flow_rules(const ue::UClass* klass);
	[[nodiscard]] static Held keyframe_hold(
		NetId character, std::uint8_t type, std::uint8_t track, ue::UObject* timeline);
	void hold(Held held, ue::UObject* player);
	// The call a held character's slow motion reached waits behind its holds (Battle::defer_call); false when it holds
	// nothing here.
	[[nodiscard]] bool defer(NetId character, Held call);
	// The play rates a hold took back, without the held call
	void unpause(const Held& held);
	void resume(const Held& held);
	// The hold at a character's keyframe of this type on this track goes on.
	void release_keyframe(NetId character, std::uint8_t type, std::uint8_t track);
	// A battle character's sequence timeline of a track (BattleSequenceTimelines), or null.
	[[nodiscard]] ue::UObject* timeline_of(ue::UObject* character, std::uint8_t track);
	void put_guards(std::span<const Guard> guards, std::span<const NetId> cleared);
	[[nodiscard]] std::optional<Guard> guard_of(ue::UObject* hero, double now);
	[[nodiscard]] std::uint64_t site_of(ue::UObject* function, std::uint32_t offset);
	[[nodiscard]] NetId context_of(ue::UObject* object);
	[[nodiscard]] const std::string& trace_text(ue::UObject* object, std::string (*make)(BattleAdapter&, ue::UObject*));
	void forget_battle();

	GameAdapter& m_game;
	Avatars& m_avatars;
	const Replicator& m_replicator;
	Callbacks m_callbacks;
	Battle* m_battle = nullptr;
	Reflected m_reflected;

	ue::Weak m_manager;
	ue::Weak m_engaging; // the host: the world enemy whose StartBattle runs
	ue::Weak m_rest_point_menu; // the rest point's menu widget its Appear showed last
	ue::Weak m_pressed_results; // the last results screen whose Continue close_menus pressed
	const BattleParams* m_starting = nullptr; // start_directly's parameters while its StartBattleNEW runs
	bool m_merchant_battle = false; // a merchant's StartMerchantBattle runs
	bool m_story_battle = false; // a dialogue's ActionStartBattle or a TriggerBattle game action runs
	bool m_restarting = false; // a client's RequestRestartCurrentEncounter that follows the host's retry runs
	bool m_choosing_duel = false; // a merchant panel creates its duel's character selector
	std::optional<LootMap> m_loot_map;
	std::optional<ue::maps::Map> m_timelines; // a battle character's BattleSequenceTimelines
	std::vector<Held> m_held;
	std::map<std::uint32_t, Held> m_deferred_calls; // by the number Battle::defer_call keeps
	std::uint32_t m_last_call = 0;
	// Looked up at every random call of a battle, hence hashed
	std::unordered_map<std::uint64_t, std::uint64_t>
		m_function_hashes; // a Blueprint function's weak reference to its path's hash
	std::unordered_map<std::uint64_t, NetId> m_contexts; // an object's weak reference to its battle identity, or none
	// The random trace's texts by weak reference: a random function's name, a calling Blueprint function's path, an
	// object's who()
	std::unordered_map<std::uint64_t, std::string> m_trace_texts;
	// The ReceiveDamageFromObject calls under way in a battle, innermost last, with their source's battle identity
	std::vector<std::pair<const ue::Call*, NetId>> m_hit_sources;
	std::optional<Combo> m_replay_combo;
	bool m_in_keyframe = false; // in a hold point's call: its hits are not outside one
	// The hold point's call that set m_in_keyframe, until its post hook: a call of the same function nested in it
	// runs its hooks too
	const ue::Call* m_hold_call = nullptr;
	ue::script::Library m_code;
	std::map<std::uint64_t, std::unique_ptr<ue::script::Walk>> m_walks; // by the attacker class's weak reference
	std::set<const ue::UObject*> m_unreadable; // the functions warned about
	struct Resumes
	{
		std::uint64_t identity = 0; // the ubergraph's weak reference
		std::set<std::uint32_t> entries;
	};
	std::map<const ue::UObject*, Resumes> m_resumes; // each ubergraph's latent resumes
	std::map<std::uint64_t, std::vector<ue::reflection::Property>> m_delegates; // a class's multicast delegates
	std::map<NetId, NetId> m_open_jumps; // own heroes' jump counter windows open here: hero to attacker
	std::optional<Shot> m_shot; // the owner: the shot whose raycast runs, its hit once it comes
	std::deque<Shot> m_replay_shots; // others' shots replayed here, waiting for their projectile's raycast
	std::pair<NetId, ue::Weak> m_aimer; // the last hero aiming() found
	bool m_in_request = false; // the owner's RequestActionExecution runs: the stop of its targeting is the action's

	bool m_own_start = false;
	bool m_own_turn = false;
	bool m_own_action = false;
	bool m_own_skill = false;
	bool m_own_defense = false;
	bool m_own_keyframe = false;
	bool m_own_stance = false;
	bool m_own_director = false;
	bool m_own_timeline = false;
	bool m_own_flow = false;
	bool m_own_jump = false;
	bool m_own_aim = false;
	bool m_own_choice = false;

	GameOverAdapter m_game_over;
};

} // namespace e33::game
