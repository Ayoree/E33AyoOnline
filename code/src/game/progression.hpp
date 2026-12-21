#pragma once

#include "replicator.hpp"
#include "subsystem.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The party's progression, changed by every player's menus: each outermost call of the nineteen menu writers (the
// attributes, Luminas and their sets, equipment, customization, skills, the upgrades) sent with its parameters and run
// again on every machine in host order through the same function. No UE: the game side is a ProgressionGame.
namespace e33::game
{

// The call, by its writer; the number the messages carry. C is the character's data, G its skill graph, S the
// GameInstance's Lumina set manager, U its item upgrade system.
enum class ProgressionKind : std::uint8_t
{
	attributes = 1, // C.LoadAssignedAttributePoints
	attributes_reset, // C.ResetAssignedAttributePoints
	lumina_worn, // C.TryEquipLuminaPassive
	lumina_off, // C.UnequipLuminaPassive
	luminas_off, // C.UnequipLuminaPassiveList
	lumina_point, // C.AddLuminaPointFromConsumable
	equip, // C.EquipItemInstanceInSlot
	unequip, // C.UnequipItemInstanceInSlot
	customization, // C.SetCharacterCustomizationItemData
	skill_learnt, // G.TryUnlockSkill
	skills_reset, // G.ResetProgression
	skill_slotted, // G.EquipSkillAtSlot
	skill_off, // G.UnequipSkill
	set_saved, // S.UpdateOrCreatePassiveEffectsSet
	set_renamed, // S.UpdatePassiveEffectsSetIdentifier
	set_deleted, // S.DeletePassiveEffectsSet
	set_worn, // S.ApplyPassiveEffectsSet
	weapon_upgrade, // U.UpgradeWeaponFromInstance
	tint_upgrade, // U.UpgradeShardToNextLevel
};

// A call adds to what is there (a Lumina point, an upgrade's level) rather than setting it: its echo never runs again.
[[nodiscard]] bool is_relative(ProgressionKind kind) noexcept;
// The kind changes its character and only a menu calls it (kinds 1 to 8 and 10 to 13, a set worn): the host refuses
// one from a client that may not change that character. A customization also comes from the story (a game action, a
// cinematic's character for after) on any character; a set saved only reads its character; the other sets and the
// upgrades name none.
[[nodiscard]] bool menu_change(ProgressionKind kind) noexcept;

// One call of a menu writer, as another machine runs it again. What each kind carries: - `character`, the character's
// HardcodedNameID: the owner of kinds 1 to 13; kinds 14 and 17's parameter; - `name`: the Lumina (3, 4), the gear's
// item ID (7, 18), the skin (9), the skill's asset path (10, 12, 13), the set (14 to 17), the shard (19); `other`: the
// face (9), the set's new name (15); a skin or face empty for None; - `points` (1), `luminas` (5), the equipment slot's
// item type and index (7, 8), a skill's slot in `index` (12). Every field has a default, so a call names only what its
// kind carries.
struct ProgressionCall
{
	ProgressionKind kind = ProgressionKind::attributes;
	std::string character{};
	std::string name{};
	std::string other{};
	std::vector<std::pair<std::uint8_t, std::int32_t>> points{}; // an ECharacterAttribute and its points
	std::vector<std::string> luminas{};
	std::uint8_t slot_type = 0;
	std::int32_t index = 0;
	friend bool operator==(const ProgressionCall&, const ProgressionCall&) = default;
};

// What the progression needs from the game. Game thread.
class ProgressionGame
{
public:
	ProgressionGame() = default;
	ProgressionGame(const ProgressionGame&) = delete;
	ProgressionGame& operator=(const ProgressionGame&) = delete;
	virtual ~ProgressionGame() = default;

	// Calls the kind's writer on its owner with the call's parameters; false when it could not: the owner, gear or
	// skill missing, or the call's success output false.
	virtual bool apply(const ProgressionCall& call) = 0;
	// The characters wearing the gear with this item ID now.
	[[nodiscard]] virtual std::vector<std::string> wearers(std::string_view gear) = 0;
};

inline constexpr std::size_t progression_calls_kept = 32;
inline constexpr std::size_t max_waiting_calls = 1024; // same limit as pending inventory changes
inline constexpr std::size_t max_progression_name = 1024; // byte limit for non-character names
inline constexpr std::size_t max_attribute_pairs = 7;
inline constexpr std::uint8_t max_attribute = 6;
inline constexpr std::size_t max_lumina_list = 64;

class Progression final : public Subsystem
{
public:
	static constexpr std::uint8_t subsystem_id = 12;

