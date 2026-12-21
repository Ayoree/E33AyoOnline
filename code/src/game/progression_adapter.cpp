#include "progression_adapter.hpp"

#include "ue_access.hpp"

#include <e33/ue/build_check.hpp>
#include <e33/ue/frame.hpp>
#include <e33/ue/memory.hpp>
#include <e33/ue/reflection.hpp>

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

namespace e33::game
{

namespace
{

using access::is_a;
using access::warn_once;
using ue::UObject;

constexpr std::wstring_view character_class = L"/Game/Gameplay/CharacterData/BP_CharacterData.BP_CharacterData_C";
constexpr std::wstring_view graph_class
	= L"/Game/Gameplay/SkillTree/BP_CharacterSkillGraphSystem.BP_CharacterSkillGraphSystem_C";
constexpr std::wstring_view sets_class = L"/Game/Gameplay/GearSet/PassiveEffectsSetManager/"
										 L"BP_PassiveEffectsSetManager.BP_PassiveEffectsSetManager_C";
constexpr std::wstring_view upgrades_class = L"/Game/Gameplay/Pictos/BP_ItemUpgradeSystem.BP_ItemUpgradeSystem_C";
constexpr std::wstring_view gear_class = L"BP_ItemInstance_Gear_C";
constexpr std::wstring_view gear_path = L"/Game/Gameplay/Pictos/BP_ItemInstance_Gear.BP_ItemInstance_Gear_C";
constexpr std::wstring_view skill_class = L"BP_DataAsset_Skill_C";
constexpr std::wstring_view look_writer = L"LoadCharacterCustomizationFromItemData";
constexpr std::wstring_view upgrade_reason = L"Co-op";

struct Writer
{
	ProgressionKind kind;
	std::wstring_view klass;
	std::wstring_view function;
	std::wstring_view success; // the bool output that says the call did its work; empty for a call without one
};

// In the kinds' order
constexpr std::array writers{
	Writer{ ProgressionKind::attributes, character_class, L"LoadAssignedAttributePoints", {} },
	Writer{ ProgressionKind::attributes_reset, character_class, L"ResetAssignedAttributePoints", {} },
	Writer{ ProgressionKind::lumina_worn, character_class, L"TryEquipLuminaPassive", L"Successful" },
	Writer{ ProgressionKind::lumina_off, character_class, L"UnequipLuminaPassive", {} },
	Writer{ ProgressionKind::luminas_off, character_class, L"UnequipLuminaPassiveList", {} },
	Writer{ ProgressionKind::lumina_point, character_class, L"AddLuminaPointFromConsumable", {} },
	Writer{ ProgressionKind::equip, character_class, L"EquipItemInstanceInSlot", {} },
	Writer{ ProgressionKind::unequip, character_class, L"UnequipItemInstanceInSlot", {} },
	Writer{ ProgressionKind::customization, character_class, L"SetCharacterCustomizationItemData", {} },
	Writer{ ProgressionKind::skill_learnt, graph_class, L"TryUnlockSkill", L"Success" },
	Writer{ ProgressionKind::skills_reset, graph_class, L"ResetProgression", {} },
	Writer{ ProgressionKind::skill_slotted, graph_class, L"EquipSkillAtSlot", {} },
	Writer{ ProgressionKind::skill_off, graph_class, L"UnequipSkill", {} },
	Writer{ ProgressionKind::set_saved, sets_class, L"UpdateOrCreatePassiveEffectsSet", {} },
	Writer{ ProgressionKind::set_renamed, sets_class, L"UpdatePassiveEffectsSetIdentifier", {} },
	Writer{ ProgressionKind::set_deleted, sets_class, L"DeletePassiveEffectsSet", {} },
	Writer{ ProgressionKind::set_worn, sets_class, L"ApplyPassiveEffectsSet", {} },
	Writer{ ProgressionKind::weapon_upgrade, upgrades_class, L"UpgradeWeaponFromInstance", {} },
	Writer{ ProgressionKind::tint_upgrade, upgrades_class, L"UpgradeShardToNextLevel", L"bIsUpgradeSuccessful" },
};

consteval bool in_kind_order()
{
	for (std::size_t i = 0; i < writers.size(); ++i)
	{
		if (static_cast<std::size_t>(writers[i].kind) != i + 1)
		{
			return false;
		}
	}
	return writers.size() == static_cast<std::size_t>(ProgressionKind::tint_upgrade);
}
static_assert(in_kind_order());

const Writer& writer_of(ProgressionKind kind)
{
	return writers[static_cast<std::size_t>(kind) - 1];
}

constexpr std::wstring_view weapon_panel
	= L"/Game/UI/Widgets/InGame_Menu/WeaponPanel/WBP_Panel_Weapon.WBP_Panel_Weapon_C";
constexpr std::wstring_view pictos_panel
	= L"/Game/UI/Widgets/InGame_Menu/Pictos_Panel/WBP_Panel_Pictos.WBP_Panel_Pictos_C";
constexpr std::wstring_view luminas_panel
	= L"/Game/UI/Widgets/InGame_Menu/Lumina_Panel/WBP_GM_Luminas_Panel.WBP_GM_Luminas_Panel_C";
constexpr std::wstring_view set_modal = L"/Game/UI/Widgets/InGame_Menu/GearSets/PassiveEffectsSets/"
										L"WBP_PassiveEffectsSetUpdateModal.WBP_PassiveEffectsSetUpdateModal_C";
constexpr std::wstring_view customization_panel
	= L"/Game/UI/Widgets/InGame_Menu/Customization/WBP_Category_Customization.WBP_Category_Customization_C";
constexpr std::wstring_view attributes_panel
	= L"/Game/UI/Widgets/InGame_Menu/Stats_Panel/WBP_AttributesStatsPanel.WBP_AttributesStatsPanel_C";
constexpr std::wstring_view skill_tree = L"/Game/UI/Widgets/RestMenu/Panels/WBP_Panel_SkillTree.WBP_Panel_SkillTree_C";
constexpr std::wstring_view skills_panel
	= L"/Game/UI/Widgets/InGame_Menu/Skill_Panel/WBP_GM_SkillsPanel.WBP_GM_SkillsPanel_C";
constexpr std::wstring_view lumina_entry
	= L"/Game/UI/Widgets/NPCServices/Blacksmith/WBP_LuminaConsumableEntry.WBP_LuminaConsumableEntry_C";
// Both the attributes panel's reset and the skill tree's are named after the skill tree's button
constexpr std::wstring_view reset_clicked = L"BndEvt__WBP_Panel_SkillTree_ResetButton_K2Node_ComponentBoundEvent_7_"
											L"CommonButtonBaseClicked__DelegateSignature";

// A press, and the fields that lead from its panel to the character's data: the panel's own, or the object it holds
struct Press
{
	std::wstring_view klass;
	std::wstring_view function;
	std::wstring_view field;
	std::wstring_view inner{};
};

// Where each panel acts on its character, before its own lock, write or spend
constexpr std::array presses{
	Press{ weapon_panel, L"OnWeaponItemClicked", L"CurrentCharacterData" },
	Press{ pictos_panel, L"OnPictoItemClicked", L"CurrentCharacterData" },
	Press{ pictos_panel, L"OnSlotClicked", L"CurrentCharacterData" },
	Press{ pictos_panel, L"ProcessUnequipSlot", L"CurrentCharacterData" },
	Press{ luminas_panel, L"ToggleLumina", L"CurrentCharacterData" },
	Press{ luminas_panel, L"ResetLuminas", L"CurrentCharacterData" },
	Press{ set_modal,
		L"BndEvt__WBP_ModalPopup_ConfirmButton_K2Node_ComponentBoundEvent_2_CommonButtonBaseClicked__DelegateSignature",
		L"PassiveEffectsSetViewItem", L"Current Character" },
	Press{ customization_panel, L"OnCustomizationItemClicked", L"CharacterData" },
	Press{ attributes_panel,
		L"BndEvt__WBP_AttributesStatsPanel_AssignButton_K2Node_ComponentBoundEvent_4_CommonButtonBaseClicked__"
		L"DelegateSignature",
		L"CurrentCharacterData" },
	Press{ attributes_panel, reset_clicked, L"CurrentCharacterData" },
	Press{ skill_tree, L"Action_LearnSkill", L"CurrentCharacter" },
	Press{ skill_tree, reset_clicked, L"CurrentCharacter" },
	Press{ skills_panel, L"OnSkillItemClicked", L"CurrentCharacterData" },
	Press{ skills_panel, L"OnSlotClicked", L"CurrentCharacterData" },
	Press{ skills_panel, L"ProcessUnequipSlot", L"CurrentCharacterData" },
	Press{ lumina_entry,
		L"BndEvt__WBP_CharacterCardButton_BaseButton_K2Node_ComponentBoundEvent_1_CommonButtonBaseClicked__"
		L"DelegateSignature",
		L"CharacterData" },
};

// ESkillNodeState of a skill tree node already learnt; ESlateVisibility::Collapsed
constexpr std::uint8_t learnt_node = 1;
constexpr std::uint8_t collapsed = 1;

// EModalUIResponse, the pictos panel's OnResponse to its modal for a picto another character wears
constexpr std::uint8_t picto_accepted = 1;
constexpr std::uint8_t picto_cancelled = 2;
constexpr std::uint8_t picto_swapped = 3;

// FEquipmentSlot: the item type (E_jRPG_ItemType, one byte), then the slot's index
constexpr ue::TypeSpec equipment_slot{ ue::TypeKind::structure, 8, false, L"FEquipmentSlot" };
constexpr std::size_t slot_index = 4;
// S_CharacterCustomizationItemData: the skin's item name, then the face's
constexpr ue::TypeSpec customization_items{ ue::TypeKind::structure, 0x10, false, L"S_CharacterCustomizationItemData" };
// S_CharacterCustomization: the skin's and the face's TSoftClassPtr, each an FWeakObjectPtr, then FSoftObjectPath
// {FName package; FName asset; FString sub path}
constexpr ue::TypeSpec customization_look{ ue::TypeKind::structure, 0x50, false, L"S_CharacterCustomization" };
constexpr std::array<std::size_t, 2> look_sub_paths{ 0x18, 0x40 };

std::wstring hook_path(std::wstring_view klass, std::wstring_view function)
{
	return std::wstring(klass) + L":" + std::wstring(function);
}

ue::reflection::Property parameter(const ue::Call& call, std::wstring_view name)
{
	return ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(call.function()), name);
}

// A parameter's bytes when it has the type the code lays out; null otherwise.
const std::byte* param_of(const ue::Call& call, std::wstring_view name, const ue::TypeSpec& spec)
{
	return ue::reflection::type_matches(parameter(call, name), spec)
			   ? static_cast<const std::byte*>(call.param_address(name))
			   : nullptr;
}

// An FString parameter's text; nullopt when it is not one.
std::optional<std::string> string_param(const ue::Call& call, std::wstring_view name)
{
	const auto* string = parameter(call, name).class_name == L"StrProperty"
							 ? static_cast<const ue::ArrayHeader*>(call.param_address(name))
							 : nullptr;
	if (string == nullptr)
	{
		return std::nullopt;
	}
	return core::text::to_utf8(ue::read_string(*string));
}

} // namespace

