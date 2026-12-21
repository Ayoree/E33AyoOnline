#include "story_state_adapter.hpp"

#include "ue_access.hpp"

#include <e33/ue/frame.hpp>
#include <e33/ue/memory.hpp>

#include <e33/core/text.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <span>

namespace e33::game
{

namespace
{

using access::warn_once;
using ue::UObject;

constexpr std::wstring_view instance_class
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_GI_Custom.BP_jRPG_GI_Custom_C";
constexpr std::wstring_view quest_class = L"/Game/Gameplay/Quests/System/BP_QuestSystem.BP_QuestSystem_C";
constexpr std::wstring_view relationship_class
	= L"/Game/Gameplay/Relationships/BP_RelationshipSystem.BP_RelationshipSystem_C";
constexpr std::wstring_view exploration_class
	= L"/Game/Gameplay/Exploration/BP_ExplorationProgressionSystem.BP_ExplorationProgressionSystem_C";
constexpr std::wstring_view battle_manager_class
	= L"/Game/jRPGTemplate/Blueprints/Components/AC_jRPG_BattleManager.AC_jRPG_BattleManager_C";
constexpr std::wstring_view executor_class
	= L"/Game/Gameplay/GameActionsSystem/BP_GameActionExecutorComponent.BP_GameActionExecutorComponent_C";
constexpr std::wstring_view debug_reason = L"Co-op";

// The nine writers
struct Writer
{
	std::wstring_view klass;
	std::wstring_view function;
	StoryKind kind;
};

constexpr std::array writers{
	Writer{ quest_class, L"SetQuestStatus", StoryKind::quest },
	Writer{ quest_class, L"SetObjectiveStatus", StoryKind::objective },
	Writer{ instance_class, L"AddInteractedDialogues", StoryKind::dialogue },
	Writer{ instance_class, L"SetPlayedCinematic", StoryKind::cinematic },
	Writer{ instance_class, L"SetTutorialCompleted", StoryKind::tutorial },
	Writer{ relationship_class, L"SetCurrentRelationshipLevel", StoryKind::relationship },
	Writer{ exploration_class, L"SetExplorationCapacityUnlocked", StoryKind::exploration_capacity },
	Writer{ exploration_class, L"UnlockWorldMapCapacities", StoryKind::world_map_capacity },
	Writer{ exploration_class, L"UnlockFreeAimDamageLevel", StoryKind::free_aim_damage },
};

// S_QuestStatusData: ObjectivesStatus, a TMap<FName, E_QuestStatus>, then QuestStatus
constexpr ue::TypeSpec quest_state{ ue::TypeKind::structure, 0x58, false, L"S_QuestStatusData" };
// FQuestObjectiveIdentifier: QuestName, then ObjectiveName
constexpr ue::TypeSpec objective_identifier{ ue::TypeKind::structure, 0x10, false, L"QuestObjectiveIdentifier" };

std::wstring hook_path(std::wstring_view klass, std::wstring_view function)
{
	return std::wstring(klass) + L":" + std::wstring(function);
}

template<typename T> std::span<const std::byte> bytes_of(const T& value)
{
	return std::as_bytes(std::span(&value, 1));
}

std::int32_t number_at(const void* value)
{
	std::int32_t number = 0;
	std::memcpy(&number, value, sizeof(number));
	return number;
}

std::int32_t byte_at(const void* value)
{
	return *static_cast<const std::uint8_t*>(value);
}

bool is_array_of_bytes(const ue::reflection::Property& property)
{
	return property.class_name == L"ArrayProperty"
		   && ue::reflection::type_matches(ue::reflection::array_inner(property), ue::maps::byte_enum_key);
}

// A parameter's bytes when it has the type the code lays out; null otherwise.
const std::byte* param_of(const ue::Call& call, std::wstring_view name, const ue::TypeSpec& spec)
{
	const ue::reflection::Property property
		= ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(call.function()), name);
	return ue::reflection::type_matches(property, spec) ? static_cast<const std::byte*>(call.param_address(name))
														: nullptr;
}

} // namespace