	enum class State : std::uint8_t
	{
		sent, // made here
		applied,
		echo_skipped, // made here, come back from the host and not run: this machine made it
		echo_run, // made here, come back from the host and run again: overtaken, or wiped by a snapshot since
		waiting, // behind the inventory and the roster
		failed,
		dropped, // waiting past the limit, or when this machine started over from a snapshot
		refused, // the host: a client's call on a character it does not control, or taking gear one wears
	};
	struct Record
	{
		net::PlayerId origin = net::host_player;
		std::uint32_t number = 0; // the origin's
		ProgressionCall call;
		State state = State::sent;
		friend bool operator==(const Record&, const Record&) = default;
	};
	struct View
	{
		std::vector<Record> calls; // the newest first
		std::uint64_t sent = 0; // this machine's own: events from the host, requests from a client
		std::uint64_t applied = 0;
		std::uint64_t echoes_run = 0;
		std::uint64_t echoes_skipped = 0;
		std::size_t waiting = 0; // now
		std::uint64_t failed = 0;
		std::uint64_t dropped = 0;
		std::uint64_t refused = 0;
		std::uint64_t malformed = 0;
		friend bool operator==(const View&, const View&) = default;
	};
	// What the subsystem learns from Coop and the other subsystems.
	struct Context
	{
		std::function<bool()> in_battle; // this machine is in a shared battle (Battle::active())
		std::function<bool()> in_copy; // it plays another machine's cinematic
		std::function<bool()> in_inventory_writer; // it is inside an inventory writer
		std::function<bool()> must_wait; // no inventory manager here, or inventory or roster changes pending
		std::function<void()> scope_started; // inventory scope around each call
		std::function<void()> scope_ended;
		// The host's rule for a client's call: that player may change that character
		std::function<bool(net::PlayerId player, std::string_view character)> may_change;
	};

	Progression(Replicator& replicator, ProgressionGame& game, Context context);

	[[nodiscard]] std::uint8_t id() const noexcept override
	{
		return subsystem_id;
	}
	[[nodiscard]] std::string_view name() const noexcept override
	{
		return "progression";
	}

	// The hooks. They call nothing in the game.
	// A writer's call starts: the call (nullopt: its parameters could not be read) and, for kinds 1 to 13, whether its
	// character dispatched at the start (ShouldDispatchModifications; true for the others). Every call is an inventory
	// scope; only one outside any other is a candidate, the calls nested in it are its consequences, which running it
	// again reproduces.
	void call_started(std::optional<ProgressionCall> call, bool dispatch);
	// The call ends; `success` its success output (TryEquipLuminaPassive's, TryUnlockSkill's,
	// UpgradeShardToNextLevel's), true for the others. An outermost call is sent when it succeeded, its character
	// dispatched, and it was not this subsystem's own apply, inside an inventory writer, in a shared battle or in
	// another machine's cinematic.
	void call_ended(bool success);

	// Every tick, after the inventory's and the roster's: the calls waiting behind them, applied in order once nothing
	// holds.
	void tick();
	// The waiting calls overflowed and were dropped: the client needs a fresh snapshot. True once.
	[[nodiscard]] bool take_resync_request() noexcept;

	void on_event(const wire::Event& event) override;
	void on_request(net::PlayerId from, const wire::Request& request) override;
	void reset() override;

	[[nodiscard]] View view() const;

private:
	struct Pending
	{
		net::PlayerId origin = net::host_player;
		std::uint32_t number = 0;
		ProgressionCall call;
	};
	// A call this machine sent, and how many calls it had run for others or again when it made it
	struct Made
	{
		std::uint32_t number = 0;
		std::uint64_t runs = 0;
	};

	void send(const ProgressionCall& call);
	// Applied now, or after the calls already waiting.
	void receive(Pending pending);
	// Applies the call, or decides what becomes of this machine's own echo; the host then sends it on with its origin.
	void settle(const Pending& pending);
	// An echo of this machine's own call runs again.
	[[nodiscard]] bool overtaken(const Pending& pending);
	// The host's rule for a client's call: the character the call would change that its origin does not
	// control, its own or the one wearing the gear it equips; nullopt when the call may run.
	[[nodiscard]] std::optional<std::string> forbidden(const Pending& pending);
	bool run(const ProgressionCall& call);
	void drop_waiting();
	void record(const Pending& pending, State state);

	Replicator& m_replicator;
	ProgressionGame& m_game;
	Context m_context;
	bool m_applying = false;
	std::uint32_t m_depth = 0; // writers' calls in progress
	std::optional<ProgressionCall> m_outermost; // the outermost call in progress, when it is a candidate
	std::uint32_t m_next = 1; // the number of this machine's next call
	std::uint32_t m_mark = 1; // the first number made since the last start over from a snapshot
	std::uint64_t m_runs = 0; // the calls run here for another origin, or again
	std::deque<Made> m_made; // this machine's calls whose echo has not come back, oldest first
	std::deque<Pending> m_waiting;
	bool m_overflowed = false;
	bool m_resync = false;
	std::deque<Record> m_records;
	View m_counts;
};

[[nodiscard]] std::string_view to_string(ProgressionKind kind) noexcept;
[[nodiscard]] std::string_view to_string(Progression::State state) noexcept;
// A call's parameters as the dev window shows them, its character apart: "1 = 12, 4 = 3", "slot 1:0 = Sword_A", a
// skill's asset name without its path, a set's name in quotes; empty for a call with none.
[[nodiscard]] std::string parameters_text(const ProgressionCall& call);
// A call as the logs show it: the kind, the character, the parameters ("attributes Maelle 1 = 12, 4 = 3").
[[nodiscard]] std::string describe(const ProgressionCall& call);

} // namespace e33::game