ProgressionAdapter::ProgressionAdapter(GameAdapter& game, AvatarAdapter& avatars) : m_game(game), m_avatars(avatars)
{}

void ProgressionAdapter::add_hooks(const AddHook& add)
{
	for (const Writer& writer : writers)
	{
		add(
			hook_path(writer.klass, writer.function),
			[this, kind = writer.kind](ue::Call& call)
			{
				const UObject* data = kind <= ProgressionKind::skill_off ? data_of(kind, call.object()) : nullptr;
				// A save's load and a joining character's state call kinds 1, 7 and 9 and the skill graph's own load
				// with the character's dispatch off; nothing but their panels calls the others
				const bool dispatch
					= kind > ProgressionKind::skill_off
					  || (data != nullptr
						  && m_reflected.read_bool(data, L"ShouldDispatchModifications").value_or(false));
				// A call that cannot be read is not sent, but counts for the depth all the same
				m_progression->call_started(call_of(kind, call, data), dispatch);
			},
			[this, success = writer.success](ue::Call& call)
			{
				const bool* done = success.empty() ? nullptr : call.param<bool>(success);
				m_progression->call_ended(success.empty() || (done != nullptr && *done));
			});
	}
	// Wherever the look is written (a menu, a game action, a cinematic, an item's removal, this machine's apply), the
	// pawns that show that character take it: on the origin the writer's post hook comes before the menu's second call.
	// A load writes with the dispatch off
	add(hook_path(character_class, look_writer), {},
		[this](ue::Call& call)
		{
			if (const std::optional<std::string> character = character_name(call.object()))
			{
				m_avatars.look_changed(
					*character, !m_reflected.read_bool(call.object(), L"ShouldDispatchModifications").value_or(false));
			}
		});
}