StoryStateAdapter::StoryStateAdapter(GameAdapter& game) : m_game(game)
{}

void StoryStateAdapter::add_hooks(const AddHook& add)
{
	for (const Writer& writer : writers)
	{
		add(
			hook_path(writer.klass, writer.function),
			[this, kind = writer.kind, instance = writer.klass == instance_class](ue::Call& call)
			{
				// The GameInstance's writers do not read a flag of their own: no load calls them
				const bool dispatching
					= instance || m_reflected.read_bool(call.object(), L"ShouldDispatchModifications").value_or(false);
				m_story->writer_started(keys_of(kind, call), dispatching);
			},
			[this](ue::Call&)
			{
				m_story->writer_ended();
			});
	}
	add(
		hook_path(battle_manager_class, L"TriggerPostBattleEvents"),
		[this](ue::Call& call)
		{
			m_post_battle.push_back(call.object());
			m_story->post_battle_started();
		},
		[this](ue::Call&)
		{
			if (!m_post_battle.empty())
			{
				m_post_battle.pop_back();
			}
			m_story->post_battle_ended();
		});
	add(hook_path(executor_class, L"ExecuteGameAction"),
		[this](ue::Call& call)
		{
			UObject* const* action = call.param<UObject*>(L"GameAction");
			const bool listed
				= action != nullptr && *action != nullptr && !m_post_battle.empty()
				  && std::ranges::contains(
					  m_reflected.objects_field(m_post_battle.back(), L"GameActionsAfterBattle"), *action);
			if (m_story->skip_game_action(listed))
			{
				call.skip();
			}
		},
		{});
}

std::vector<StoryKey> StoryStateAdapter::keys_of(StoryKind kind, const ue::Call& call)
{
	const auto named = [&](std::wstring_view parameter, StoryKey (*key)(std::string)) -> std::vector<StoryKey>
	{
		const auto* name = call.param<ue::FName>(parameter);
		if (name == nullptr)
		{
			return {};
		}
		return { key(text_of(*name)) };
	};
	const auto numbered = [&](std::wstring_view parameter, StoryKey (*key)(std::uint8_t)) -> std::vector<StoryKey>
	{
		const std::byte* number = param_of(call, parameter, ue::maps::byte_enum_key);
		if (number == nullptr)
		{
			return {};
		}
		return { key(static_cast<std::uint8_t>(*number)) };
	};
	switch (kind)
	{
		case StoryKind::quest:
			return named(L"QuestName", quest_key);
		case StoryKind::objective:
		{
			const std::byte* identifier = param_of(call, L"QuestObjective", objective_identifier);
			if (identifier == nullptr)
			{
				return {};
			}
			std::array<ue::FName, 2> names{};
			std::memcpy(names.data(), identifier, sizeof(names));
			return { objective_key(text_of(names[0]), text_of(names[1])) };
		}
		case StoryKind::dialogue:
		{
			const std::byte* id = param_of(call, L"DialogueGUID", ue::maps::guid_key);
			if (id == nullptr)
			{
				return {};
			}
			Guid dialogue{};
			std::memcpy(dialogue.data(), id, dialogue.size());
			return { dialogue_key(dialogue) };
		}
		case StoryKind::cinematic:
			return named(L"Cinematic", cinematic_key);
		case StoryKind::tutorial:
			return named(L"TutorialRowName", tutorial_key);
		case StoryKind::relationship:
			return numbered(L"Character", relationship_key);
		case StoryKind::exploration_capacity:
			return numbered(L"Capacity", exploration_capacity_key);
		case StoryKind::world_map_capacity:
		{
			const ue::reflection::Property property
				= ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(call.function()), L"Capacities");
			const auto* array = is_array_of_bytes(property)
									? static_cast<const ue::ArrayHeader*>(call.param_address(L"Capacities"))
									: nullptr;
			std::vector<StoryKey> keys;
			const auto* capacities = array != nullptr ? static_cast<const std::uint8_t*>(array->data) : nullptr;
			for (std::int32_t i = 0; capacities != nullptr && i < array->num; ++i)
			{
				keys.push_back(world_map_capacity_key(capacities[i]));
			}
			return keys;
		}
		case StoryKind::free_aim_damage:
			return { free_aim_damage_key() };
	}
	return {};
}

