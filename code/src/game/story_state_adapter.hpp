#pragma once

#include "game_adapter.hpp"
#include "reflected.hpp"
#include "story_state.hpp"

#include <e33/ue/fname.hpp>
#include <e33/ue/hooks.hpp>
#include <e33/ue/maps.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The story's game side: the hooks on the nine story writers, which read the entries they write and hand them to the
// subsystem, and on the game action after a battle; an entry read in the GameInstance and its quest, relationship and
// exploration systems, and applied through the same writer. Game thread only.
namespace e33::game
{

class StoryStateAdapter final : public StoryGame
{
public:
	using AddHook = std::function<void(std::wstring_view path, ue::Pre pre, ue::Post post)>;

	explicit StoryStateAdapter(GameAdapter& game);

	void attach(StoryState& story) noexcept
	{
		m_story = &story;
	}
	void add_hooks(const AddHook& add);

	[[nodiscard]] std::optional<std::int32_t> entry(const StoryKey& key) override;
	bool write(const StoryWrite& write) override;

private:
	// The containers the story adapter reads, checked once.
	struct Containers
	{
		ue::maps::Map quests; // QuestSystem.QuestStatuses: FName -> S_QuestStatusData
		ue::reflection::Property quest_status; // S_QuestStatusData.QuestStatus: E_QuestStatus
		ue::maps::Map objectives; // S_QuestStatusData.ObjectivesStatus: FName -> E_QuestStatus
		ue::maps::Map dialogues; // GI.InteractedDialogues: FGuid -> int32
		ue::maps::Map cinematics; // GI.InteractedCinematics: FName -> bool
		ue::maps::Map tutorials; // GI.InteractedTutorials: FName -> bool
		ue::maps::Map relationships; // RelationshipSystem.RelationshipsLevel: E_CharacterList -> int32
		ue::reflection::Property exploration; // ExplorationProgressionState.UnlockedExplorationCapacities
		ue::reflection::Property world_map; // ExplorationProgressionState.UnlockedWorldMapCapacities
		ue::reflection::Property free_aim; // ExplorationProgressionState.FreeAimDamageLevel
	};

	// The writer's entries, read in its pre hook from its parameters; empty when they cannot be read.
	[[nodiscard]] std::vector<StoryKey> keys_of(StoryKind kind, const ue::Call& call);
	// The object that owns the kind's container and writer: the GameInstance or one of its three systems.
	[[nodiscard]] ue::UObject* owner(StoryKind kind);
	[[nodiscard]] const Containers* containers();
	bool call(ue::Frame* frame, ue::UObject* object);
	[[nodiscard]] std::optional<ue::FName> name(const std::string& text);
	// The name as text, kept for name() to give back without a call into the game.
	[[nodiscard]] std::string text_of(ue::FName name);

	GameAdapter& m_game;
	StoryState* m_story = nullptr;
	Reflected m_reflected;
	std::optional<Containers> m_containers;
	std::vector<ue::UObject*> m_post_battle; // the battle managers whose TriggerPostBattleEvents is running
};

} // namespace e33::game