void ProgressionAdapter::add_press_hooks(const AddHook& add, Refuse refuse, Refuse refuse_taking)
{
	for (const Press& press : presses)
	{
		add(hook_path(press.klass, press.function),
			[this, &press, refuse](ue::Call& call)
			{
				const UObject* data = m_reflected.object_field(call.object(), press.field);
				if (data != nullptr && !press.inner.empty())
				{
					data = m_reflected.object_field(data, press.inner);
				}
				const std::optional<std::string> character = data != nullptr ? character_name(data) : std::nullopt;
				if (character && refuse(*character))
				{
					call.skip();
				}
			},
			{});
	}
	// Taking the picto or swapping unequips its wearer; the cancel is the game's own way out, which ends the selection
	add(hook_path(pictos_panel, L"OnResponse"),
		[this, refuse_taking = std::move(refuse_taking)](ue::Call& call)
		{
			std::uint8_t* response = call.param<std::uint8_t>(L"InUserResponse");
			if (response == nullptr || (*response != picto_accepted && *response != picto_swapped))
			{
				return;
			}
			if (const std::optional<std::string> wearer = wearer_of(call.object()); wearer && refuse_taking(*wearer))
			{
				*response = picto_cancelled;
			}
		},
		{});
}

void ProgressionAdapter::add_view_hooks(const AddHook& add, Refuse forbidden, Refuse refuse)
{
	// Every load: the game's own page change, the selector's switch (which leaves the read-only value as it was) and
	// the reload after a learn or a reset
	add(hook_path(skill_tree, L"LoadCharacter"), {},
		[this, forbidden](ue::Call& call)
		{
			fit_tree(call.object(), forbidden);
		});
	// The game's value goes through as the page's or, on a character this player may not change, becomes read-only
	add(
		hook_path(skill_tree, L"BPI_SetIsReadOnly"),
		[this, forbidden](ue::Call& call)
		{
			bool* read_only = call.param<bool>(L"IsReadOnly");
			if (m_fitting || read_only == nullptr)
			{
				return;
			}
			m_tree = ue::Weak::from(call.object());
			m_tree_read_only = *read_only;
			if (const std::optional<std::string> character = tree_character(call.object()))
			{
				*read_only = *read_only || forbidden(*character);
			}
		},
		[this, forbidden](ue::Call& call)
		{
			if (!m_fitting)
			{
				fit_tree(call.object(), forbidden);
			}
		});
	// The game plays its forbidden feedback for a node not learnt on a read-only page; the notice says why
	add(hook_path(skill_tree, L"OnSkillNodeClicked"),
		[this, refuse = std::move(refuse)](ue::Call& call)
		{
			UObject* const* node = call.param<UObject*>(L"SkillNodeWidget");
			if (node == nullptr || *node == nullptr || !read_only_ours(call.object())
				|| m_reflected.read<std::uint8_t>(*node, L"SkillNodeState").value_or(learnt_node) == learnt_node)
			{
				return;
			}
			if (const std::optional<std::string> character = tree_character(call.object()))
			{
				static_cast<void>(refuse(*character));
			}
		},
		{});
}