UObject* StoryStateAdapter::owner(StoryKind kind)
{
	UObject* instance = m_game.game_instance();
	switch (kind)
	{
		case StoryKind::quest:
		case StoryKind::objective:
			return m_reflected.object_field(instance, L"QuestSystem");
		case StoryKind::relationship:
			return m_reflected.object_field(instance, L"RelationshipSystem");
		case StoryKind::exploration_capacity:
		case StoryKind::world_map_capacity:
		case StoryKind::free_aim_damage:
			return m_reflected.object_field(instance, L"ExplorationProgressionState");
		case StoryKind::dialogue:
		case StoryKind::cinematic:
		case StoryKind::tutorial:
			break;
	}
	return instance;
}

const StoryStateAdapter::Containers* StoryStateAdapter::containers()
{
	if (m_containers)
	{
		return &*m_containers;
	}
	UObject* instance = m_game.game_instance();
	UObject* quests = m_reflected.object_field(instance, L"QuestSystem");
	UObject* relationships = m_reflected.object_field(instance, L"RelationshipSystem");
	UObject* exploration = m_reflected.object_field(instance, L"ExplorationProgressionState");
	if (instance == nullptr || quests == nullptr || relationships == nullptr || exploration == nullptr)
	{
		return nullptr;
	}
	const auto property = [](const UObject* owner, std::wstring_view name)
	{
		ue::reflection::Property found = ue::reflection::find_property(access::struct_of(owner), name);
		if (!found)
		{
			warn_once(
				"story: no " + core::text::to_utf8(name) + " on " + core::text::to_utf8(access::class_name(owner)));
		}
		return found;
	};
	const auto map = [&](const UObject* owner, std::wstring_view name, const ue::TypeSpec& key,
						 const ue::TypeSpec& value) -> std::optional<ue::maps::Map>
	{
		const ue::reflection::Property found = property(owner, name);
		if (!found)
		{
			return std::nullopt;
		}
		auto of = ue::maps::Map::of(found, key, value);
		if (!of)
		{
			warn_once("story: " + of.error());
			return std::nullopt;
		}
		return std::move(*of);
	};
	constexpr ue::TypeSpec name_key = ue::type_spec<ue::FName>();
	auto quest_states = map(quests, L"QuestStatuses", name_key, quest_state);
	auto dialogues = map(instance, L"InteractedDialogues", ue::maps::guid_key, ue::type_spec<std::int32_t>());
	auto cinematics = map(instance, L"InteractedCinematics", name_key, ue::type_spec<bool>());
	auto tutorials = map(instance, L"InteractedTutorials", name_key, ue::type_spec<bool>());
	auto levels = map(relationships, L"RelationshipsLevel", ue::maps::byte_enum_key, ue::type_spec<std::int32_t>());
	ue::reflection::Property explored = property(exploration, L"UnlockedExplorationCapacities");
	ue::reflection::Property world_map = property(exploration, L"UnlockedWorldMapCapacities");
	ue::reflection::Property free_aim = property(exploration, L"FreeAimDamageLevel");
	if (!quest_states || !dialogues || !cinematics || !tutorials || !levels)
	{
		return nullptr;
	}
	const ue::UStruct* state = ue::reflection::struct_of(quest_states->value());
	ue::reflection::Property status = ue::reflection::find_property_prefix(state, L"QuestStatus_");
	auto objectives = ue::maps::Map::of(
		ue::reflection::find_property_prefix(state, L"ObjectivesStatus_"), name_key, ue::maps::byte_enum_key);
	if (!objectives || !ue::reflection::type_matches(status, ue::maps::byte_enum_key) || !is_array_of_bytes(explored)
		|| !is_array_of_bytes(world_map) || !ue::reflection::type_matches(free_aim, ue::type_spec<std::int32_t>()))
	{
		warn_once("story: S_QuestStatusData or the exploration capacities are not laid out as expected");
		return nullptr;
	}
	m_containers.emplace(Containers{ .quests = std::move(*quest_states),
		.quest_status = std::move(status),
		.objectives = std::move(*objectives),
		.dialogues = std::move(*dialogues),
		.cinematics = std::move(*cinematics),
		.tutorials = std::move(*tutorials),
		.relationships = std::move(*levels),
		.exploration = std::move(explored),
		.world_map = std::move(world_map),
		.free_aim = std::move(free_aim) });
	return &*m_containers;
}

