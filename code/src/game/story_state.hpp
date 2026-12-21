#pragma once

#include "replicator.hpp"
#include "story_flags.hpp"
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

// The story's saved state, changed by every player: each entry the nine story writers change (quests, objectives,
// dialogue stages, cinematics played, tutorials, relationship levels, the exploration and world map capacities, free
// aim's damage level), applied on every machine through the same writer; the game action after a battle run on the
// host alone. No UE: the game side is a StoryGame.
namespace e33::game
{

// The kind of an entry, by its writer; the number the messages carry.
enum class StoryKind : std::uint8_t
{
	quest = 1, // BP_QuestSystem_C.SetQuestStatus
	objective, // BP_QuestSystem_C.SetObjectiveStatus
	dialogue, // BP_jRPG_GI_Custom_C.AddInteractedDialogues
	cinematic, // BP_jRPG_GI_Custom_C.SetPlayedCinematic
	tutorial, // BP_jRPG_GI_Custom_C.SetTutorialCompleted
	relationship, // BP_RelationshipSystem_C.SetCurrentRelationshipLevel
	exploration_capacity, // BP_ExplorationProgressionSystem_C.SetExplorationCapacityUnlocked
	world_map_capacity, // BP_ExplorationProgressionSystem_C.UnlockWorldMapCapacities: an entry per capacity
	free_aim_damage, // BP_ExplorationProgressionSystem_C.UnlockFreeAimDamageLevel
};

// An entry: what its kind keys it by.
struct StoryKey
{
	StoryKind kind = StoryKind::quest;
	std::string name; // a quest (an objective's too), a cinematic's ID, a tutorial's row
	std::string objective;
	Guid dialogue{}; // a dialogue's DialogueGuid
	std::uint8_t number = 0; // a character (E_CharacterList), a capacity
	friend bool operator==(const StoryKey&, const StoryKey&) = default;
};

[[nodiscard]] inline StoryKey quest_key(std::string quest)
{
	return { StoryKind::quest, std::move(quest), {}, {}, 0 };
}
[[nodiscard]] inline StoryKey objective_key(std::string quest, std::string objective)
{
	return { StoryKind::objective, std::move(quest), std::move(objective), {}, 0 };
}
[[nodiscard]] inline StoryKey dialogue_key(const Guid& dialogue)
{
	return { StoryKind::dialogue, {}, {}, dialogue, 0 };
}
[[nodiscard]] inline StoryKey cinematic_key(std::string id)
{
	return { StoryKind::cinematic, std::move(id), {}, {}, 0 };
}
[[nodiscard]] inline StoryKey tutorial_key(std::string row)
{
	return { StoryKind::tutorial, std::move(row), {}, {}, 0 };
}
[[nodiscard]] inline StoryKey relationship_key(std::uint8_t character)
{
	return { StoryKind::relationship, {}, {}, {}, character };
}
[[nodiscard]] inline StoryKey exploration_capacity_key(std::uint8_t capacity)
{
	return { StoryKind::exploration_capacity, {}, {}, {}, capacity };
}
[[nodiscard]] inline StoryKey world_map_capacity_key(std::uint8_t capacity)
{
	return { StoryKind::world_map_capacity, {}, {}, {}, capacity };
}
[[nodiscard]] inline StoryKey free_aim_damage_key()
{
	return { StoryKind::free_aim_damage, {}, {}, {}, 0 };
}

// An entry's new value: a status, a stage, a level, or 1 and 0 for a bool and a capacity in its list. A world map
// capacity is only ever added and a cinematic only ever played: 1.
struct StoryWrite
{
	StoryKey key;
	std::int32_t value = 0;
	friend bool operator==(const StoryWrite&, const StoryWrite&) = default;
};

// What the story needs from the game. Game thread.
class StoryGame
{
public:
	StoryGame() = default;
	StoryGame(const StoryGame&) = delete;
	StoryGame& operator=(const StoryGame&) = delete;
	virtual ~StoryGame() = default;