void ProgressionAdapter::add_level_hooks(const AddHook& add, std::function<bool()> active)
{
	// GenerateItem's (loot) and MergeItem's (a merchant's) raise; nothing of the game's own then reaches the wearers
	add(hook_path(gear_path, L"TryUpgradeLevel"), {},
		[this, active = std::move(active)](ue::Call& call)
		{
			const bool* upgraded = call.param<bool>(L"HasUpgraded");
			if (upgraded == nullptr || !*upgraded || !active())
			{
				return;
			}
			for (UObject* data : characters())
			{
				if (std::ranges::contains(worn(data), call.object()))
				{
					wear_unlocked(data, call.object());
				}
			}
		});
}

void ProgressionAdapter::wear_unlocked()
{
	for (UObject* data : characters())
	{
		for (UObject* instance : worn(data))
		{
			wear_unlocked(data, instance);
		}
	}
}

std::vector<UObject*> ProgressionAdapter::characters()
{
	std::vector<UObject*> out;
	const UObject* instance = m_game.game_instance();
	const ue::maps::Map* characters = instance != nullptr ? collection() : nullptr;
	if (characters == nullptr)
	{
		return out;
	}
	for (const auto& [name, value] : characters->pairs(instance))
	{
		UObject* data = *static_cast<UObject**>(value);
		if (data != nullptr && !ue::objects::is_garbage(data))
		{
			out.push_back(data);
		}
	}
	return out;
}

std::vector<UObject*> ProgressionAdapter::worn(const UObject* data)
{
	std::vector<UObject*> out;
	if (!m_equipment)
	{
		auto found = ue::maps::Map::declared(
			ue::reflection::find_property(access::struct_of(data), L"EquipmentInstancePerSlot"));
		if (!found)
		{
			warn_once("progression: " + found.error());
			return out;
		}
		m_equipment.emplace(std::move(*found));
	}
	for (const auto& [slot, value] : m_equipment->entries(data))
	{
		if (UObject* instance = *static_cast<UObject**>(value); instance != nullptr)
		{
			out.push_back(instance);
		}
	}
	return out;
}

void ProgressionAdapter::wear_unlocked(UObject* data, UObject* instance)
{
	ue::Frame* wear = m_reflected.frame(data, L"EquipMissingLuminaPassivesFromItemInstance");
	if (wear == nullptr)
	{
		return;
	}
	const std::optional<ue::ArrayHeader> before = m_reflected.read<ue::ArrayHeader>(data, L"EquippedPassiveEffects");
	wear->set<UObject*>(L"ItemInstance", instance);
	if (!call(wear, data))
	{
		return;
	}
	const std::optional<ue::ArrayHeader> after = m_reflected.read<ue::ArrayHeader>(data, L"EquippedPassiveEffects");
	if (!before || !after || after->data == nullptr)
	{
		return;
	}
	const auto* luminas = static_cast<const ue::FName*>(after->data);
	for (std::int32_t i = before->num; i < after->num; ++i)
	{
		core::log::info("progression: {} wears {}, which its gear's level unlocks",
			character_name(data).value_or("a character"), text_of(luminas[i]));
	}
}

std::optional<std::string> ProgressionAdapter::tree_character(const UObject* page)
{
	const UObject* data = m_reflected.object_field(page, L"CurrentCharacter");
	return data != nullptr ? character_name(data) : std::nullopt;
}

bool ProgressionAdapter::read_only_ours(const UObject* page)
{
	return m_tree.get() == page && !m_tree_read_only && m_reflected.read_bool(page, L"IsReadOnly").value_or(false);
}