std::optional<std::int32_t> StoryStateAdapter::entry(const StoryKey& key)
{
	const Containers* maps = containers();
	const UObject* holder = maps != nullptr ? owner(key.kind) : nullptr;
	if (holder == nullptr)
	{
		return std::nullopt;
	}
	switch (key.kind)
	{
		case StoryKind::quest:
		case StoryKind::objective:
		{
			const std::optional<ue::FName> quest = name(key.name);
			const auto* state = quest ? static_cast<const std::byte*>(maps->quests.find(holder, *quest)) : nullptr;
			if (state == nullptr)
			{
				return std::nullopt;
			}
			if (key.kind == StoryKind::quest)
			{
				return byte_at(state + maps->quest_status.offset);
			}
			const std::optional<ue::FName> objective = name(key.objective);
			const void* status = objective ? maps->objectives.find(state, *objective) : nullptr;
			return status != nullptr ? std::optional(byte_at(status)) : std::nullopt;
		}
		case StoryKind::dialogue:
		{
			const void* stage = maps->dialogues.find(holder, std::span<const std::byte>(key.dialogue));
			return stage != nullptr ? std::optional(number_at(stage)) : std::nullopt;
		}
		case StoryKind::cinematic:
		case StoryKind::tutorial:
		{
			const ue::maps::Map& played = key.kind == StoryKind::cinematic ? maps->cinematics : maps->tutorials;
			const std::optional<ue::FName> id = name(key.name);
			const void* value = id ? played.find(holder, *id) : nullptr;
			// A bool in a map is a whole byte
			return value != nullptr ? std::optional<std::int32_t>(byte_at(value) != 0 ? 1 : 0) : std::nullopt;
		}
		case StoryKind::relationship:
		{
			const void* level = maps->relationships.find(holder, bytes_of(key.number));
			return level != nullptr ? std::optional(number_at(level)) : std::nullopt;
		}
		case StoryKind::exploration_capacity:
		case StoryKind::world_map_capacity:
		{
			const ue::reflection::Property& list
				= key.kind == StoryKind::exploration_capacity ? maps->exploration : maps->world_map;
			ue::ArrayHeader array;
			std::memcpy(&array, reinterpret_cast<const std::byte*>(holder) + list.offset, sizeof(array));
			const auto* first = static_cast<const std::uint8_t*>(array.data);
			const std::span capacities(first, first != nullptr ? static_cast<std::size_t>(array.num) : 0);
			return std::ranges::contains(capacities, key.number) ? 1 : 0;
		}
		case StoryKind::free_aim_damage:
			return number_at(reinterpret_cast<const std::byte*>(holder) + maps->free_aim.offset);
	}
	return std::nullopt;
}