	// The entry; nullopt when its container has none or its owner is missing. A capacity reads 1 when it is in its
	// list, else 0. A read of memory only.
	[[nodiscard]] virtual std::optional<std::int32_t> entry(const StoryKey& key) = 0;
	// Calls the kind's writer on its owner with the key and the value; false when the owner is missing or the call
	// could not be made.
	virtual bool write(const StoryWrite& write) = 0;
};

inline constexpr std::size_t story_changes_kept = 32;
inline constexpr std::size_t max_story_name
	= 1024; // the bytes of a quest's, an objective's, a cinematic's or a row's name

class StoryState final : public Subsystem
{
public:
	static constexpr std::uint8_t subsystem_id = 8;

	enum class State : std::uint8_t
	{
		sent, // made here
		applied,
		equal, // this machine had it
		failed, // the writer left the entry otherwise
	};
	struct Record
	{
		net::PlayerId origin = net::host_player;
		StoryWrite change;
		State state = State::sent;
		friend bool operator==(const Record&, const Record&) = default;
	};
	struct View
	{
		std::vector<Record> changes; // the newest first
		std::uint64_t sent = 0; // this machine's own: events from the host, requests from a client
		std::uint64_t applied = 0;
		std::uint64_t equal = 0;
		std::uint64_t failed = 0;
		std::uint64_t malformed = 0;
		std::uint64_t skipped = 0; // the game actions after a battle skipped here
		friend bool operator==(const View&, const View&) = default;
	};

	// `in_battle`: what the game writes now is a shared battle's (Battle::active(), outside this machine's own dialogue
	// but at its battle step). `in_copy`: it plays another machine's cinematic.
	StoryState(Replicator& replicator, StoryGame& game, std::function<bool()> in_battle, std::function<bool()> in_copy);

	[[nodiscard]] std::uint8_t id() const noexcept override
	{
		return subsystem_id;
	}
	[[nodiscard]] std::string_view name() const noexcept override
	{
		return "story";
	}

	// The hooks. They read entries through StoryGame and call nothing else in the game.
	// A writer's call starts, with the entries it writes (none: its keys could not be read) and whether its owner
	// dispatches. Each entry is read now and when the call ends; one that changed is sent, unless the owner was not
	// dispatching (a load, a reset), this subsystem's own apply made it, or this machine is in a shared battle and it
	// is not a tutorial's.
	void writer_started(std::vector<StoryKey> keys, bool dispatching);
	void writer_ended();
	// The battle manager's TriggerPostBattleEvents starts or ends.
	void post_battle_started();
	void post_battle_ended();
	// The executor's ExecuteGameAction starts, `listed` when its game action is one of the battle manager's
	// GameActionsAfterBattle: whether this machine skips it, a client in the host's game inside
	// TriggerPostBattleEvents, as the host runs the game action after a battle. A skip is counted. The list is emptied
	// before the call's broadcasts, so what their listeners run (a dialogue waiting on its battle) goes on.
	[[nodiscard]] bool skip_game_action(bool listed);

	void on_event(const wire::Event& event) override;
	void on_request(net::PlayerId from, const wire::Request& request) override;

	[[nodiscard]] View view() const;

private:
	struct Writer
	{
		std::vector<std::pair<StoryKey, std::optional<std::int32_t>>> entries; // and their values before the call
		bool own = false; // not sent
	};

	void send(const StoryWrite& write);
	// Applies another machine's change here.
	State apply(const StoryWrite& write);
	void count(State state);
	void record(net::PlayerId origin, const StoryWrite& write, State state);

	Replicator& m_replicator;
	StoryGame& m_game;
	std::function<bool()> m_in_battle;
	std::function<bool()> m_in_copy;
	bool m_applying = false;
	std::vector<Writer> m_writers; // calls in progress, innermost last
	std::uint32_t m_post_battle = 0; // TriggerPostBattleEvents calls in progress
	std::deque<Record> m_records;
	View m_counts;
};

[[nodiscard]] std::string_view to_string(StoryKind kind) noexcept;
[[nodiscard]] std::string_view to_string(StoryState::State state) noexcept;
// Display key for a story entry. Free aim damage has no key.
[[nodiscard]] std::string key_text(const StoryKey& key);
// A value: a status's name, a stage or a level, "played", "completed", "unlocked".
[[nodiscard]] std::string value_text(const StoryWrite& write);
// A change as the logs and the dev window show it: "quest Main_Act1 = Started", "free aim damage = 2".
[[nodiscard]] std::string describe(const StoryWrite& write);

} // namespace e33::game