void ProgressionAdapter::fit_tree(UObject* page, const Refuse& forbidden)
{
	const std::optional<bool> shown = m_reflected.read_bool(page, L"IsReadOnly");
	const std::optional<std::string> character = tree_character(page);
	if (!shown || !character)
	{
		return;
	}
	// Only this adapter writes a page it follows: another page's value is the game's own
	if (m_tree.get() != page)
	{
		m_tree = ue::Weak::from(page);
		m_tree_read_only = *shown;
	}
	const bool ours = !m_tree_read_only && forbidden(*character);
	if (*shown != (m_tree_read_only || ours))
	{
		ue::Frame* set = m_reflected.frame(page, L"BPI_SetIsReadOnly");
		if (set == nullptr)
		{
			return;
		}
		set->set<bool>(L"IsReadOnly", !*shown);
		m_fitting = true;
		const bool called = call(set, page);
		m_fitting = false;
		if (!called)
		{
			return;
		}
	}
	// The game's line names a rest point, which is not why
	if (UObject* line = ours ? m_reflected.object_field(page, L"ReadOnlyText") : nullptr; line != nullptr)
	{
		if (ue::Frame* hide = m_reflected.frame(line, L"SetVisibility"); hide != nullptr)
		{
			hide->set_raw(L"InVisibility", std::as_bytes(std::span(&collapsed, 1)));
			static_cast<void>(call(hide, line));
		}
	}
}

std::vector<std::string> ProgressionAdapter::wearers(std::string_view gear)
{
	std::vector<std::string> out;
	const UObject* instance = m_game.game_instance();
	const ue::maps::Map* characters = instance != nullptr ? collection() : nullptr;
	const std::optional<ue::FName> id = characters != nullptr ? name(std::string(gear)) : std::nullopt;
	if (!id)
	{
		return out;
	}
	// GetCharactersWithItemEquipped's own walk, without its array of structs
	for (const auto& [character, value] : characters->pairs(instance))
	{
		UObject* data = *static_cast<UObject**>(value);
		if (data == nullptr || ue::objects::is_garbage(data))
		{
			continue;
		}
		ue::Frame* has = m_reflected.frame(data, L"HasItemEquipped");
		if (has == nullptr)
		{
			break;
		}
		has->set<ue::FName>(L"ItemId", *id).set<bool>(L"IsEquipped", false);
		if (call(has, data) && has->get<bool>(L"IsEquipped").value_or(false))
		{
			out.push_back(text_of(character));
		}
	}
	return out;
}

std::optional<ProgressionCall> ProgressionAdapter::call_of(
	ProgressionKind kind, const ue::Call& call, const UObject* data)
{
	ProgressionCall out{ .kind = kind };
	if (kind <= ProgressionKind::skill_off)
	{
		std::optional<std::string> character = data != nullptr ? character_name(data) : std::nullopt;
		if (!character)
		{
			return std::nullopt;
		}
		out.character = std::move(*character);
	}
	const auto named = [&](std::wstring_view name)
	{
		const auto* value = call.param<ue::FName>(name);
		if (value != nullptr)
		{
			out.name = text_of(*value);
		}
		return value != nullptr;
	};
	const auto asset = [&](std::wstring_view name)
	{
		UObject* const* object = call.param<UObject*>(name);
		if (object != nullptr && *object != nullptr)
		{
			out.name = core::text::to_utf8(ue::objects::path_of(*object));
			return true;
		}
		return false;
	};
	const auto gear_id = [&](std::wstring_view name)
	{
		UObject* const* item = call.param<UObject*>(name);
		const std::optional<ue::FName> id = item != nullptr && *item != nullptr
												? m_reflected.read<ue::FName>(*item, L"ItemDefinitionID")
												: std::nullopt;
		if (id)
		{
			out.name = text_of(*id);
		}
		return id.has_value();
	};
	const auto slot = [&]
	{
		const std::byte* bytes = param_of(call, L"Slot", equipment_slot);
		if (bytes != nullptr)
		{
			out.slot_type = static_cast<std::uint8_t>(bytes[0]);
			std::memcpy(&out.index, bytes + slot_index, sizeof(out.index));
		}
		return bytes != nullptr;
	};
	const auto text = [&](std::wstring_view name, std::string& to)
	{
		std::optional<std::string> value = string_param(call, name);
		if (value)
		{
			to = std::move(*value);
		}
		return value.has_value();
	};
	const auto set_character = [&]
	{
		UObject* const* other = call.param<UObject*>(L"CurrentCharacter");
		std::optional<std::string> character
			= other != nullptr && *other != nullptr ? character_name(*other) : std::nullopt;
		if (character)
		{
			out.character = std::move(*character);
		}
		return character.has_value();
	};

	bool read = true;
	switch (kind)
	{
		case ProgressionKind::attributes:
		{
			const ue::reflection::Property property = parameter(call, L"InputPin");
			const auto map = ue::maps::Map::of(property, ue::maps::byte_enum_key, ue::type_spec<std::int32_t>());
			const auto* value = static_cast<const std::byte*>(call.param_address(L"InputPin"));
			if (!map)
			{
				warn_once("progression: LoadAssignedAttributePoints' InputPin: " + map.error());
			}
			read = map && value != nullptr;
			if (read)
			{
				// The map's container is the call's parameters
				for (const auto& [key, points] : map->entries(value - property.offset))
				{
					std::int32_t count = 0;
					std::memcpy(&count, points, sizeof(count));
					out.points.emplace_back(static_cast<std::uint8_t>(key[0]), count);
				}
			}
			break;
		}
		case ProgressionKind::attributes_reset:
		case ProgressionKind::lumina_point:
		case ProgressionKind::skills_reset:
			break;
		case ProgressionKind::lumina_worn:
		case ProgressionKind::lumina_off:
			read = named(L"Name");
			break;
		case ProgressionKind::luminas_off:
		{
			const ue::reflection::Property property = parameter(call, L"PassiveIDs");
			const auto* list = property.class_name == L"ArrayProperty"
									   && ue::reflection::type_matches(
										   ue::reflection::array_inner(property), ue::type_spec<ue::FName>())
								   ? static_cast<const ue::ArrayHeader*>(call.param_address(L"PassiveIDs"))
								   : nullptr;
			read = list != nullptr;
			const auto* names = read ? static_cast<const ue::FName*>(list->data) : nullptr;
			for (std::int32_t i = 0; names != nullptr && i < list->num; ++i)
			{
				out.luminas.push_back(text_of(names[i]));
			}
			break;
		}
		case ProgressionKind::equip:
			read = slot() && gear_id(L"Item");
			break;
		case ProgressionKind::unequip:
			read = slot();
			break;
		case ProgressionKind::customization:
		{
			const std::byte* items = param_of(call, L"CharacterCustomizationItemData", customization_items);
			read = items != nullptr;
			std::array<ue::FName, 2> names{};
			if (read)
			{
				std::memcpy(names.data(), items, sizeof(names));
			}
			// None, which the writer skips, goes as nothing
			out.name = names[0] == ue::FName{} ? std::string{} : text_of(names[0]);
			out.other = names[1] == ue::FName{} ? std::string{} : text_of(names[1]);
			break;
		}
		case ProgressionKind::skill_learnt:
			read = asset(L"Skill");
			break;
		case ProgressionKind::skill_slotted:
		{
			const auto* index = call.param<std::int32_t>(L"Index");
			read = asset(L"SkillDefinition") && index != nullptr;
			out.index = index != nullptr ? *index : 0;
			break;
		}
		case ProgressionKind::skill_off:
			read = asset(L"SkillID");
			break;
		case ProgressionKind::set_saved:
		case ProgressionKind::set_worn:
			read = text(L"PassiveEffectsSetID", out.name) && set_character();
			break;
		case ProgressionKind::set_renamed:
			read = text(L"CurrentId", out.name) && text(L"NewId", out.other);
			break;
		case ProgressionKind::set_deleted:
			read = text(L"PassiveEffectsSetID", out.name);
			break;
		case ProgressionKind::weapon_upgrade:
			read = gear_id(L"ItemInstance");
			break;
		case ProgressionKind::tint_upgrade:
			read = named(L"ShardName");
			break;
	}
	if (!read)
	{
		warn_once("progression: a call of " + core::text::to_utf8(writer_of(kind).function)
				  + " could not be read (a parameter not laid out as expected, or no object), so it is not sent");
		return std::nullopt;
	}
	return out;
}