bool StoryStateAdapter::write(const StoryWrite& write)
{
	const StoryKey& key = write.key;
	UObject* holder = owner(key.kind);
	if (holder == nullptr)
	{
		return false;
	}
	const auto value = static_cast<std::uint8_t>(write.value);
	switch (key.kind)
	{
		case StoryKind::quest:
		{
			const std::optional<ue::FName> quest = name(key.name);
			ue::Frame* set = m_reflected.frame(holder, L"SetQuestStatus");
			if (!quest || set == nullptr)
			{
				return false;
			}
			set->set<ue::FName>(L"QuestName", *quest)
				.set_raw(L"Status", bytes_of(value))
				.set_string(L"DebugReason", debug_reason);
			return call(set, holder);
		}
		case StoryKind::objective:
		{
			const std::optional<ue::FName> quest = name(key.name);
			const std::optional<ue::FName> objective = quest ? name(key.objective) : std::nullopt;
			ue::Frame* set = m_reflected.frame(holder, L"SetObjectiveStatus");
			if (!objective || set == nullptr)
			{
				return false;
			}
			const std::array identifier{ *quest, *objective };
			set->set_struct(L"QuestObjective", objective_identifier.struct_name, std::as_bytes(std::span(identifier)))
				.set_raw(L"Status", bytes_of(value))
				.set_string(L"DebugReason", debug_reason);
			return call(set, holder);
		}
		case StoryKind::dialogue:
		{
			ue::Frame* add = m_reflected.frame(holder, L"AddInteractedDialogues");
			if (add == nullptr)
			{
				return false;
			}
			add->set_struct(L"DialogueGUID", ue::maps::guid_key.struct_name, key.dialogue)
				.set<std::int32_t>(L"DialogueStage", write.value);
			return call(add, holder);
		}
		case StoryKind::cinematic:
		{
			const std::optional<ue::FName> id = name(key.name);
			ue::Frame* played = m_reflected.frame(holder, L"SetPlayedCinematic");
			if (!id || played == nullptr)
			{
				return false;
			}
			played->set<ue::FName>(L"Cinematic", *id);
			return call(played, holder);
		}
		case StoryKind::tutorial:
		{
			const std::optional<ue::FName> row = name(key.name);
			ue::Frame* completed = m_reflected.frame(holder, L"SetTutorialCompleted");
			if (!row || completed == nullptr)
			{
				return false;
			}
			completed->set<ue::FName>(L"TutorialRowName", *row).set<bool>(L"Completed", write.value != 0);
			return call(completed, holder);
		}
		case StoryKind::relationship:
		{
			ue::Frame* level = m_reflected.frame(holder, L"SetCurrentRelationshipLevel");
			if (level == nullptr)
			{
				return false;
			}
			level->set_raw(L"Character", bytes_of(key.number)).set<std::int32_t>(L"Level", write.value);
			return call(level, holder);
		}
		case StoryKind::exploration_capacity:
		{
			ue::Frame* unlocked = m_reflected.frame(holder, L"SetExplorationCapacityUnlocked");
			if (unlocked == nullptr)
			{
				return false;
			}
			unlocked->set_raw(L"Capacity", bytes_of(key.number)).set<bool>(L"Unlocked", write.value != 0);
			return call(unlocked, holder);
		}
		case StoryKind::world_map_capacity:
		{
			ue::Frame* unlock = m_reflected.frame(holder, L"UnlockWorldMapCapacities");
			if (unlock == nullptr)
			{
				return false;
			}
			unlock->set_values<std::uint8_t>(L"Capacities", std::span(&key.number, 1));
			return call(unlock, holder);
		}
		case StoryKind::free_aim_damage:
		{
			ue::Frame* unlock = m_reflected.frame(holder, L"UnlockFreeAimDamageLevel");
			if (unlock == nullptr)
			{
				return false;
			}
			unlock->set<std::int32_t>(L"DamageLevel", write.value);
			return call(unlock, holder);
		}
	}
	return false;
}

bool StoryStateAdapter::call(ue::Frame* frame, UObject* object)
{
	if (const auto called = frame->invoke(object); !called)
	{
		warn_once("story: " + called.error());
		return false;
	}
	return true;
}

std::optional<ue::FName> StoryStateAdapter::name(const std::string& text)
{
	return m_reflected.name(core::text::to_wide(text));
}

std::string StoryStateAdapter::text_of(ue::FName name)
{
	const std::wstring text = ue::names::to_string(name);
	m_reflected.remember_name(text, name);
	return core::text::to_utf8(text);
}

} // namespace e33::game