UObject* ProgressionAdapter::data_of(ProgressionKind kind, UObject* object)
{
	if (kind < ProgressionKind::skill_learnt)
	{
		return object;
	}
	// The skill graph keeps no pointer to its character
	const UObject* instance = m_game.game_instance();
	const ue::maps::Map* characters = instance != nullptr && object != nullptr ? collection() : nullptr;
	if (characters == nullptr)
	{
		return nullptr;
	}
	for (const auto& [id, value] : characters->pairs(instance))
	{
		UObject* data = *static_cast<UObject* const*>(value);
		if (data != nullptr && !ue::objects::is_garbage(data)
			&& m_reflected.object_field(data, L"SkillGraphSystem") == object)
		{
			return data;
		}
	}
	return nullptr;
}

bool ProgressionAdapter::apply(const ProgressionCall& call)
{
	UObject* owner = owner_of(call);
	const Writer& writer = writer_of(call.kind);
	ue::Frame* frame = m_reflected.frame(owner, writer.function);
	if (frame == nullptr || !set_parameters(*frame, call))
	{
		return false;
	}
	// A cached frame keeps the last call's outputs, which a path that returns without setting them would leave
	if (!writer.success.empty())
	{
		frame->set<bool>(writer.success, false);
	}
	if (!this->call(frame, owner) || (!writer.success.empty() && !frame->get<bool>(writer.success).value_or(false)))
	{
		return false;
	}
	if (call.kind == ProgressionKind::customization)
	{
		// As every caller of the writer pairs them; its post hook gives the avatars the look
		if (!this->call(m_reflected.frame(owner, look_writer), owner))
		{
			return false;
		}
		show_look(call, owner);
	}
	return true;
}

UObject* ProgressionAdapter::owner_of(const ProgressionCall& call)
{
	if (call.kind <= ProgressionKind::customization)
	{
		return character(call.character);
	}
	if (call.kind <= ProgressionKind::skill_off)
	{
		return m_reflected.object_field(character(call.character), L"SkillGraphSystem");
	}
	return m_reflected.object_field(m_game.game_instance(),
		call.kind <= ProgressionKind::set_worn ? L"PassiveEffectsSetManager" : L"InventorySystem");
}

bool ProgressionAdapter::set_parameters(ue::Frame& frame, const ProgressionCall& call)
{
	switch (call.kind)
	{
		case ProgressionKind::attributes:
		{
			std::vector<std::byte> keys;
			std::vector<std::byte> values;
			for (const auto& [attribute, points] : call.points)
			{
				keys.push_back(static_cast<std::byte>(attribute));
				const std::span<const std::byte> bytes = std::as_bytes(std::span(&points, 1));
				values.insert(values.end(), bytes.begin(), bytes.end());
			}
			frame.set_map(L"InputPin", ue::maps::byte_enum_key, ue::type_spec<std::int32_t>(), keys, values);
			return true;
		}
		case ProgressionKind::attributes_reset:
		case ProgressionKind::lumina_point:
		case ProgressionKind::skills_reset:
			return true;
		case ProgressionKind::lumina_worn:
		case ProgressionKind::lumina_off:
		case ProgressionKind::tint_upgrade:
		{
			const std::optional<ue::FName> id = name(call.name);
			if (!id)
			{
				return false;
			}
			frame.set<ue::FName>(call.kind == ProgressionKind::tint_upgrade ? L"ShardName" : L"Name", *id);
			return true;
		}
		case ProgressionKind::luminas_off:
		{
			std::vector<ue::FName> ids;
			for (const std::string& lumina : call.luminas)
			{
				const std::optional<ue::FName> id = name(lumina);
				if (!id)
				{
					return false;
				}
				ids.push_back(*id);
			}
			frame.set_names(L"PassiveIDs", ids);
			return true;
		}
		case ProgressionKind::equip:
		case ProgressionKind::unequip:
		{
			if (call.kind == ProgressionKind::equip)
			{
				UObject* item = gear(call.name);
				if (item == nullptr)
				{
					return false;
				}
				frame.set<UObject*>(L"Item", item);
			}
			std::array<std::byte, 8> slot{};
			slot[0] = static_cast<std::byte>(call.slot_type);
			std::memcpy(slot.data() + slot_index, &call.index, sizeof(call.index));
			frame.set_struct(L"Slot", equipment_slot.struct_name, slot);
			return true;
		}
		case ProgressionKind::customization:
		{
			// None where the origin's was: the writer keeps that one
			std::array<ue::FName, 2> items{};
			for (const auto& [text, item] : { std::pair{ &call.name, &items[0] }, std::pair{ &call.other, &items[1] } })
			{
				const std::optional<ue::FName> id = text->empty() ? std::optional(ue::FName{}) : name(*text);
				if (!id)
				{
					return false;
				}
				*item = *id;
			}
			frame.set_struct(
				L"CharacterCustomizationItemData", customization_items.struct_name, std::as_bytes(std::span(items)));
			return true;
		}
		case ProgressionKind::skill_learnt:
		case ProgressionKind::skill_slotted:
		case ProgressionKind::skill_off:
		{
			UObject* found = skill(call.name);
			if (found == nullptr)
			{
				return false;
			}
			if (call.kind == ProgressionKind::skill_slotted)
			{
				frame.set<UObject*>(L"SkillDefinition", found).set<std::int32_t>(L"Index", call.index);
			}
			else
			{
				frame.set<UObject*>(call.kind == ProgressionKind::skill_learnt ? L"Skill" : L"SkillID", found);
			}
			return true;
		}
		case ProgressionKind::set_saved:
		case ProgressionKind::set_worn:
		{
			UObject* data = character(call.character);
			if (data == nullptr)
			{
				return false;
			}
			frame.set_string(L"PassiveEffectsSetID", core::text::to_wide(call.name))
				.set<UObject*>(L"CurrentCharacter", data);
			return true;
		}
		case ProgressionKind::set_renamed:
			frame.set_string(L"CurrentId", core::text::to_wide(call.name))
				.set_string(L"NewId", core::text::to_wide(call.other));
			return true;
		case ProgressionKind::set_deleted:
			frame.set_string(L"PassiveEffectsSetID", core::text::to_wide(call.name));
			return true;
		case ProgressionKind::weapon_upgrade:
		{
			UObject* item = gear(call.name);
			if (item == nullptr)
			{
				return false;
			}
			frame.set<UObject*>(L"ItemInstance", item).set_string(L"DebugReason", upgrade_reason);
			return true;
		}
	}
	return false;
}

void ProgressionAdapter::show_look(const ProgressionCall& call, UObject* data)
{
	const ue::reflection::Property* look = m_reflected.field(data, L"CharacterCustomization");
	if (look == nullptr || !ue::reflection::type_matches(*look, customization_look))
	{
		warn_once("progression: a character's CharacterCustomization is not laid out as expected");
		return;
	}
	const std::span<const std::byte> bytes(
		reinterpret_cast<const std::byte*>(data) + look->offset, static_cast<std::size_t>(customization_look.size));
	// The struct goes as bytes: a sub path, an FString, would then be the character's and the call's at once. A class
	// asset's soft path has none
	for (const std::size_t at : look_sub_paths)
	{
		ue::ArrayHeader sub;
		std::memcpy(&sub, bytes.data() + at, sizeof(sub));
		if (sub.num != 0)
		{
			warn_once("progression: a character's look names a sub path, which cannot be replicated");
			return;
		}
	}
	m_avatars.show_own_look(call.character, bytes);
}

const ue::maps::Map* ProgressionAdapter::collection()
{
	if (m_collection)
	{
		return &*m_collection;
	}
	const UObject* instance = m_game.game_instance();
	if (instance == nullptr)
	{
		return nullptr;
	}
	auto found = ue::maps::Map::of<UObject*>(
		ue::reflection::find_property(access::struct_of(instance), L"CharactersCollection"));
	if (!found)
	{
		warn_once("progression: " + found.error());
		return nullptr;
	}
	m_collection.emplace(std::move(*found));
	return &*m_collection;
}

UObject* ProgressionAdapter::character(const std::string& name)
{
	const UObject* instance = m_game.game_instance();
	const ue::maps::Map* characters = instance != nullptr ? collection() : nullptr;
	const std::optional<ue::FName> id = characters != nullptr ? this->name(name) : std::nullopt;
	void* value = id ? characters->find(instance, *id) : nullptr;
	UObject* data = value != nullptr ? *static_cast<UObject**>(value) : nullptr;
	return data != nullptr && !ue::objects::is_garbage(data) ? data : nullptr;
}

std::optional<std::string> ProgressionAdapter::character_name(const UObject* data)
{
	const std::optional<ue::FName> id = m_reflected.read<ue::FName>(data, L"HardcodedNameID");
	return id ? std::optional(text_of(*id)) : std::nullopt;
}

std::optional<std::string> ProgressionAdapter::wearer_of(const UObject* panel)
{
	// FCharacterAssignedEquipment, a Blueprint struct: its members' names end in a GUID
	const ue::reflection::Property* assigned = m_reflected.field(panel, L"ProcessedCurrentlyAssignedCharacter");
	const ue::reflection::Property member
		= assigned != nullptr
			  ? ue::reflection::find_property_prefix(ue::reflection::struct_of(*assigned), L"CharacterData_")
			  : ue::reflection::Property{};
	if (!member || member.class_name != L"ObjectProperty")
	{
		warn_once("progression: WBP_Panel_Pictos_C.ProcessedCurrentlyAssignedCharacter has no CharacterData: taking "
				  "another player's picto is not refused");
		return std::nullopt;
	}
	UObject* data = nullptr;
	std::memcpy(&data, reinterpret_cast<const std::byte*>(panel) + assigned->offset + member.offset, sizeof(data));
	return data != nullptr && !ue::objects::is_garbage(data) ? character_name(data) : std::nullopt;
}

UObject* ProgressionAdapter::gear(const std::string& item)
{
	UObject* system = m_reflected.object_field(m_game.game_instance(), L"InventorySystem");
	ue::Frame* find = m_reflected.frame(system, L"FindItemInstanceByID");
	const std::optional<ue::FName> id = name(item);
	if (find == nullptr || !id)
	{
		return nullptr;
	}
	find->set<ue::FName>(L"ItemDefinitionID", *id).set<UObject*>(L"ItemInstance", nullptr);
	if (!call(find, system))
	{
		return nullptr;
	}
	UObject* instance = find->get<UObject*>(L"ItemInstance").value_or(nullptr);
	if (instance == nullptr || !is_a(instance, gear_class))
	{
		core::log::warn("progression: no gear instance of '{}' here", item);
		return nullptr;
	}
	return instance;
}

UObject* ProgressionAdapter::skill(const std::string& path)
{
	const std::wstring wide = core::text::to_wide(path);
	UObject* found = ue::objects::find_object(wide);
	if (found == nullptr)
	{
		// Not loaded on this machine yet: "/Game/A/DA_Skill.DA_Skill" is the package "/Game/A/DA_Skill" and its asset
		const std::size_t slash = wide.find_last_of(L'/');
		const std::size_t dot = wide.find(L'.', slash == std::wstring::npos ? 0 : slash);
		if (dot == std::wstring::npos)
		{
			core::log::warn("progression: the skill {} is not an asset's path", path);
			return nullptr;
		}
		const std::wstring_view whole(wide);
		const auto loaded = ue::build_check::load_blocking(whole.substr(0, dot), whole.substr(dot + 1), false);
		if (!loaded)
		{
			core::log::warn("progression: the skill {} could not be loaded: {}", path, loaded.error());
			return nullptr;
		}
		found = *loaded;
	}
	if (found == nullptr || !is_a(found, skill_class))
	{
		core::log::warn("progression: no skill {} here", path);
		return nullptr;
	}
	return found;
}

bool ProgressionAdapter::call(ue::Frame* frame, UObject* object)
{
	if (frame == nullptr)
	{
		return false;
	}
	if (const auto called = frame->invoke(object); !called)
	{
		warn_once("progression: " + called.error());
		return false;
	}
	return true;
}

std::optional<ue::FName> ProgressionAdapter::name(const std::string& text)
{
	return m_reflected.name(core::text::to_wide(text));
}

std::string ProgressionAdapter::text_of(ue::FName name)
{
	const std::wstring text = ue::names::to_string(name);
	m_reflected.remember_name(text, name);
	return core::text::to_utf8(text);
}

} // namespace e33::game
