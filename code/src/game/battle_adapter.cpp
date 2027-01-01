#include "battle_adapter.hpp"

#include "avatars.hpp"
#include "ue_access.hpp"

#include <e33/net/hash.hpp>
#include <e33/ue/build_check.hpp>
#include <e33/ue/crt.hpp>
#include <e33/ue/memory.hpp>

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <format>
#include <iterator>
#include <ranges>
#include <set>
#include <unordered_map>

namespace e33::game
{

using access::is_a;
using access::warn_once;
using ue::UObject;

namespace
{

constexpr std::wstring_view manager_functions
	= L"/Game/jRPGTemplate/Blueprints/Components/AC_jRPG_BattleManager.AC_jRPG_BattleManager_C:";
constexpr std::wstring_view manager_class
	= L"/Game/jRPGTemplate/Blueprints/Components/AC_jRPG_BattleManager.AC_jRPG_BattleManager_C";
constexpr std::wstring_view actions_class
	= L"/Game/jRPGTemplate/Blueprints/Components/AC_jRPG_ActionsManager.AC_jRPG_ActionsManager_C";
constexpr std::wstring_view actions_functions
	= L"/Game/jRPGTemplate/Blueprints/Components/AC_jRPG_ActionsManager.AC_jRPG_ActionsManager_C:";
constexpr std::wstring_view character_functions
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_Character_Battle_Base.BP_jRPG_Character_Battle_Base_C:";
constexpr std::wstring_view character_class = L"BP_jRPG_Character_Battle_Base_C";
constexpr std::wstring_view character_class_path
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_Character_Battle_Base.BP_jRPG_Character_Battle_Base_C";
// The game's battle functions the trace follows at the trace level, by class: every function of these names, the
// subclasses' overrides too
struct Traced
{
	std::wstring_view klass;
	std::vector<std::wstring_view> functions;
};
const std::array traced{
	Traced{ manager_class,
		{ L"StartBattleNEW", L"AddInitativeToAllCharacters", L"StartCharacterTurn", L"StartPlayerTurnChoice",
			L"RequestActionExecution", L"End Character Turn", L"OnCharacterActionFinished", L"CheckBattleEnd",
			L"StartBattleEndFlow", L"ProcessVictoryEndFlow", L"TryCounterAttack", L"TryGradientCounterAttack",
			L"BeginAOECounterAttack", L"StartCounterAttackInternal", L"OnParryAction", L"OnDodgeAction",
			L"OnJumpAction", L"OnJumpShot", L"OnGradientCounterAction", L"OnComboPressed", L"StartFreeAimFromUI",
			L"EnableFreeAimControls", L"DisableFreeAimControls", L"ShowBattleTooltip", L"QueueForcedNextCharacter",
			L"PerformFlee", L"PreStopBattleSystems", L"StopBattleSystems", L"CleanUpAfterBattle",
			L"OnRetryEncounterResponse", L"OnReserveTeamResponse", L"SpawnBackupTeam", L"OnBackupTeamLoaded",
			L"TriggerAbandonBattle", L"ForceBattleEnd", L"OnGameOverScreenClosed" } },
	Traced{ L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_Character_Battle_Base.BP_jRPG_Character_Battle_Base_C",
		{ L"On Action Finished", L"OnTurnEnded", L"ActivateActionEffect", L"OnBattleSequenceStarts",
			L"PerformActionByAI", L"PerformActionByAI_Internal", L"ExecuteSkillEvent", L"PerformStandardHit",
			L"PerformStandardHitOnCharacter", L"HitFeedback", L"StartCounterableMove", L"ExecuteSoloCounterAttack",
			L"BeginStaggerOnCountered", L"TryStartParry", L"TryStartDodge", L"TryStartJump", L"TryStartGradientParry",
			L"BeginJumpCounterAttackWindow", L"TryTriggerJumpCounterAttack", L"Try Activate Skill Combo",
			L"OnSkillComboFailed", L"StartFreeAim_Regular", L"FreeAimEndTurnInternal", L"TryCancelFreeAim",
			L"ShootFreeAimProjectile", L"PushBattleTurnState", L"PopAllBattleTurnStates", L"OnStartChoosingSkill",
			L"OnStartChoosingItem", L"OnStartChoosingUltimate", L"OnStopChoosingMagic", L"OnStopChoosingItem",
			L"OnStopChoosingUltimate", L"OnStartTargeting", L"OnStopTargeting", L"StartMoveToControlledBySequence",
			L"TryPerformLastStand", L"OnDeath" } },
	Traced{ L"/Game/jRPGTemplate/Blueprints/Components/AC_jRPG_CharacterBattleStats.AC_jRPG_CharacterBattleStats_C",
		{ L"ReceiveDamage", L"ReceiveDamageFromObject", L"SetHP", L"SetDead", L"CheckForDeath", L"Resurrect",
			L"ReduceAP", L"SetAP", L"RemoveInitiative", L"ActivateBuff", L"SetCurrentShieldPoints",
			L"SetCurrentBreakBarDamage" } },
	Traced{ L"/Game/Gameplay/Battle/SkillCombos/BP_BattleSequenceTimeline.BP_BattleSequenceTimeline_C",
		{ L"OnBattleSequenceActionReached", L"OnSkillEffectReached", L"OnSkillComboWindowStartReached",
			L"OnSkillComboWindowEndReached", L"TryActivate", L"OnBattleSequenceFinished", L"InterruptTimeline",
			L"ForceStopSequence", L"StopSequence" } },
	Traced{ L"/Game/Gameplay/EpicBattleSequence/BP_EpicBattleSequenceActor.BP_EpicBattleSequenceActor_C",
		{ L"StartSequence", L"QueueSequenceStop", L"ApplySequenceSnapping" } },
	Traced{ L"/Game/Gameplay/FreeAim/BP_FreeAimShooterBattleComponent.BP_FreeAimShooterBattleComponent_C",
		{ L"EnableFreeAim", L"OnFreeAimShootAction", L"EndFreeAim", L"CancelRegularFreeAim",
			L"OnFreeAimProjectileHit" } },
	Traced{ L"/Game/Gameplay/WorldSkills/BP_FreeAimProjectile_Base.BP_FreeAimProjectile_Base_C",
		{ L"TriggerRaycast", L"OnCollision" } },
	Traced{ L"/Game/Gameplay/Battle/LastStand/BP_LastStandSystem.BP_LastStandSystem_C",
		{ L"TryAddCharacterForLastStand", L"ProcessLastStandQueue", L"OnLastStandProcessFinished" } },
	Traced{ L"/Game/Gameplay/Battle/GradientGaugeSystem/BP_GradientGaugeSystem.BP_GradientGaugeSystem_C",
		{ L"ChangeGradientGauge", L"ConsumeCharge", L"SetCurrentGradientGauge" } },
	Traced{ L"/Game/Gameplay/Buffs/BP_BattleBuffComponent.BP_BattleBuffComponent_C",
		{ L"AddBuff", L"RemoveBuffInstance", L"RemoveBuffStacks" } },
	Traced{
		L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_Enemy_World_Base_Seamless.BP_jRPG_Enemy_World_Base_Seamless_C",
		{ L"StartBattle" } },
};
// The calls a hit of the attacker's own flow comes from; the stats' two only on another object than the attacker
constexpr std::array<std::wstring_view, 3> flow_hit_functions{ L"PerformStandardHit", L"PerformStandardHitOnCharacter",
	L"DealDamages" };
constexpr std::array<std::wstring_view, 2> flow_damage_functions{ L"ReceiveDamage", L"ReceiveDamageFromObject" };
constexpr std::wstring_view sequence_actor_functions
	= L"/Game/Gameplay/EpicBattleSequence/BP_EpicBattleSequenceActor.BP_EpicBattleSequenceActor_C:";
constexpr std::wstring_view sequence_end = L"ProcessSequenceEndedInternal";
constexpr std::wstring_view stats_functions
	= L"/Game/jRPGTemplate/Blueprints/Components/AC_jRPG_CharacterBattleStats.AC_jRPG_CharacterBattleStats_C:";
constexpr std::wstring_view timeline_functions
	= L"/Game/Gameplay/Battle/SkillCombos/BP_BattleSequenceTimeline.BP_BattleSequenceTimeline_C:";
constexpr std::wstring_view world_enemy_functions
	= L"/Game/jRPGTemplate/Blueprints/Basics/"
	  L"BP_jRPG_Enemy_World_Base_Seamless.BP_jRPG_Enemy_World_Base_Seamless_C:";
constexpr std::wstring_view world_enemy_class = L"BP_jRPG_Enemy_World_Base_Seamless_C";
constexpr std::wstring_view merchant_functions
	= L"/Game/Gameplay/Inventory/Merchant/BP_MerchantComponent.BP_MerchantComponent_C:";
constexpr std::wstring_view dialogue_system_functions
	= L"/Game/Gameplay/DialogueSystem/BP_DialogueSystemComponent.BP_DialogueSystemComponent_C:";
constexpr std::wstring_view trigger_battle_functions
	= L"/Game/Gameplay/GameActionsSystem/TriggerBattle/"
	  L"BP_GameActionInstance_TriggerBattle.BP_GameActionInstance_TriggerBattle_C:";
constexpr std::wstring_view executor_functions
	= L"/Game/Gameplay/GameActionsSystem/BP_GameActionExecutorComponent.BP_GameActionExecutorComponent_C:";
constexpr std::wstring_view merchant_panel_functions
	= L"/Game/UI/Widgets/InGame_Menu/Merchant/WBP_Merchant_Panel.WBP_Merchant_Panel_C:";
constexpr std::wstring_view rest_point_menu_functions
	= L"/Game/UI/Widgets/HUD_Exploration/WBP_SavePointMenu.WBP_SavePointMenu_C:";
constexpr std::wstring_view rest_point_back_click = L"BndEvt__WBP_SavePointMenu_WBP_CommonBoundActionButton_Back_"
													L"K2Node_ComponentBoundEvent_10_CommonButtonBaseClicked__"
													L"DelegateSignature";
// A victory's results screen, /Game/UI/Widgets/HUD_Battle/EndBattle/WBP_HUD_GM_EndBattle_Panel
constexpr std::wstring_view results_continue_press = L"BndEvt__WBP_HUD_GM_EndBattle_Panel_WBP_GM_PromptGeneric_"
													 L"Continue_K2Node_ComponentBoundEvent_0_OnPressed__"
													 L"DelegateSignature";
constexpr std::wstring_view game_instance_functions
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_GI_Custom.BP_jRPG_GI_Custom_C:";
constexpr std::wstring_view routed_instance_class
	= L"/Game/Gameplay/Battle/EventRoutingSystem/BP_RoutedEventInstance.BP_RoutedEventInstance_C";
constexpr std::wstring_view system_library = L"/Script/Engine.KismetSystemLibrary";
constexpr std::wstring_view statics_library = L"/Script/Engine.GameplayStatics";
constexpr std::wstring_view actor_class_path = L"/Script/Engine.Actor";
constexpr std::wstring_view component_class_path = L"/Script/Engine.ActorComponent";
constexpr std::wstring_view shooter_functions
	= L"/Game/Gameplay/FreeAim/BP_FreeAimShooterBattleComponent.BP_FreeAimShooterBattleComponent_C:";
constexpr std::wstring_view projectile_functions
	= L"/Game/Gameplay/WorldSkills/BP_FreeAimProjectile_Base.BP_FreeAimProjectile_Base_C:";
constexpr std::wstring_view battle_screen_functions
	= L"/Game/UI/Widgets/HUD_Battle/WBP_HUD_BattleScreen.WBP_HUD_BattleScreen_C:";
constexpr std::wstring_view game_over_screen_functions
	= L"/Game/UI/Widgets/HUD_Battle/SubWidget/WBP_jRPG_GameOverScreen.WBP_jRPG_GameOverScreen_C:";
constexpr std::wstring_view audio_modulation_library = L"/Script/AudioModulation.AudioModulationStatics";
// A battle character's look inputs, which turn its free aim's LookX and LookY
constexpr std::array look_inputs{
	L"InpActEvt_IA_CameraRightAction_Gamepad_K2Node_EnhancedInputActionEvent_2",
	L"InpActEvt_IA_CameraRightAction_Keyboard_K2Node_EnhancedInputActionEvent_4",
	L"InpActEvt_IA_CameraUpAction_Gamepad_K2Node_EnhancedInputActionEvent_1",
	L"InpActEvt_IA_CameraUpAction_Keyboard_K2Node_EnhancedInputActionEvent_3",
};
// The unique mechanics' components, by class name: a hero's own components are searched, as a lookup by path of a class
// not loaded walks every object
constexpr std::wstring_view charge_component = L"BP_UniqueMechanic_Charge_Component_C";
constexpr std::wstring_view stain_component = L"BP_StainHolderComponent_C";
constexpr std::wstring_view stance_component = L"BP_StanceMechanicComponent_C";
constexpr std::wstring_view masks_component = L"BP_UniqueMechanic_TransformMasks_Component_C";
constexpr std::wstring_view foretell_component = L"BP_UniqueMechanic_Foretell_Component_C";
constexpr std::wstring_view perfection_component = L"BP_PerfectionMechanicComponent_C";
// A stain's EAttackType: an empty slot, and the dark stains InsertStain keeps at the queue's front
constexpr std::uint8_t no_stain = 0;
constexpr std::uint8_t dark_stain = 6;
// E_UniqueMechanic_Foretell_ChargeType
constexpr std::array<std::pair<std::uint8_t, std::string_view>, 3> foretell_charges{ {
	{ 1, "Sun" },
	{ 2, "Moon" },
	{ 3, "Twilight" },
} };
// The repair's reasons: Debug, where a setter asserts on Invalid (EAPChangeReason, EPerfectionReason, EBattleContext,
// EStainChangeReason), and E_PerfectionUpdateType's SimpleUpdate
constexpr std::uint8_t ap_debug = 13;
constexpr std::uint8_t perfection_debug = 16;
constexpr std::uint8_t context_debug = 16;
constexpr std::uint8_t stain_debug = 4;
constexpr std::uint8_t perfection_simple_update = 2;
constexpr std::wstring_view repair_reason = L"E33AyoOnline repair";
// EDamageReason: the hits a defense can meet
constexpr std::uint8_t damage_skill_cast = 1;
constexpr std::uint8_t damage_attack = 4;
constexpr std::array random_functions{
	L"/Script/Engine.KismetMathLibrary:RandomFloat",
	L"/Script/Engine.KismetMathLibrary:RandomFloatInRange",
	L"/Script/Engine.KismetMathLibrary:RandomInteger",
	L"/Script/Engine.KismetMathLibrary:RandomIntegerInRange",
	L"/Script/Engine.KismetMathLibrary:RandomBool",
	L"/Script/Engine.KismetMathLibrary:RandomBoolWithWeight",
	L"/Script/Engine.KismetMathLibrary:RandomUnitVector",
	L"/Script/Engine.KismetMathLibrary:RandomRotator",
	L"/Script/Engine.KismetMathLibrary:RandomPointInBoundingBox",
	L"/Script/Engine.KismetArrayLibrary:Array_Random",
	L"/Script/Engine.KismetArrayLibrary:Array_Shuffle",
	// A random MultiGate's pick, through which many enemies choose their skill
	L"/Script/Engine.KismetNodeHelperLibrary:GetUnmarkedBit",
};

// FBattleStartParams
constexpr std::size_t params_size = 0x158;
constexpr std::size_t encounter_row = 0x00; // FDataTableRowHandle {UDataTable*; FName RowName}
constexpr std::size_t enemy_global_id = 0x10;
constexpr std::size_t engagement_type = 0x18;
constexpr std::size_t battle_map_actor = 0x20;
// TSoftObjectPtr: an FWeakObjectPtr, then FSoftObjectPath {FName package; FName asset; FString sub path}
constexpr std::size_t battle_map_soft = 0x28;
constexpr std::size_t data_layers = 0x50;
constexpr std::size_t transition_type = 0x60;
constexpr std::size_t camera_intro = 0x61;
constexpr std::size_t flee_impossible = 0x62;
constexpr std::size_t music_soft = 0x68; // S_MusicParameters: the music's TSoftObjectPtr, then its resume flag
constexpr std::size_t music_resume = 0x90;
constexpr std::size_t ambience_start = 0x98; // S_RangedAmbienceParameters: two BP_DataAsset_Ambience_C
constexpr std::size_t ambience_end = 0xA0;
constexpr std::size_t post_battle = 0xB8; // GameActionPostBattle, a BP_PDT_GameAction_C
constexpr std::size_t back_to_exploration = 0xC0;
constexpr std::size_t level_offset = 0xC4;
constexpr std::size_t override_party = 0xC8; // TArray<S_jRPG_PartySlot>: {FName; E_jRPG_FormationType}
constexpr std::size_t party_slot_size = 0xC;
constexpr std::size_t party_slot_formation = 0x8;
constexpr std::size_t allow_reserve_team = 0xD8;
// S_GameFlowTransitionRequest: what fades the screen back in once the battle is over
constexpr std::size_t exit_transition_type = 0xE0;
constexpr std::size_t exit_fade_in = 0xE8;
// S_BattleRewardParameters; its AdditionalLootItems map is reached through reflection
constexpr std::size_t rewards_experience = 0xF0;
constexpr std::size_t rewards_gold = 0xF8;
constexpr std::size_t rewards_progress_luminas = 0x100;
constexpr std::size_t rewards_override_loot = 0x101;
// FRoutedEventHandle {FGuid; FString DebugName}
constexpr std::size_t handle_size = 0x20;
constexpr std::size_t handle_debug_name = 0x10;
// EBattleActionEvent
constexpr std::uint8_t combo_window_pre = 1;
constexpr std::uint8_t combo_window_start = 2;
constexpr std::uint8_t combo_window_end = 3;
constexpr std::uint8_t action_effect = 4;
constexpr std::uint8_t combo_exit_point = 5;

template<typename T> T at(const std::byte* base, std::size_t offset)
{
	T value;
	std::memcpy(&value, base + offset, sizeof(T));
	return value;
}

template<typename T> void put(std::byte* base, std::size_t offset, const T& value)
{
	std::memcpy(base + offset, &value, sizeof(T));
}

std::string text_of(ue::FName name)
{
	const std::wstring text = ue::names::to_string(name);
	return text == L"None" ? std::string() : core::text::to_utf8(text);
}

std::string path_text(const UObject* object)
{
	return object != nullptr ? core::text::to_utf8(ue::objects::path_of(object)) : std::string();
}

// A soft reference at `offset` as "<package>.<asset>[:<sub path>]"; empty when it names nothing
std::string soft_text(const std::byte* params, std::size_t offset)
{
	const std::string package = text_of(at<ue::FName>(params, offset + 0x8));
	const std::string asset = text_of(at<ue::FName>(params, offset + 0x10));
	const std::string sub = core::text::to_utf8(ue::read_string(at<ue::ArrayHeader>(params, offset + 0x18)));
	return package.empty() ? std::string() : package + "." + asset + (sub.empty() ? std::string() : ":" + sub);
}

// FName texts as two machines may spell them
bool same_name(std::string_view a, std::string_view b) noexcept
{
	return std::ranges::equal(a, b,
		[](char x, char y)
		{
			return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
		});
}

std::wstring path(std::wstring_view prefix, std::wstring_view function)
{
	return std::wstring(prefix) + std::wstring(function);
}

std::wstring_view stance_function(Stance stance)
{
	switch (stance)
	{
		case Stance::choose_skill:
			return L"OnStartChoosingSkill";
		case Stance::choose_item:
			return L"OnStartChoosingItem";
		case Stance::choose_ultimate:
			return L"OnStartChoosingUltimate";
		case Stance::stop_skill:
			return L"OnStopChoosingMagic";
		case Stance::stop_item:
			return L"OnStopChoosingItem";
		case Stance::stop_ultimate:
			return L"OnStopChoosingUltimate";
		case Stance::start_targeting:
			return L"OnStartTargeting";
		case Stance::stop_targeting:
			return L"OnStopTargeting";
		case Stance::count:
			break;
	}
	return {};
}

std::wstring_view defense_function(Move move)
{
	switch (move)
	{
		case Move::parry:
			return L"TryStartParry";
		case Move::dodge:
			return L"TryStartDodge";
		case Move::jump:
			return L"TryStartJump";
		case Move::gradient_parry:
			return L"TryStartGradientParry";
		case Move::count:
			break;
	}
	return {};
}

} // namespace

BattleAdapter::BattleAdapter(GameAdapter& game, Avatars& avatars, const Replicator& replicator, Callbacks callbacks)
	: m_game(game), m_avatars(avatars), m_replicator(replicator), m_callbacks(std::move(callbacks)),
	  m_game_over({ .client_in_game =
						[this]
					{
						return client_in_game();
					},
		  .in_host_game = m_callbacks.in_host_game,
		  .texts = m_callbacks.game_over_texts,
		  .leave = m_callbacks.leave })
{}

BattleAdapter::~BattleAdapter() = default;

bool BattleAdapter::hosting() const noexcept
{
	return m_replicator.role() == Replicator::Role::host;
}

bool BattleAdapter::client_in_game() const noexcept
{
	return m_replicator.role() == Replicator::Role::client && m_replicator.live();
}

bool BattleAdapter::active() const noexcept
{
	return m_battle != nullptr && m_battle->active();
}

void BattleAdapter::add_hooks(const AddHook& add, const AddClassHook& add_class)
{
	const auto on = [this](void (BattleAdapter::*handler)(ue::Call&))
	{
		return [this, handler](ue::Call& call)
		{
			(this->*handler)(call);
		};
	};
	add(path(manager_functions, L"StartBattleNEW"), on(&BattleAdapter::on_start_battle), {});
	add(path(world_enemy_functions, L"StartBattle"), on(&BattleAdapter::on_world_enemy_start), {});
	// A merchant's duel: its start, and its character selector, which offers only this player's own party members
	add(
		path(merchant_functions, L"StartMerchantBattle"),
		[this](ue::Call&)
		{
			m_merchant_battle = true;
		},
		[this](ue::Call&)
		{
			m_merchant_battle = false;
		});
	// A dialogue's battle step and a story game action's battle: on a client the host starts them
	for (const std::wstring& function :
		{ path(dialogue_system_functions, L"ActionStartBattle"), path(trigger_battle_functions, L"ExecuteGameAction") })
	{
		add(
			function,
			[this](ue::Call&)
			{
				m_story_battle = true;
			},
			[this](ue::Call&)
			{
				m_story_battle = false;
			});
	}
	// A client follows the host's retry on the spot: the save its trigger zone's game action made is not loaded
	add(
		path(manager_functions, L"RequestRestartCurrentEncounter"),
		[this](ue::Call&)
		{
			m_restarting = client_in_game() && m_battle != nullptr && m_battle->retry_pending();
		},
		[this](ue::Call&)
		{
			m_restarting = false;
		});
	add(path(executor_functions, L"HasAnyGameActionInExecutionFromTriggerZones"), {},
		[this](ue::Call& call)
		{
			if (bool* running = call.result<bool>(); m_restarting && running != nullptr && *running)
			{
				*running = false;
				core::log::info("battle: the retry restarts on the spot, as the host's does");
			}
		});
	add(
		path(merchant_panel_functions, L"CreateCharacterSelectorWidget"),
		[this](ue::Call&)
		{
			m_choosing_duel = true;
		},
		[this](ue::Call&)
		{
			m_choosing_duel = false;
		});
	add(path(game_instance_functions, L"GetCharacterCollectionLeftToRight"), {}, on(&BattleAdapter::on_duel_choice));
	// The rest point keeps no reference to its menu's widget
	add(path(rest_point_menu_functions, L"Appear"), {},
		[this](ue::Call& call)
		{
			m_rest_point_menu = ue::Weak::from(call.object());
		});
	add(path(manager_functions, L"AddInitativeToAllCharacters"), on(&BattleAdapter::on_next_turn), {});
	add(path(manager_functions, L"StartCharacterTurn"), on(&BattleAdapter::on_turn_start), {});
	add(path(manager_functions, L"StartPlayerTurnChoice"), on(&BattleAdapter::on_player_choice), {});
	add(path(manager_functions, L"RequestActionExecution"), on(&BattleAdapter::on_request_action),
		[this](ue::Call&)
		{
			m_in_request = false;
		});
	add(path(actions_functions, L"SelectAction"), on(&BattleAdapter::on_actions_select), {});
	for (std::uint8_t i = 1; i < static_cast<std::uint8_t>(Stance::count); ++i)
	{
		const auto stance = static_cast<Stance>(i);
		add(path(character_functions, stance_function(stance)), {},
			[this, stance](ue::Call& call)
			{
				on_stance(call, stance);
			});
	}
	add(path(manager_functions, L"OnComboPressed"),
		[this](ue::Call& call)
		{
			on_combo_input(call, true);
		},
		{});
	add(path(manager_functions, L"OnRetryEncounterResponse"), on(&BattleAdapter::on_retry_choice), {});
	add(path(manager_functions, L"OnGameOverScreenClosed"), on(&BattleAdapter::on_game_over_choice), {});
	add(path(manager_functions, L"OnReserveTeamResponse"), on(&BattleAdapter::on_reserve_choice), {});
	add(path(manager_functions, L"TriggerAbandonBattle"), on(&BattleAdapter::on_abandon), {});
	// The screen's sound mix under its reserve team prompt ends only at that prompt's own answer, which a client
	// following the host's choice never gives
	add(path(game_over_screen_functions, L"BP_OnDeactivated"), {},
		[this](ue::Call& call)
		{
			release_game_over_mix(call.object());
			m_game_over.deactivated(call.object());
		});
	add(path(game_over_screen_functions, L"OnConstructTimerEnded"), {},
		[this](ue::Call& call)
		{
			// Its timer starts the mix on a screen the host's choice has already taken down too
			if (!m_reflected.call_bool(call.object(), L"IsActivated").value_or(true))
			{
				release_game_over_mix(call.object());
			}
		});
	m_game_over.add_hooks(add);
	// The reserve team spawns in SpawnBackupTeam when its classes are loaded, else in OnBackupTeamLoaded once they are
	for (const std::wstring_view spawn : { L"SpawnBackupTeam", L"OnBackupTeamLoaded" })
	{
		add(path(manager_functions, spawn), {},
			[this](ue::Call&)
			{
				on_backup_loaded();
			});
	}
	add(path(manager_functions, L"StartFreeAimFromUI"), on(&BattleAdapter::on_free_aim_start), {});
	add(path(manager_functions, L"CancelFreeAimFromUI"),
		[this](ue::Call& call)
		{
			on_cancel_aim(call, true);
		},
		{});
	add(path(character_functions, L"TryCancelFreeAim"),
		[this](ue::Call& call)
		{
			on_cancel_aim(call, false);
		},
		{});
	add(path(shooter_functions, L"OnFreeAimShootAction"), on(&BattleAdapter::on_shoot_input), {});
	add(path(character_functions, L"FreeAimEndTurnInternal"), {}, on(&BattleAdapter::on_free_aim_end));
	for (const std::wstring_view input : look_inputs)
	{
		add(path(character_functions, input), on(&BattleAdapter::on_look_input), {});
	}
	add(path(battle_screen_functions, L"EnableWheel"), on(&BattleAdapter::on_enable_wheel), {});
	add(
		path(projectile_functions, L"TriggerRaycast"),
		[this](ue::Call& call)
		{
			on_raycast(call, false);
		},
		[this](ue::Call& call)
		{
			on_raycast(call, true);
		});
	add(path(projectile_functions, L"OnCollision"), on(&BattleAdapter::on_collision), {});
	add(path(character_functions, L"BeginJumpCounterAttackWindow"), {}, on(&BattleAdapter::on_jump_window));
	add(path(character_functions, L"TryTriggerJumpCounterAttack"), on(&BattleAdapter::on_jump_trigger), {});
	add(path(manager_functions, L"StartBattleEndFlow"), on(&BattleAdapter::on_end_flow), {});
	add(path(manager_functions, L"CleanUpAfterBattle"), {},
		[this](ue::Call&)
		{
			on_cleanup();
		});
	add(path(character_functions, L"PerformActionByAI_Internal"), on(&BattleAdapter::on_ai), {});
	add(path(character_functions, L"ExecuteSkillEvent"), on(&BattleAdapter::on_enemy_skill), {});
	for (const Move move : { Move::parry, Move::dodge, Move::jump, Move::gradient_parry })
	{
		add(
			path(character_functions, defense_function(move)),
			[this, move](ue::Call& call)
			{
				on_defense(call, move, false);
			},
			[this, move](ue::Call& call)
			{
				on_defense(call, move, true);
			});
	}
	add(path(character_functions, L"Try Activate Skill Combo"),
		[this](ue::Call& call)
		{
			on_combo_input(call, false);
		},
		{});
	add(path(timeline_functions, L"OnBattleSequenceActionReached"), on(&BattleAdapter::on_keyframe),
		on(&BattleAdapter::leave_hold_call));
	add(path(timeline_functions, L"TryActivate"), {}, on(&BattleAdapter::on_try_activate));
	// StartSequenceInternal calls it right after the player's Play(), CurrentComboSequence set in it
	add(path(character_functions, L"OnBattleSequenceStarts"), {}, on(&BattleAdapter::on_sequence_start));
	add(path(character_functions, L"OnBattleSequenceFinished"), {}, on(&BattleAdapter::on_sequence_end));
	// Both a finished and a stopped sequence end through it
	add(path(sequence_actor_functions, sequence_end), on(&BattleAdapter::on_sequence_actor_end), {});
	add_class(L"/Script/LevelSequence.LevelSequenceDirector", {}, {}, on(&BattleAdapter::on_director_event),
		on(&BattleAdapter::leave_hold_call));
	// A projectile's hits come from its timeline's events
	add_class(actor_class_path, { L"__EventFunc", L"__FinishedFunc" }, {}, on(&BattleAdapter::on_timeline_event),
		on(&BattleAdapter::leave_hold_call));
	// Hits from the attacker's own flow: every entry into a battle character's code
	add_class(character_class_path, {}, { L"ExecuteUbergraph_" }, on(&BattleAdapter::on_ubergraph),
		on(&BattleAdapter::leave_hold_call));
	add(path(stats_functions, L"ReceiveDamageFromObject"), on(&BattleAdapter::on_receive_damage),
		on(&BattleAdapter::on_received_damage));
	for (const std::wstring_view random : random_functions)
	{
		add(random, on(&BattleAdapter::on_random), {});
	}
	if (core::log::enabled(core::log::Level::trace))
	{
		add_trace_hooks(add_class);
	}
}

void BattleAdapter::add_trace_hooks(const AddClassHook& add_class)
{
	for (const Traced& entry : traced)
	{
		std::vector<std::wstring> functions(entry.functions.begin(), entry.functions.end());
		add_class(
			entry.klass, functions, {},
			[this, functions](ue::Call& call)
			{
				trace_call(call, functions, false);
			},
			[this, functions](ue::Call& call)
			{
				trace_call(call, functions, true);
			});
	}
}

void BattleAdapter::trace_call(const ue::Call& call, std::span<const std::wstring> functions, bool post)
{
	const ue::FName name = ue::objects::name_of(call.function());
	// The class hook matches names by their ending: only these exact ones
	if (!std::ranges::any_of(functions,
			[&](const std::wstring& function)
			{
				return ue::names::equal(name, function);
			}))
	{
		return;
	}
	const std::string function = core::text::to_utf8(ue::names::to_string(name));
	if (!post)
	{
		core::log::trace("battle: {} {}({})", who(call.object()), function, call.describe(false));
		return;
	}
	const std::string outputs = call.describe(true);
	if (!outputs.empty() || call.skipped())
	{
		core::log::trace("battle: {} {} done{}{}", who(call.object()), function,
			outputs.empty() ? std::string() : ": " + outputs, call.skipped() ? " (skipped by the mod)" : "");
	}
}

std::string BattleAdapter::who(UObject* object)
{
	if (object == nullptr)
	{
		return "nothing";
	}
	if (is_a(object, character_class))
	{
		if (const auto id = id_of(object))
		{
			return m_battle != nullptr ? m_battle->name_of(*id) : to_string(*id);
		}
	}
	const std::string name = core::text::to_utf8(ue::names::to_string(ue::objects::name_of(object)));
	UObject* outer = ue::objects::outer_of(object);
	if (outer != nullptr && is_a(outer, character_class))
	{
		return who(outer) + "." + name;
	}
	return name;
}

// --- The game's objects ---

UObject* BattleAdapter::actions_manager()
{
	UObject* controller = ue::objects::outer_of(manager());
	ue::Frame* component = m_reflected.frame(controller, L"GetComponentByClass");
	const auto* klass = ue::reflection::find_class(actions_class);
	if (component == nullptr || klass == nullptr)
	{
		return nullptr;
	}
	component->set<UObject*>(L"ComponentClass", reinterpret_cast<UObject*>(const_cast<ue::UClass*>(klass)));
	return component->invoke(controller) ? component->get<UObject*>(L"ReturnValue").value_or(nullptr) : nullptr;
}

UObject* BattleAdapter::manager()
{
	if (UObject* found = m_manager.get())
	{
		return found;
	}
	UObject* controller = m_game.player_controller();
	ue::Frame* component = m_reflected.frame(controller, L"GetComponentByClass");
	const auto* klass = ue::reflection::find_class(manager_class);
	if (component == nullptr || klass == nullptr)
	{
		return nullptr;
	}
	component->set<UObject*>(L"ComponentClass", reinterpret_cast<UObject*>(const_cast<ue::UClass*>(klass)));
	if (!component->invoke(controller))
	{
		return nullptr;
	}
	UObject* found = component->get<UObject*>(L"ReturnValue").value_or(nullptr);
	m_manager = ue::Weak::from(found);
	return found;
}

bool BattleAdapter::can_start_battle()
{
	UObject* controller = m_game.world_controller();
	return controller != nullptr && access::call_bool(controller, L"CanStartBattle").value_or(false);
}

std::vector<UObject*> BattleAdapter::characters()
{
	UObject* battle = manager();
	std::vector<UObject*> out = m_reflected.objects_field(battle, L"PlayerCharacters");
	const auto enemies = m_reflected.objects_field(battle, L"Enemies");
	out.insert(out.end(), enemies.begin(), enemies.end());
	return out;
}

std::optional<NetId> BattleAdapter::id_of(UObject* character)
{
	if (character == nullptr)
	{
		return std::nullopt;
	}
	if (m_reflected.read_bool(character, L"Enemy?").value_or(false))
	{
		return enemy_id(m_reflected.read<std::int32_t>(character, L"BattleSpotIndex").value_or(-1));
	}
	UObject* stats = m_reflected.object_field(character, L"AC_jRPG_CharacterStats");
	const auto name = stats != nullptr ? m_reflected.read<ue::FName>(stats, L"CharacterHardcodedName") : std::nullopt;
	if (!name)
	{
		return std::nullopt;
	}
	return character_id(ue::names::to_string(*name));
}

BattleState BattleAdapter::state()
{
	BattleState battle_state;
	std::vector<CharacterState>& out = battle_state.characters;
	std::vector<UObject*> all = characters();
	for (const std::wstring_view list : { L"DeadPlayerCharacters", L"DeadEnemies" })
	{
		const auto dead = m_reflected.objects_field(manager(), list);
		all.insert(all.end(), dead.begin(), dead.end());
	}
	for (UObject* character : all)
	{
		const auto id = id_of(character);
		if (!id || std::ranges::contains(out, *id, &CharacterState::id))
		{
			continue;
		}
		CharacterState state;
		state.id = *id;
		state.dead = !is_alive(character);
		// A dead enemy is its death alone: none comes back, so what it held when it died plays no part
		if (state.dead && id->kind == Kind::enemy)
		{
			out.push_back(std::move(state));
			continue;
		}
		UObject* stats = m_reflected.object_field(character, L"AC_jRPG_CharacterStats");
		state.hp = m_reflected.read<double>(stats, L"CurrentHP").value_or(0);
		state.ap = m_reflected.read<double>(stats, L"CurrentAP").value_or(0);
		state.shields = m_reflected.read<std::int32_t>(stats, L"CurrentShieldPoints").value_or(0);
		state.break_bar = m_reflected.read<std::int64_t>(stats, L"StunBreakBarCurrent").value_or(0);
		UObject* buffs = m_reflected.object_field(stats, L"BattleBuffComponent");
		for (UObject* wrapper : m_reflected.objects_field(buffs, L"ActiveBattleBuffs"))
		{
			UObject* buff = m_reflected.object_field(wrapper, L"BattleBuffInstance");
			if (buff == nullptr)
			{
				continue;
			}
			const auto* klass = reinterpret_cast<const UObject*>(ue::objects::class_of(buff));
			state.buffs.push_back({ core::text::to_utf8(ue::objects::path_of(klass)), source_of(buff),
				m_reflected.read<std::int32_t>(buff, L"TurnDuration").value_or(0),
				m_reflected.read<std::int32_t>(buff, L"StackCount").value_or(0) });
		}
		if (id->kind == Kind::character)
		{
			state.mechanic = mechanic_of(character);
		}
		out.push_back(std::move(state));
	}
	UObject* gauge = m_reflected.object_field(manager(), L"GradientGaugeSystem");
	battle_state.gradient_charges = m_reflected.read<std::int32_t>(gauge, L"AvailableCharges").value_or(0);
	battle_state.gradient_progress = m_reflected.read<double>(gauge, L"CurrentProgress").value_or(0);
	return battle_state;
}

NetId BattleAdapter::source_of(UObject* buff)
{
	ue::Frame* instigator = m_reflected.frame(buff, L"GetInstigatorObject");
	UObject* object = instigator != nullptr && instigator->invoke(buff)
						  ? instigator->get<UObject*>(L"ReturnValue").value_or(nullptr)
						  : nullptr;
	// A stats component, or the battle character itself
	for (int depth = 0; depth < 2 && object != nullptr; ++depth, object = ue::objects::outer_of(object))
	{
		if (is_a(object, character_class))
		{
			return id_of(object).value_or(NetId{});
		}
	}
	return {};
}

std::vector<CharacterState::Value> BattleAdapter::mechanic_of(UObject* hero)
{
	const std::vector<UObject*> components = components_of(hero);
	std::vector<CharacterState::Value> out;
	const auto add = [&](std::string name, std::optional<std::int64_t> value)
	{
		if (value)
		{
			out.push_back({ std::move(name), *value });
		}
	};
	if (UObject* charge = component_of(components, charge_component))
	{
		add("ChargeCount", m_reflected.read<std::int32_t>(charge, L"ChargeCount"));
	}
	if (UObject* stains = component_of(components, stain_component))
	{
		if (const ue::reflection::Property* queue = m_reflected.field(stains, L"StainQueue"))
		{
			// Empty slots only pad the queue's end until it first fills: the stains alone decide what comes next
			const auto header = at<ue::ArrayHeader>(reinterpret_cast<const std::byte*>(stains), queue->offset);
			std::int32_t count = 0;
			for (std::int32_t i = 0; header.data != nullptr && i < header.num; ++i)
			{
				if (const std::uint8_t type = static_cast<const std::uint8_t*>(header.data)[i]; type != no_stain)
				{
					add(std::format("StainQueue[{}]", count++), type);
				}
			}
		}
	}
	if (UObject* stance = component_of(components, stance_component))
	{
		add("CurrentStance", m_reflected.read<std::uint8_t>(stance, L"CurrentStance"));
	}
	if (UObject* masks = component_of(components, masks_component))
	{
		add("CurrentMask", m_reflected.read<std::uint8_t>(masks, L"CurrentMask"));
		add("CurrentMeter", m_reflected.read<std::int32_t>(masks, L"CurrentMeter"));
	}
	if (UObject* foretell = component_of(components, foretell_component))
	{
		if (ue::Frame* count = m_reflected.frame(foretell, L"GetChargeCount"))
		{
			for (const auto& [type, name] : foretell_charges)
			{
				count->set<std::uint8_t>(L"ChargeType", type);
				if (count->invoke(foretell))
				{
					add(std::format("Charges[{}]", name), count->get<std::int32_t>(L"ReturnValue").value_or(0));
				}
			}
		}
		add("TwilightEnabled", m_reflected.read_bool(foretell, L"TwilightEnabled")
								   .transform(
									   [](bool on)
									   {
										   return std::int64_t{ on };
									   }));
		add("CurrentTwilightDuration", m_reflected.read<std::int32_t>(foretell, L"CurrentTwilightDuration"));
	}
	if (UObject* perfection = component_of(components, perfection_component))
	{
		add("Perfection", m_reflected.read<std::int32_t>(perfection, L"Perfection"));
		add("CurrentRank", m_reflected.read<std::uint8_t>(perfection, L"CurrentRank"));
	}
	return out;
}

// --- The repair at the barrier ---

void BattleAdapter::repair(const BattleState& host)
{
	const auto call = [&](UObject* object, std::wstring_view function, const auto& fill)
	{
		ue::Frame* frame = m_reflected.frame(object, function);
		if (object == nullptr || frame == nullptr)
		{
			return;
		}
		core::log::trace("battle: the repair calls {} {}", who(object), core::text::to_utf8(function));
		fill(*frame);
		if (const auto called = frame->invoke(object); !called)
		{
			warn_once(called.error());
		}
	};
	// Deaths first: their listeners change other characters, whose fields are written after them
	const BattleState before = state();
	for (const CharacterState& want : host.characters)
	{
		const auto have = std::ranges::find(before.characters, want.id, &CharacterState::id);
		UObject* character = any_character_of(want.id);
		if (have == before.characters.end() || have->dead == want.dead || character == nullptr)
		{
			continue;
		}
		UObject* stats = m_reflected.object_field(character, L"AC_jRPG_CharacterStats");
		if (have->dead)
		{
			call(stats, L"Resurrect",
				[&](ue::Frame& frame)
				{
					frame.set<double>(L"HP Amount", want.hp).set<UObject*>(L"SourceCharacter", stats);
				});
		}
		else if (want.id.kind == Kind::enemy && has_own_last_stand(character))
		{
			core::log::info("battle: the repair leaves {} alive: its last stand would play here alone", who(character));
		}
		else
		{
			call(stats, L"SetDead", [](ue::Frame&) {});
		}
	}
	const BattleState mine = state();
	for (const CharacterState& want : host.characters)
	{
		const auto have = std::ranges::find(mine.characters, want.id, &CharacterState::id);
		UObject* character = any_character_of(want.id);
		if (have == mine.characters.end() || *have == want || have->dead != want.dead || character == nullptr)
		{
			continue;
		}
		UObject* stats = m_reflected.object_field(character, L"AC_jRPG_CharacterStats");
		if (have->hp != want.hp)
		{
			call(stats, L"SetHP",
				[&](ue::Frame& frame)
				{
					frame.set<double>(L"HP Value", want.hp);
				});
		}
		if (have->ap != want.ap)
		{
			call(stats, L"SetAP",
				[&](ue::Frame& frame)
				{
					frame.set<std::int32_t>(L"NewAP", static_cast<std::int32_t>(want.ap))
						.set<std::uint8_t>(L"ChangeReason", ap_debug);
				});
		}
		if (have->shields != want.shields)
		{
			call(stats, L"SetCurrentShieldPoints",
				[&](ue::Frame& frame)
				{
					frame.set<std::int32_t>(L"NewValue", want.shields).set_string(L"DebugReason", repair_reason);
				});
		}
		if (have->break_bar != want.break_bar)
		{
			call(stats, L"SetCurrentBreakBarDamage",
				[&](ue::Frame& frame)
				{
					frame.set<std::int64_t>(L"NewValue", want.break_bar)
						.set<UObject*>(L"SourceCharacter", nullptr)
						.set_string(L"Reason", repair_reason);
				});
		}
		repair_buffs(stats, *have, want);
		repair_mechanic(character, *have, want);
	}
	if (host.gradient_charges != mine.gradient_charges || host.gradient_progress != mine.gradient_progress)
	{
		call(m_reflected.object_field(manager(), L"GradientGaugeSystem"), L"SetCurrentGradientGauge",
			[&](ue::Frame& frame)
			{
				frame.set<std::int32_t>(L"NewCharges", static_cast<std::int32_t>(host.gradient_charges))
					.set<double>(L"NewProgress", host.gradient_progress)
					.set_string(L"Reason", repair_reason);
			});
	}
}

void BattleAdapter::repair_buffs(UObject* stats, const CharacterState& have, const CharacterState& want)
{
	if (have.buffs == want.buffs)
	{
		return;
	}
	UObject* component = m_reflected.object_field(stats, L"BattleBuffComponent");
	const auto same = [](const CharacterState::Buff& a, const CharacterState::Buff& b)
	{
		return a.name == b.name && a.source == b.source;
	};
	const auto instance_of = [&](const CharacterState::Buff& buff) -> UObject*
	{
		for (UObject* wrapper : m_reflected.objects_field(component, L"ActiveBattleBuffs"))
		{
			UObject* instance = m_reflected.object_field(wrapper, L"BattleBuffInstance");
			const auto* klass = reinterpret_cast<const UObject*>(ue::objects::class_of(instance));
			if (instance != nullptr && core::text::to_utf8(ue::objects::path_of(klass)) == buff.name
				&& source_of(instance) == buff.source)
			{
				return instance;
			}
		}
		return nullptr;
	};
	const auto set_count = [&](UObject* instance, const CharacterState::Buff& buff)
	{
		if (ue::Frame* turns = m_reflected.frame(instance, L"SetTurnDuration"))
		{
			turns->set<std::int32_t>(L"TurnDuration", buff.turns);
			(void)turns->invoke(instance);
		}
		if (ue::Frame* stacks = m_reflected.frame(instance, L"ChangeStackCount"))
		{
			stacks->set<std::int32_t>(L"StackCount", buff.stacks);
			(void)stacks->invoke(instance);
		}
	};
	for (const CharacterState::Buff& buff : have.buffs)
	{
		const auto wanted = std::ranges::find_if(want.buffs,
			[&](const CharacterState::Buff& other)
			{
				return same(buff, other);
			});
		if (wanted != want.buffs.end() && *wanted == buff)
		{
			continue;
		}
		UObject* instance = instance_of(buff);
		if (instance == nullptr)
		{
			continue;
		}
		if (wanted == want.buffs.end())
		{
			if (ue::Frame* remove = m_reflected.frame(component, L"RemoveBuffInstance"))
			{
				remove->set<UObject*>(L"BuffInstance", instance);
				(void)remove->invoke(component);
			}
		}
		else
		{
			set_count(instance, *wanted);
		}
	}
	for (const CharacterState::Buff& buff : want.buffs)
	{
		if (std::ranges::any_of(have.buffs,
				[&](const CharacterState::Buff& other)
				{
					return same(buff, other);
				}))
		{
			continue;
		}
		ue::UClass* klass = load_class(buff.name);
		ue::Frame* spawn = m_reflected.static_frame(statics_library, L"SpawnObject");
		ue::Frame* activate = m_reflected.frame(component, L"ActivateBuff");
		if (klass == nullptr || spawn == nullptr || activate == nullptr)
		{
			core::log::warn("battle: cannot add the buff {} here", buff.name);
			continue;
		}
		spawn->set<UObject*>(L"ObjectClass", reinterpret_cast<UObject*>(klass)).set<UObject*>(L"Outer", stats);
		UObject* instance = spawn->invoke_static() ? spawn->get<UObject*>(L"ReturnValue").value_or(nullptr) : nullptr;
		if (instance == nullptr)
		{
			continue;
		}
		set_count(instance, buff);
		UObject* source = m_reflected.object_field(any_character_of(buff.source), L"AC_jRPG_CharacterStats");
		if (ue::Frame* instigator = m_reflected.frame(instance, L"SetInstigatorObject");
			instigator != nullptr && source)
		{
			instigator->set<UObject*>(L"Instigator", source);
			(void)instigator->invoke(instance);
		}
		activate->set<UObject*>(L"BuffInstance", instance).set<UObject*>(L"SourceCharacter", source);
		if (const auto called = activate->invoke(component); !called)
		{
			warn_once(called.error());
		}
	}
}

void BattleAdapter::repair_mechanic(UObject* hero, const CharacterState& have, const CharacterState& want)
{
	if (have.mechanic == want.mechanic)
	{
		return;
	}
	const std::vector<UObject*> components = components_of(hero);
	const auto value = [](const CharacterState& state, std::string_view name) -> std::optional<std::int64_t>
	{
		const auto found = std::ranges::find(state.mechanic, name, &CharacterState::Value::name);
		return found != state.mechanic.end() ? std::optional(found->value) : std::nullopt;
	};
	const auto changed = [&](std::string_view name)
	{
		return value(have, name) != value(want, name);
	};
	const auto wanted = [&](std::string_view name)
	{
		return value(want, name).value_or(0);
	};
	const auto call = [&](UObject* object, std::wstring_view function, const auto& fill)
	{
		ue::Frame* frame = m_reflected.frame(object, function);
		if (object == nullptr || frame == nullptr)
		{
			return;
		}
		core::log::trace("battle: the repair calls {} {}", who(object), core::text::to_utf8(function));
		fill(*frame);
		if (const auto called = frame->invoke(object); !called)
		{
			warn_once(called.error());
		}
	};
	if (changed("ChargeCount"))
	{
		call(component_of(components, charge_component), L"ChangeCharge",
			[&](ue::Frame& frame)
			{
				frame.set<std::int32_t>(L"Delta",
					static_cast<std::int32_t>(wanted("ChargeCount") - value(have, "ChargeCount").value_or(0)));
			});
	}
	const auto stains = [](const CharacterState& state)
	{
		std::vector<std::int64_t> out;
		for (const CharacterState::Value& entry : state.mechanic)
		{
			if (entry.name.starts_with("StainQueue["))
			{
				out.push_back(entry.value);
			}
		}
		return out;
	};
	if (stains(have) != stains(want))
	{
		UObject* holder = component_of(components, stain_component);
		call(holder, L"ConsumeAllStains",
			[&](ue::Frame& frame)
			{
				frame.set<std::uint8_t>(L"Reason", stain_debug);
			});
		// InsertStain puts a dark stain after the dark ones and any other in front of the others: the dark ones are
		// created in the queue's order, the others from its end
		const std::vector<std::int64_t> queue = stains(want);
		std::vector<std::int64_t> order;
		std::ranges::copy_if(queue, std::back_inserter(order),
			[](std::int64_t type)
			{
				return type == dark_stain;
			});
		std::ranges::copy_if(queue | std::views::reverse, std::back_inserter(order),
			[](std::int64_t type)
			{
				return type != dark_stain;
			});
		for (const std::int64_t type : order)
		{
			call(holder, L"CreateStainByType",
				[&](ue::Frame& frame)
				{
					frame.set<std::uint8_t>(L"StainType", static_cast<std::uint8_t>(type))
						.set<bool>(L"PlayAnim", false)
						.set<std::uint8_t>(L"Reason", stain_debug);
				});
		}
	}
	if (changed("CurrentStance"))
	{
		call(component_of(components, stance_component), L"SwitchStance",
			[&](ue::Frame& frame)
			{
				frame.set<std::uint8_t>(L"Stance", static_cast<std::uint8_t>(wanted("CurrentStance")))
					.set<bool>(L"ResetToNoStanceIfSameStance", false)
					.set<bool>(L"ShouldPlayVFX", false);
			});
	}
	UObject* masks = component_of(components, masks_component);
	if (changed("CurrentMask"))
	{
		call(masks, L"OverrideCurrentMask",
			[&](ue::Frame& frame)
			{
				frame.set<std::uint8_t>(L"NewMask", static_cast<std::uint8_t>(wanted("CurrentMask")));
			});
	}
	if (changed("CurrentMeter"))
	{
		call(masks, L"OverrideCurrentMeter",
			[&](ue::Frame& frame)
			{
				frame.set<std::int32_t>(L"NewValue", static_cast<std::int32_t>(wanted("CurrentMeter")));
			});
	}
	UObject* foretell = component_of(components, foretell_component);
	for (const auto& [type, name] : foretell_charges)
	{
		const std::string field = std::format("Charges[{}]", name);
		if (changed(field))
		{
			call(foretell, L"SetChargeCountInternal",
				[&](ue::Frame& frame)
				{
					frame.set<std::uint8_t>(L"ChargeType", type)
						.set<std::int32_t>(L"ChargeCount", static_cast<std::int32_t>(wanted(field)))
						.set<std::uint8_t>(L"Reason", context_debug);
				});
		}
	}
	if (foretell != nullptr && changed("TwilightEnabled"))
	{
		m_reflected.write_bool(foretell, L"TwilightEnabled", wanted("TwilightEnabled") != 0);
	}
	if (foretell != nullptr && changed("CurrentTwilightDuration"))
	{
		m_reflected.write<std::int32_t>(
			foretell, L"CurrentTwilightDuration", static_cast<std::int32_t>(wanted("CurrentTwilightDuration")));
	}
	UObject* perfection = component_of(components, perfection_component);
	if (changed("CurrentRank"))
	{
		call(perfection, L"SetSpecificRank",
			[&](ue::Frame& frame)
			{
				frame.set<std::uint8_t>(L"Rank", static_cast<std::uint8_t>(wanted("CurrentRank")))
					.set<std::uint8_t>(L"Reason", perfection_debug);
			});
	}
	if (changed("Perfection") || changed("CurrentRank"))
	{
		call(perfection, L"Set Perfection Clamped",
			[&](ue::Frame& frame)
			{
				frame.set<std::int32_t>(L"NewPerfection", static_cast<std::int32_t>(wanted("Perfection")))
					.set<std::uint8_t>(L"UpdatePerfectionType", perfection_simple_update)
					.set<std::uint8_t>(L"PerfectionChangeReason", perfection_debug);
			});
	}
}

ue::UClass* BattleAdapter::load_class(const std::string& path)
{
	const std::wstring wide = core::text::to_wide(path);
	if (ue::UClass* loaded = ue::reflection::find_class(wide))
	{
		return loaded;
	}
	ue::UClass* loaded = m_reflected.load_class(wide);
	if (loaded != nullptr)
	{
		core::log::info("battle: loaded {} for a repair", path);
	}
	return loaded;
}

void BattleAdapter::take_hp_here()
{
	for (UObject* hero : m_reflected.objects_field(manager(), L"PlayerCharacters"))
	{
		UObject* stats = m_reflected.object_field(hero, L"AC_jRPG_CharacterStats");
		ue::Frame* set = m_reflected.frame(stats, L"SetHP");
		if (!is_alive(hero) || set == nullptr)
		{
			continue;
		}
		const double hp = m_reflected.read<double>(stats, L"CurrentHP").value_or(0);
		set->set<double>(L"HP Value", std::max(1.0, hp - 10));
		(void)set->invoke(stats);
		core::log::info("battle: took 10 HP off {} here only", to_string(id_of(hero).value_or(NetId{})));
		return;
	}
}

UObject* BattleAdapter::character_of(NetId id)
{
	for (UObject* character : characters())
	{
		if (id_of(character) == id)
		{
			return character;
		}
	}
	return nullptr;
}

UObject* BattleAdapter::aiming(NetId hero)
{
	if (m_aimer.first != hero || m_aimer.second.get() == nullptr)
	{
		m_aimer = { hero, ue::Weak::from(character_of(hero)) };
	}
	UObject* actor = m_aimer.second.get();
	UObject* shooter = m_reflected.object_field(actor, L"BP_FreeAimShooterBattleComponent");
	return shooter != nullptr && m_reflected.read_bool(shooter, L"IsAiming").value_or(false) ? actor : nullptr;
}

UObject* BattleAdapter::any_character_of(NetId id)
{
	if (UObject* found = character_of(id))
	{
		return found;
	}
	for (const std::wstring_view list : { L"DeadPlayerCharacters", L"DeadEnemies" })
	{
		for (UObject* character : m_reflected.objects_field(manager(), list))
		{
			if (id_of(character) == id)
			{
				return character;
			}
		}
	}
	return nullptr;
}

bool BattleAdapter::has_own_last_stand(UObject* enemy)
{
	const UObject* last_stand = ue::reflection::find_function(ue::objects::class_of(enemy), L"TryPerformLastStand");
	return last_stand != nullptr
		   && ue::objects::outer_of(last_stand)
				  != reinterpret_cast<const UObject*>(ue::reflection::find_class(character_class_path));
}

std::vector<UObject*> BattleAdapter::components_of(UObject* actor)
{
	ue::Frame* list = m_reflected.frame(actor, L"K2_GetComponentsByClass");
	const auto* klass = ue::reflection::find_class(component_class_path);
	if (list == nullptr || klass == nullptr)
	{
		return {};
	}
	list->set<UObject*>(L"ComponentClass", reinterpret_cast<UObject*>(const_cast<ue::UClass*>(klass)));
	if (!list->invoke(actor))
	{
		return {};
	}
	const auto bytes = list->get_raw(L"ReturnValue");
	return bytes && bytes->size() == sizeof(ue::ArrayHeader) ? objects_of(at<ue::ArrayHeader>(bytes->data(), 0))
															 : std::vector<UObject*>{};
}

UObject* BattleAdapter::component_of(std::span<UObject* const> components, std::wstring_view class_name)
{
	const auto found = std::ranges::find_if(components,
		[&](UObject* component)
		{
			return is_a(component, class_name);
		});
	return found != components.end() ? *found : nullptr;
}

UObject* BattleAdapter::bound_attacker(UObject* actor)
{
	const auto* klass = reinterpret_cast<const ue::UStruct*>(ue::objects::class_of(actor));
	const std::uint64_t key = ue::Weak::from(reinterpret_cast<UObject*>(const_cast<ue::UStruct*>(klass))).pack();
	auto it = m_delegates.find(key);
	if (it == m_delegates.end())
	{
		it = m_delegates.emplace(key, ue::reflection::properties_of_class(klass, L"MulticastInlineDelegateProperty"))
				 .first;
	}
	for (const ue::reflection::Property& delegate : it->second)
	{
		for (UObject* bound : ue::reflection::bound_objects(actor, delegate))
		{
			if (is_a(bound, character_class) && is_ai(bound))
			{
				return bound;
			}
		}
	}
	return nullptr;
}

std::vector<NetId> BattleAdapter::touched_by(UObject* attacker)
{
	std::vector<NetId> touched;
	if (ue::Frame* acquired = m_reflected.frame(attacker, L"GetAcquiredTargets");
		acquired != nullptr && acquired->invoke(attacker))
	{
		if (const auto bytes = acquired->get_raw(L"Characters"); bytes && bytes->size() == sizeof(ue::ArrayHeader))
		{
			for (UObject* target : objects_of(at<ue::ArrayHeader>(bytes->data(), 0)))
			{
				const auto target_id = id_of(target);
				if (target_id && target_id->kind == Kind::character)
				{
					touched.push_back(*target_id);
				}
			}
		}
	}
	if (touched.empty())
	{
		for (UObject* hero : m_reflected.objects_field(manager(), L"PlayerCharacters"))
		{
			const auto hero_id = id_of(hero);
			if (hero_id && is_alive(hero))
			{
				touched.push_back(*hero_id);
			}
		}
	}
	return touched;
}

bool BattleAdapter::is_ai(UObject* character)
{
	return m_reflected.read_bool(character, L"Enemy?").value_or(false)
		   || m_reflected.read_bool(character, L"ControlledByBattleAI?").value_or(false);
}

bool BattleAdapter::is_alive(UObject* character)
{
	return !m_reflected.read_bool(character, L"Dead?").value_or(true);
}

WorldEnemy BattleAdapter::world_enemy_of(UObject* enemy)
{
	WorldEnemy out;
	if (ue::objects::was_loaded(enemy))
	{
		out.placed = placed_id(ue::objects::path_of(enemy));
	}
	if (ue::Frame* id = m_reflected.frame(enemy, L"GetGlobalObjectIDWithGroup"); id != nullptr && id->invoke(enemy))
	{
		out.global_id = text_of(id->get<ue::FName>(L"ObjectID").value_or(ue::FName{}));
	}
	return out;
}

UObject* BattleAdapter::find_world_enemy(const WorldEnemy& enemy)
{
	if (enemy.placed.kind == Kind::placed && m_callbacks.placed)
	{
		if (UObject* found = m_callbacks.placed(enemy.placed))
		{
			return found;
		}
	}
	if (enemy.global_id.empty())
	{
		return nullptr;
	}
	// The class test once per class: most of the objects walked share a few classes
	std::unordered_map<const ue::UClass*, bool> enemy_classes;
	UObject* found = nullptr;
	ue::objects::for_each(
		[&](UObject* object, std::int32_t)
		{
			if (found != nullptr)
			{
				return;
			}
			const auto [known, added] = enemy_classes.try_emplace(ue::objects::class_of(object), false);
			if (added)
			{
				known->second = is_a(object, world_enemy_class);
			}
			if (known->second && !ue::objects::is_garbage(object)
				&& same_name(world_enemy_of(object).global_id, enemy.global_id))
			{
				found = object;
			}
		});
	return found;
}

std::optional<double> BattleAdapter::game_time()
{
	ue::Frame* time = m_reflected.static_frame(system_library, L"GetGameTimeInSeconds");
	if (time == nullptr)
	{
		return std::nullopt;
	}
	time->set<UObject*>(L"WorldContextObject", m_game.game_instance());
	if (!time->invoke_static())
	{
		return std::nullopt;
	}
	return time->get<double>(L"ReturnValue").value_or(0.0);
}

UObject* BattleAdapter::sequence_player(UObject* timeline)
{
	UObject* sequence = m_reflected.object_field(timeline, L"CurrentBattleSequence");
	UObject* actor = m_reflected.object_field(sequence, L"LevelSequenceActor");
	return m_reflected.object_field(actor, L"SequencePlayer");
}

UObject* BattleAdapter::character_sequence_player(UObject* character)
{
	UObject* sequence = m_reflected.object_field(character, L"CurrentComboSequence");
	UObject* actor = m_reflected.object_field(sequence, L"LevelSequenceActor");
	return m_reflected.object_field(actor, L"SequencePlayer");
}

// --- Starting a battle ---

BattleParams BattleAdapter::read_params(const std::byte* params)
{
	BattleParams out;
	if (const auto* table = at<UObject*>(params, encounter_row); table != nullptr)
	{
		out.encounter_table = core::text::to_utf8(ue::objects::path_of(table));
	}
	out.encounter_row = text_of(at<ue::FName>(params, encounter_row + 8));
	if (UObject* enemy = m_engaging.get())
	{
		out.enemy = world_enemy_of(enemy);
	}
	out.enemy.global_id = text_of(at<ue::FName>(params, enemy_global_id));
	out.engagement = at<std::uint8_t>(params, engagement_type);

	out.battle_map = soft_text(params, battle_map_soft);
	if (out.battle_map.empty())
	{
		if (const auto* actor = at<UObject*>(params, battle_map_actor); actor != nullptr)
		{
			out.battle_map = core::text::to_utf8(ue::objects::path_of(actor));
		}
	}
	for (const UObject* layer : objects_of(at<ue::ArrayHeader>(params, data_layers)))
	{
		out.data_layers.push_back(core::text::to_utf8(ue::objects::path_of(layer)));
	}
	out.flags = (at<bool>(params, camera_intro) ? BattleParams::camera_intro : 0)
				| (at<bool>(params, flee_impossible) ? BattleParams::flee_impossible : 0)
				| (at<bool>(params, back_to_exploration) ? BattleParams::back_to_exploration_on_lost : 0)
				| (at<bool>(params, allow_reserve_team) ? BattleParams::allow_reserve_team : 0)
				| (at<bool>(params, music_resume) ? BattleParams::resume_music : 0);
	out.level_offset = at<std::int32_t>(params, level_offset);
	out.transition = at<std::uint8_t>(params, transition_type);
	out.exit_transition = at<std::uint8_t>(params, exit_transition_type);
	out.exit_fade_in = at<double>(params, exit_fade_in);
	out.music = soft_text(params, music_soft);
	out.ambience_start = path_text(at<UObject*>(params, ambience_start));
	out.ambience_end = path_text(at<UObject*>(params, ambience_end));
	out.post_battle = path_text(at<UObject*>(params, post_battle));
	const auto party = at<ue::ArrayHeader>(params, override_party);
	for (std::int32_t i = 0; party.data != nullptr && i < party.num; ++i)
	{
		const auto* slot = static_cast<const std::byte*>(party.data) + static_cast<std::size_t>(i) * party_slot_size;
		out.party.push_back({ text_of(at<ue::FName>(slot, 0)), at<std::uint8_t>(slot, party_slot_formation) });
	}
	out.rewards.experience = at<double>(params, rewards_experience);
	out.rewards.gold = at<double>(params, rewards_gold);
	out.rewards.progress_luminas = at<bool>(params, rewards_progress_luminas);
	out.rewards.override_loot = at<bool>(params, rewards_override_loot);
	if (const auto loot = loot_map(); loot)
	{
		for (const auto& [item, count] : loot->map.pairs(params + loot->rewards_offset))
		{
			out.rewards.loot.emplace_back(text_of(item), *static_cast<const std::int32_t*>(count));
		}
	}
	return out;
}

BattleParams BattleAdapter::enemy_params(UObject* enemy, std::uint8_t engagement)
{
	BattleParams out;
	out.enemy = world_enemy_of(enemy);
	out.engagement = engagement;
	// FBattleStartParams' defaults, which StartBattle's own struct starts from
	out.transition = 1;
	out.flags = BattleParams::allow_reserve_team;

	const auto* base = reinterpret_cast<const std::byte*>(enemy);
	if (const ue::reflection::Property* encounter = m_reflected.field(enemy, L"SelectedEncounter"))
	{
		out.encounter_table = path_text(at<UObject*>(base, encounter->offset));
		out.encounter_row = text_of(at<ue::FName>(base, encounter->offset + 8));
	}
	if (const ue::reflection::Property* map = m_reflected.field(enemy, L"BattleMap_BP"))
	{
		out.battle_map = soft_text(base, map->offset);
	}
	for (const UObject* layer : m_reflected.objects_field(enemy, L"BattleMapDataLayers"))
	{
		out.data_layers.push_back(path_text(layer));
	}
	out.post_battle = path_text(m_reflected.object_field(enemy, L"GameActionPostBattle"));
	// The two structs as the start's own: S_MusicParameters and S_RangedAmbienceParameters
	if (const ue::reflection::Property* music = m_reflected.field(enemy, L"BattleMusicParameters"))
	{
		out.music = soft_text(base, music->offset);
		if (at<bool>(base, music->offset + (music_resume - music_soft)))
		{
			out.flags |= BattleParams::resume_music;
		}
	}
	if (const ue::reflection::Property* ambience = m_reflected.field(enemy, L"BattleAmbienceParameters"))
	{
		out.ambience_start = path_text(at<UObject*>(base, ambience->offset));
		out.ambience_end = path_text(at<UObject*>(base, ambience->offset + (ambience_end - ambience_start)));
	}
	const auto flag = [&](std::wstring_view name, std::uint8_t bit)
	{
		if (m_reflected.read_bool(enemy, name).value_or(false))
		{
			out.flags |= bit;
		}
	};
	flag(L"PlayBattleCameraIntro?", BattleParams::camera_intro);
	flag(L"FleeImpossible", BattleParams::flee_impossible);
	flag(L"Back to Exploration on Lost", BattleParams::back_to_exploration_on_lost);
	out.level_offset = m_reflected.read<std::int32_t>(enemy, L"EncounterLevelOffset").value_or(0);
	return out;
}

UObject* BattleAdapter::asset(const std::string& path)
{
	if (path.empty())
	{
		return nullptr;
	}
	const std::wstring wide = core::text::to_wide(path);
	if (UObject* found = ue::objects::find_object(wide))
	{
		return found;
	}
	const auto dot = wide.find(L'.');
	if (dot == std::wstring::npos)
	{
		return nullptr;
	}
	const auto loaded = ue::build_check::load_blocking(
		std::wstring_view(wide).substr(0, dot), std::wstring_view(wide).substr(dot + 1), false);
	if (!loaded)
	{
		warn_once(std::format("cannot load {}: {}", path, loaded.error()));
		return nullptr;
	}
	if (*loaded != nullptr)
	{
		core::log::info("battle: loaded {} for a battle's start", path);
	}
	return *loaded;
}

std::optional<BattleAdapter::LootMap> BattleAdapter::loot_map()
{
	if (m_loot_map)
	{
		return m_loot_map;
	}
	const ue::reflection::Property* params = m_reflected.field(manager(), L"CurrentBattleStartParams");
	const ue::reflection::Property rewards
		= params != nullptr
			  ? ue::reflection::find_property_prefix(ue::reflection::struct_of(*params), L"BattleRewardParameters")
			  : ue::reflection::Property{};
	const ue::reflection::Property loot
		= rewards ? ue::reflection::find_property_prefix(ue::reflection::struct_of(rewards), L"AdditionalLootItems")
				  : ue::reflection::Property{};
	if (!loot)
	{
		warn_once("the battle start's AdditionalLootItems is not reflected");
		return std::nullopt;
	}
	auto map = ue::maps::Map::of<std::int32_t>(loot);
	if (!map)
	{
		warn_once(map.error());
		return std::nullopt;
	}
	m_loot_map = LootMap{ static_cast<std::size_t>(params->offset), static_cast<std::size_t>(rewards.offset),
		std::move(*map) };
	return m_loot_map;
}

void BattleAdapter::on_start_battle(ue::Call& call)
{
	if (m_battle == nullptr)
	{
		return;
	}
	const auto* params = static_cast<const std::byte*>(call.param_address(L"BattleStartParams"));
	if (hosting())
	{
		if (m_battle->hold_restart())
		{
			call.skip();
		}
		else if (params != nullptr && !m_battle->active() && can_start_battle())
		{
			// A client's duel: what it sent, with the loot this game puts in after the start
			m_battle->host_starting(m_starting != nullptr ? *m_starting : read_params(params));
		}
		m_engaging = {};
		return;
	}
	if (client_in_game() && !m_own_start)
	{
		call.skip();
		if (m_merchant_battle && params != nullptr)
		{
			m_battle->duel_requested(read_params(params));
			return;
		}
		if (m_story_battle && params != nullptr)
		{
			m_battle->story_battle_requested(read_params(params));
			return;
		}
		core::log::info("battle: {}", m_battle->retry_pending() ? "the retried battle waits for the host's start"
																: "a battle the host did not start was refused");
	}
}

void BattleAdapter::on_duel_choice(ue::Call& call)
{
	if (!m_choosing_duel || m_battle == nullptr)
	{
		return;
	}
	auto* characters = static_cast<ue::ArrayHeader*>(call.param_address(L"Characters"));
	if (characters == nullptr || characters->data == nullptr)
	{
		return;
	}
	auto** first = static_cast<UObject**>(characters->data);
	std::vector<UObject*> own;
	for (std::int32_t i = 0; i < characters->num; ++i)
	{
		const auto name = m_reflected.read<ue::FName>(first[i], L"HardcodedNameID");
		if (name && m_battle->duel_choice(core::text::to_utf8(ue::names::to_string(*name))))
		{
			own.push_back(first[i]);
		}
	}
	// None left would leave a selector with no card and no cancel
	if (own.empty() || own.size() == static_cast<std::size_t>(characters->num))
	{
		return;
	}
	std::ranges::copy(own, first);
	characters->num = static_cast<std::int32_t>(own.size());
}

void BattleAdapter::on_world_enemy_start(ue::Call& call)
{
	if (m_battle == nullptr)
	{
		return;
	}
	if (hosting())
	{
		m_engaging = ue::Weak::from(call.object());
		core::log::trace("battle: the world enemy {} starts a battle here", who(call.object()));
		return;
	}
	if (!client_in_game() || m_own_start)
	{
		return;
	}
	const std::uint8_t* engagement = call.param<std::uint8_t>(L"EngagementType");
	call.skip();
	m_battle->engage_requested(enemy_params(call.object(), engagement != nullptr ? *engagement : 0));
}

BattleGame::Engaged BattleAdapter::engage(const WorldEnemy& enemy, std::uint8_t engagement)
{
	UObject* found = find_world_enemy(enemy);
	if (found == nullptr)
	{
		return Engaged::no_enemy;
	}
	ue::Frame* start = m_reflected.frame(found, L"StartBattle");
	if (start == nullptr || !can_start_battle())
	{
		return Engaged::cannot_start;
	}
	start->set<std::uint8_t>(L"EngagementType", engagement);
	if (const auto called = start->invoke(found); !called)
	{
		warn_once(called.error());
		return Engaged::cannot_start;
	}
	return Engaged::started;
}

Busy BattleAdapter::busy()
{
	return m_game.busy();
}

bool BattleAdapter::paused()
{
	return m_game.game_paused();
}

std::vector<Hero> BattleAdapter::heroes()
{
	std::vector<Hero> out;
	for (const std::string& name : m_callbacks.party())
	{
		out.push_back({ character_id(core::text::to_wide(name)), name });
	}
	return out;
}

bool BattleAdapter::start(const BattleParams& params, bool retried)
{
	if (!can_start_battle())
	{
		return false;
	}
	m_avatars.remember_battle_entry(retried);
	if (retried && start_retried())
	{
		core::log::info("battle: the retried battle starts here with the host's");
		return true;
	}
	UObject* enemy = find_world_enemy(params.enemy);
	if (enemy == nullptr)
	{
		return start_directly(params);
	}
	// The encounter the host's enemy drew; the enemy builds the rest from the same placed data
	const ue::reflection::Property* selected = m_reflected.field(enemy, L"SelectedEncounter");
	UObject* table = ue::objects::find_object(core::text::to_wide(params.encounter_table));
	const auto row = m_reflected.name(core::text::to_wide(params.encounter_row));
	ue::Frame* start = m_reflected.frame(enemy, L"StartBattle");
	if (selected == nullptr || table == nullptr || !row || start == nullptr)
	{
		core::log::warn("battle: cannot give the world enemy {} the host's encounter {}", params.enemy.global_id,
			params.encounter_row);
		return start_directly(params);
	}
	auto* encounter = reinterpret_cast<std::byte*>(enemy) + selected->offset;
	put(encounter, 0, table);
	put(encounter, 8, *row);
	start->set<std::uint8_t>(L"EngagementType", params.engagement);
	const Own own(m_own_start);
	if (const auto called = start->invoke(enemy); !called)
	{
		warn_once(called.error());
	}
	return true;
}

bool BattleAdapter::start_directly(const BattleParams& params)
{
	UObject* battle = manager();
	ue::Frame* start = m_reflected.frame(battle, L"StartBattleNEW");
	if (start == nullptr)
	{
		return false;
	}
	std::array<std::byte, params_size> bytes{};
	put(bytes.data(), encounter_row, asset(params.encounter_table));
	put(bytes.data(), encounter_row + 8,
		m_reflected.name(core::text::to_wide(params.encounter_row)).value_or(ue::FName{}));
	put(bytes.data(), enemy_global_id,
		m_reflected.name(core::text::to_wide(params.enemy.global_id)).value_or(ue::FName{}));
	put(bytes.data(), engagement_type, params.engagement);

	// A soft reference from "<package>.<asset>[:<sub path>]"; its sub path's string lives in `sub` through the call
	const auto put_soft = [&](std::size_t offset, const std::string& text, ue::String& sub)
	{
		const std::wstring path = core::text::to_wide(text);
		const auto dot = path.find(L'.');
		const auto colon = path.find(L':');
		if (dot == std::wstring::npos)
		{
			return;
		}
		put(bytes.data(), offset + 0x8, m_reflected.name(path.substr(0, dot)).value_or(ue::FName{}));
		put(bytes.data(), offset + 0x10,
			m_reflected.name(path.substr(dot + 1, colon == std::wstring::npos ? std::wstring::npos : colon - dot - 1))
				.value_or(ue::FName{}));
		if (colon != std::wstring::npos)
		{
			sub = ue::String(path.substr(colon + 1));
		}
		put(bytes.data(), offset + 0x18, sub.header());
	};
	ue::String map_sub;
	put_soft(battle_map_soft, params.battle_map, map_sub);
	ue::String music_sub;
	put_soft(music_soft, params.music, music_sub);

	std::vector<UObject*> layers;
	for (const std::string& layer : params.data_layers)
	{
		if (UObject* found = asset(layer))
		{
			layers.push_back(found);
		}
	}
	ue::ArrayHeader layers_array{};
	if (!layers.empty())
	{
		layers_array.data = ue::memory::alloc(layers.size() * sizeof(UObject*));
		if (layers_array.data != nullptr)
		{
			std::memcpy(layers_array.data, layers.data(), layers.size() * sizeof(UObject*));
			layers_array.num = static_cast<std::int32_t>(layers.size());
			layers_array.max = layers_array.num;
		}
	}
	put(bytes.data(), data_layers, layers_array);

	ue::ArrayHeader party_array{};
	if (!params.party.empty())
	{
		party_array.data = ue::memory::alloc(params.party.size() * party_slot_size);
		if (party_array.data != nullptr)
		{
			auto* slots = static_cast<std::byte*>(party_array.data);
			std::memset(slots, 0, params.party.size() * party_slot_size);
			for (std::size_t i = 0; i < params.party.size(); ++i)
			{
				put(slots + i * party_slot_size, 0,
					m_reflected.name(core::text::to_wide(params.party[i].character)).value_or(ue::FName{}));
				put(slots + i * party_slot_size, party_slot_formation, params.party[i].formation);
			}
			party_array.num = static_cast<std::int32_t>(params.party.size());
			party_array.max = party_array.num;
		}
	}
	put(bytes.data(), override_party, party_array);

	put(bytes.data(), transition_type, params.transition);
	put(bytes.data(), camera_intro, (params.flags & BattleParams::camera_intro) != 0);
	put(bytes.data(), flee_impossible, (params.flags & BattleParams::flee_impossible) != 0);
	put(bytes.data(), music_resume, (params.flags & BattleParams::resume_music) != 0);
	put(bytes.data(), ambience_start, asset(params.ambience_start));
	put(bytes.data(), ambience_end, asset(params.ambience_end));
	put(bytes.data(), post_battle, asset(params.post_battle));
	put(bytes.data(), back_to_exploration, (params.flags & BattleParams::back_to_exploration_on_lost) != 0);
	put(bytes.data(), level_offset, params.level_offset);
	put(bytes.data(), allow_reserve_team, (params.flags & BattleParams::allow_reserve_team) != 0);
	put(bytes.data(), exit_transition_type, params.exit_transition);
	put(bytes.data(), exit_fade_in, params.exit_fade_in);
	put(bytes.data(), rewards_experience, params.rewards.experience);
	put(bytes.data(), rewards_gold, params.rewards.gold);
	put(bytes.data(), rewards_progress_luminas, params.rewards.progress_luminas);
	put(bytes.data(), rewards_override_loot, params.rewards.override_loot);

	start->set_struct(L"BattleStartParams", L"FBattleStartParams", bytes);
	bool started = false;
	{
		const Own own(m_own_start);
		m_starting = &params;
		if (const auto called = start->invoke(battle); !called)
		{
			warn_once(called.error());
		}
		else
		{
			started = true;
		}
		m_starting = nullptr;
	}
	// The battle manager copied the parameters into its own; the loot map goes into its copy, which it frees itself
	ue::memory::free(layers_array.data);
	ue::memory::free(party_array.data);
	if (started)
	{
		put_loot(params.rewards);
	}
	core::log::info("battle: started the battle {} here without its world enemy{}", params.encounter_row,
		params.party.empty() ? std::string() : std::format(", {} alone", params.party.front().character));
	return started;
}

void BattleAdapter::put_loot(const BattleRewards& rewards)
{
	UObject* battle = manager();
	const auto loot = rewards.loot.empty() ? std::nullopt : loot_map();
	if (battle == nullptr || !loot)
	{
		return;
	}
	void* container = reinterpret_cast<std::byte*>(battle) + loot->params_offset + loot->rewards_offset;
	for (const auto& [item, count] : rewards.loot)
	{
		const auto key = m_reflected.name(core::text::to_wide(item));
		if (!key || !loot->map.add(container, *key, &count))
		{
			warn_once(std::format("cannot give the battle's loot {}", item));
		}
	}
}

bool BattleAdapter::duel(const BattleParams& params)
{
	if (!can_start_battle())
	{
		return false;
	}
	return start_directly(params);
}

bool BattleAdapter::close_menus()
{
	if (UObject* battle = manager())
	{
		// The previous battle's results: their Continue, once, as a second press plays the close again; the manager
		// clears the reference a tick after the close
		if (UObject* results = access::object_property(battle, L"BattleEndScreenReference"))
		{
			if (m_pressed_results.get() != results && !press_results(results))
			{
				return true;
			}
			return false;
		}
	}
	UObject* controller = m_game.world_controller();
	if (controller == nullptr)
	{
		return true;
	}
	if (m_game.close_pause_menu())
	{
		return false;
	}
	UObject* rest_point = m_rest_point_menu.get();
	if (rest_point != nullptr && !access::call_bool(rest_point, L"IsInViewport").value_or(false))
	{
		rest_point = nullptr;
	}
	if (access::bool_property(controller, L"IsGameMenuVisible").value_or(false))
	{
		if (!m_game.close_game_menu())
		{
			return true;
		}
		// A rest point's game menu: its widget is the other listener of the game menu's back, and binds the menu's
		// close to bring the rest point's menu back. Only once the close went through the menu's gate: each of its
		// calls plays the widget's return again, and the close's broadcast comes after a fade
		if (rest_point != nullptr && !access::bool_property(controller, L"IsGameMenuVisible").value_or(true))
		{
			if (const auto called = access::call(rest_point, L"CloseGameMenu"); !called)
			{
				warn_once(called.error());
			}
		}
		return false;
	}
	if (rest_point == nullptr)
	{
		return true;
	}
	// The player's back: a sub-list to the option list, then the leave, which deactivates the widget as it fades out
	if (access::bool_property(controller, L"IsSavePointMenuVisible").value_or(false)
		&& access::call_bool(rest_point, L"IsActivated").value_or(false))
	{
		auto click = access::frame_of(rest_point, rest_point_back_click);
		if (!click)
		{
			warn_once(click.error());
			return true;
		}
		click->set<UObject*>(L"Button", access::object_property(rest_point, L"WBP_CommonBoundActionButton_Back"));
		if (const auto called = click->invoke(rest_point); !called)
		{
			warn_once(called.error());
			return true;
		}
		core::log::info("battle: pressed the rest point menu's back for the battle's start");
	}
	return false;
}

bool BattleAdapter::press_results(UObject* results)
{
	auto press = access::frame_of(results, results_continue_press);
	if (!press)
	{
		warn_once(press.error());
		return false;
	}
	press->set<UObject*>(L"PromptWidget", access::object_property(results, L"WBP_GM_PromptGeneric_Continue"));
	if (const auto called = press->invoke(results); !called)
	{
		warn_once(called.error());
		return false;
	}
	m_pressed_results = ue::Weak::from(results);
	core::log::info("battle: pressed the results screen's Continue for the battle's start");
	return true;
}

bool BattleAdapter::start_retried()
{
	// The world controller's retry kept the battle's parameters for its own start, which was held
	UObject* controller = m_game.world_controller();
	const ue::reflection::Property* kept = m_reflected.field(controller, L"local_lastEncounterSettings");
	UObject* battle = manager();
	ue::Frame* start = m_reflected.frame(battle, L"StartBattleNEW");
	if (kept == nullptr || start == nullptr || kept->element_size != static_cast<std::int32_t>(params_size))
	{
		return false;
	}
	start->set_struct(L"BattleStartParams", L"FBattleStartParams",
		std::span(reinterpret_cast<const std::byte*>(controller) + kept->offset, params_size));
	const Own own(m_own_start);
	if (const auto called = start->invoke(battle); !called)
	{
		warn_once(called.error());
		return false;
	}
	return true;
}

bool BattleAdapter::restart()
{
	return can_start_battle() && start_retried();
}

void BattleAdapter::on_cleanup()
{
	if (m_battle != nullptr)
	{
		m_battle->ended();
	}
	forget_battle();
}

void BattleAdapter::world_changed()
{
	if (m_battle != nullptr)
	{
		m_battle->world_changed();
	}
	forget_battle();
	m_manager = {};
}

void BattleAdapter::forget_battle()
{
	m_held.clear();
	m_deferred_calls.clear();
	m_contexts.clear();
	m_trace_texts.clear();
	m_replay_combo.reset();
	m_in_keyframe = false;
	m_hold_call = nullptr;
	m_open_jumps.clear();
	m_shot.reset();
	m_replay_shots.clear();
	m_in_request = false;
	m_engaging = {};
}

// --- Turns and actions ---

void BattleAdapter::next_turn()
{
	UObject* battle = manager();
	ue::Frame* next = m_reflected.frame(battle, L"AddInitativeToAllCharacters");
	if (next == nullptr)
	{
		return;
	}
	const Own own(m_own_turn);
	if (const auto called = next->invoke(battle); !called)
	{
		warn_once(called.error());
	}
}

void BattleAdapter::on_next_turn(ue::Call& call)
{
	if (!active() || m_own_turn)
	{
		return;
	}
	call.skip();
	core::log::trace("battle: the game's next turn waits for the barrier");
	m_battle->turn_requested();
}

void BattleAdapter::on_turn_start(ue::Call& call)
{
	if (!active())
	{
		return;
	}
	UObject** character = call.param<UObject*>(L"Character");
	const auto id = character != nullptr ? id_of(*character) : std::nullopt;
	if (!id)
	{
		return;
	}
	const NetId taken = m_battle->turn_starting(*id);
	if (taken != *id)
	{
		if (UObject* other = character_of(taken))
		{
			core::log::trace("battle: the game's turn of {} becomes {}'s", who(*character), who(other));
			*character = other;
		}
	}
}

void BattleAdapter::on_player_choice(ue::Call& call)
{
	if (!active())
	{
		return;
	}
	const auto id = id_of(m_reflected.object_field(manager(), L"CurrentCharacter"));
	if (id && !m_battle->player_choice(*id))
	{
		call.skip();
	}
}

void BattleAdapter::on_request_action(ue::Call& call)
{
	if (!active() || m_own_action)
	{
		return;
	}
	UObject* battle = manager();
	const auto id = id_of(m_reflected.object_field(battle, L"CurrentCharacter"));
	if (!id || !m_battle->controls(*id))
	{
		return;
	}
	Action action;
	action.hero = *id;
	action.type = m_reflected.read<std::uint8_t>(battle, L"SelectedAction").value_or(0);
	action.secondary = text_of(m_reflected.read<ue::FName>(battle, L"SelectedSecondaryAction").value_or(ue::FName{}));
	if (const auto* targets = static_cast<const ue::ArrayHeader*>(call.param_address(L"TargetedCharacters")))
	{
		for (UObject* target : objects_of(*targets))
		{
			if (const auto target_id = id_of(target))
			{
				action.targets.push_back(*target_id);
			}
		}
	}
	if (action.type == action_skill)
	{
		if (UObject* state = selected_skill_state())
		{
			action.overcharged = m_reflected.read<bool>(state, L"IsOvercharged").value_or(false);
		}
	}
	m_in_request = true;
	m_battle->chose(action);
}

UObject* BattleAdapter::selected_skill_state()
{
	UObject* battle = manager();
	ue::Frame* get = m_reflected.frame(battle, L"GetCurrentlyTargetingSkillState");
	if (get == nullptr)
	{
		return nullptr;
	}
	if (const auto called = get->invoke(battle); !called)
	{
		warn_once(called.error());
		return nullptr;
	}
	return get->get<UObject*>(L"SkillState").value_or(nullptr);
}

void BattleAdapter::on_actions_select(ue::Call& call)
{
	if (!active() || m_own_action)
	{
		return;
	}
	const std::uint8_t* type = call.param<std::uint8_t>(L"ActionType");
	const ue::FName* secondary = call.param<ue::FName>(L"SecondaryActionName");
	if (type == nullptr || !actions_manager_action(*type))
	{
		return;
	}
	const auto id = id_of(m_reflected.object_field(manager(), L"CurrentCharacter"));
	if (id && m_battle->controls(*id))
	{
		m_battle->chose(Action{ *id, *type, secondary != nullptr ? text_of(*secondary) : std::string(), {}, false });
	}
}

void BattleAdapter::on_stance(ue::Call& call, Stance stance)
{
	if (!active() || m_own_stance)
	{
		return;
	}
	// The action's own end of targeting comes with the action on the other machines
	if (stance == Stance::stop_targeting && m_in_request)
	{
		return;
	}
	const auto id = id_of(call.object());
	if (id && m_battle->controls(*id))
	{
		m_battle->stance(*id, stance);
	}
}

void BattleAdapter::stance(NetId hero, Stance stance)
{
	UObject* actor = character_of(hero);
	ue::Frame* take = m_reflected.frame(actor, stance_function(stance));
	if (take == nullptr)
	{
		return;
	}
	const Own own(m_own_stance);
	if (const auto called = take->invoke(actor); !called)
	{
		warn_once(called.error());
	}
}

void BattleAdapter::reopen_choice()
{
	UObject* battle = manager();
	if (ue::Frame* choice = m_reflected.frame(battle, L"StartPlayerTurnChoice"))
	{
		if (const auto called = choice->invoke(battle); !called)
		{
			warn_once(called.error());
		}
	}
}

void BattleAdapter::run_action(const Action& action)
{
	UObject* battle = manager();
	UObject* hero = character_of(action.hero);
	if (battle == nullptr || hero == nullptr)
	{
		core::log::warn("battle: cannot run {}'s action here", to_string(action.hero));
		return;
	}
	const auto secondary = m_reflected.name(action.secondary.empty() ? L"None" : core::text::to_wide(action.secondary));
	if (action.type != action_free_aim)
	{
		m_reflected.write<std::uint8_t>(battle, L"SelectedAction", action.type);
	}
	if (UObject* stats = m_reflected.object_field(hero, L"AC_jRPG_CharacterStats"); action.type != action_free_aim)
	{
		m_reflected.write<std::uint8_t>(stats, L"SelectedActionType", action.type);
		if (secondary)
		{
			m_reflected.write(stats, L"SelectedSecondaryActionName", *secondary);
		}
	}
	if (secondary && action.type != action_free_aim)
	{
		m_reflected.write(battle, L"SelectedSecondaryAction", *secondary);
	}

	const Own own(m_own_action);
	core::log::trace("battle: {}'s action runs through {}", who(hero),
		action.type == action_free_aim
			? "StartFreeAimFromUI"
			: (actions_manager_action(action.type) ? "the actions manager's SelectAction" : "RequestActionExecution"));
	if (action.type == action_free_aim)
	{
		if (ue::Frame* aim = m_reflected.frame(battle, L"StartFreeAimFromUI"))
		{
			if (const auto called = aim->invoke(battle); !called)
			{
				warn_once(called.error());
			}
		}
		return;
	}
	if (actions_manager_action(action.type))
	{
		UObject* actions = actions_manager();
		ue::Frame* select = m_reflected.frame(actions, L"SelectAction");
		if (select == nullptr || !secondary)
		{
			return;
		}
		select->set<std::uint8_t>(L"ActionType", action.type).set(L"SecondaryActionName", *secondary);
		if (const auto called = select->invoke(actions); !called)
		{
			warn_once(called.error());
		}
		return;
	}
	if (action.type == action_skill)
	{
		UObject* state = selected_skill_state();
		ue::Frame* overcharge = m_reflected.frame(state, L"SetOvercharge");
		if (overcharge != nullptr
			&& m_reflected.read<bool>(state, L"IsOvercharged").value_or(action.overcharged) != action.overcharged)
		{
			core::log::trace("battle: {}'s skill {} {} overcharged here, as on its owner's", who(hero),
				action.secondary, action.overcharged ? "is" : "is not");
			overcharge->set<bool>(L"IsOvercharged", action.overcharged)
				.set<bool>(L"ForcedOverchargeFeedback",
					m_reflected.read<bool>(state, L"IsOverchargeFeedbackForced").value_or(false));
			if (const auto called = overcharge->invoke(state); !called)
			{
				warn_once(called.error());
			}
		}
	}
	// A revive targets a dead hero, which only the dead's list holds
	std::vector<UObject*> targets;
	for (const NetId target : action.targets)
	{
		if (UObject* found = any_character_of(target))
		{
			targets.push_back(found);
		}
		else
		{
			core::log::warn("battle: {}'s target {} is not in this battle", who(hero), m_battle->name_of(target));
		}
	}
	ue::Frame* request = m_reflected.frame(battle, L"RequestActionExecution");
	if (request == nullptr)
	{
		return;
	}
	request->set_objects(L"TargetedCharacters", targets);
	if (const auto called = request->invoke(battle); !called)
	{
		warn_once(called.error());
	}
}

// --- Enemies ---

void BattleAdapter::on_ai(ue::Call& call)
{
	if (!active())
	{
		return;
	}
	if (const auto id = id_of(call.object()))
	{
		m_battle->ai_acting(*id);
	}
}

void BattleAdapter::on_enemy_skill(ue::Call& call)
{
	if (!active() || m_own_skill || !is_ai(call.object()))
	{
		return;
	}
	const auto* handle = static_cast<const std::byte*>(call.param_address(L"SkillHandle"));
	const auto id = id_of(call.object());
	if (handle == nullptr || !id)
	{
		return;
	}
	const std::string skill = core::text::to_utf8(ue::read_string(at<ue::ArrayHeader>(handle, handle_debug_name)));
	call.skip();
	m_battle->enemy_skill(*id, skill);
}

void BattleAdapter::run_enemy_skill(NetId character, const std::string& skill)
{
	UObject* actor = character_of(character);
	UObject* routing = m_reflected.object_field(actor, L"BP_EventRoutingSystemComponent_AISkills");
	const auto* klass = ue::reflection::find_class(routed_instance_class);
	ue::Frame* execute = m_reflected.frame(actor, L"ExecuteSkillEvent");
	if (routing == nullptr || klass == nullptr || execute == nullptr)
	{
		core::log::warn("battle: cannot run {}'s skill {} here", to_string(character), skill);
		return;
	}
	const std::wstring wanted = core::text::to_wide(skill);
	std::optional<std::array<std::byte, handle_size>> found;
	ue::objects::for_each(
		[&](UObject* object, std::int32_t)
		{
			if (found || ue::objects::class_of(object) != klass || ue::objects::outer_of(object) != routing
				|| ue::objects::is_garbage(object))
			{
				return;
			}
			const ue::reflection::Property* handle = m_reflected.field(object, L"Handle");
			if (handle == nullptr)
			{
				return;
			}
			const auto* bytes = reinterpret_cast<const std::byte*>(object) + handle->offset;
			if (ue::read_string(at<ue::ArrayHeader>(bytes, handle_debug_name)) == wanted)
			{
				found.emplace();
				std::memcpy(found->data(), bytes, handle_size);
			}
		});
	if (!found)
	{
		core::log::warn("battle: {} has no skill {} here", to_string(character), skill);
		return;
	}
	execute->set_struct(L"SkillHandle", L"FRoutedEventHandle", *found);
	const Own own(m_own_skill);
	if (const auto called = execute->invoke(actor); !called)
	{
		warn_once(called.error());
	}
}

// --- Defense ---

void BattleAdapter::on_defense(ue::Call& call, Move move, bool post)
{
	if (!active() || m_own_defense)
	{
		return;
	}
	const auto id = id_of(call.object());
	if (!id)
	{
		return;
	}
	bool* success = call.param<bool>(L"Success");
	if (!post)
	{
		if (!m_battle->controls(*id))
		{
			call.skip();
			if (success != nullptr)
			{
				*success = false;
			}
			core::log::trace(
				"battle: {}'s {} refused here: its owner's input decides", who(call.object()), to_string(move));
		}
		return;
	}
	if (success != nullptr && *success && m_battle->controls(*id))
	{
		m_battle->defended(*id, move);
	}
}

void BattleAdapter::defend(NetId hero, Move move)
{
	UObject* actor = character_of(hero);
	ue::Frame* start = m_reflected.frame(actor, defense_function(move));
	if (start == nullptr)
	{
		return;
	}
	const Own own(m_own_defense);
	if (const auto called = start->invoke(actor); !called)
	{
		warn_once(called.error());
	}
}

std::optional<Guard> BattleAdapter::guard_of(UObject* hero, double now)
{
	const auto id = id_of(hero);
	if (!id)
	{
		return std::nullopt;
	}
	Guard guard;
	guard.hero = *id;
	const auto flag = [&](std::wstring_view name, std::uint8_t bit)
	{
		if (m_reflected.read_bool(hero, name).value_or(false))
		{
			guard.flags |= bit;
		}
	};
	flag(L"IsParrying", Guard::parrying);
	flag(L"IsDodging", Guard::dodging);
	flag(L"IsJumping", Guard::jumping);
	flag(L"IsGradientParrying", Guard::gradient_parrying);
	guard.window_start_s
		= static_cast<float>(m_reflected.read<double>(hero, L"DefensiveMoveImmunityStartTime").value_or(0.0) - now);
	guard.window_end_s
		= static_cast<float>(m_reflected.read<double>(hero, L"DefensiveMoveImmunityEndTime").value_or(0.0) - now);
	return guard;
}

void BattleAdapter::put_guards(std::span<const Guard> guards, std::span<const NetId> cleared)
{
	const double now = game_time().value_or(0.0);
	const auto put_state = [&](UObject* hero, std::uint8_t flags, double start, double end)
	{
		m_reflected.write_bool(hero, L"IsParrying", (flags & Guard::parrying) != 0);
		m_reflected.write_bool(hero, L"IsDodging", (flags & Guard::dodging) != 0);
		m_reflected.write_bool(hero, L"IsJumping", (flags & Guard::jumping) != 0);
		m_reflected.write_bool(hero, L"IsGradientParrying", (flags & Guard::gradient_parrying) != 0);
		m_reflected.write(hero, L"DefensiveMoveImmunityStartTime", start);
		m_reflected.write(hero, L"DefensiveMoveImmunityEndTime", end);
	};
	for (const Guard& guard : guards)
	{
		if (UObject* hero = character_of(guard.hero))
		{
			core::log::trace(
				"battle: {}'s defense put on: flags {:#x}, immune from {:.3f} to {:.3f} s, game time {:.3f}", who(hero),
				guard.flags, now + guard.window_start_s, now + guard.window_end_s, now);
			put_state(hero, guard.flags, now + guard.window_start_s, now + guard.window_end_s);
		}
	}
	for (const NetId id : cleared)
	{
		if (UObject* hero = character_of(id))
		{
			core::log::trace("battle: {}'s defense cleared: its owner did not defend", who(hero));
			put_state(hero, 0, 0.0, 0.0);
		}
	}
}

// --- Keyframes: hits and combo windows ---

void BattleAdapter::on_keyframe(ue::Call& call)
{
	if (!active() || m_own_keyframe)
	{
		return;
	}
	UObject* timeline = call.object();
	const std::uint8_t* type = call.param<std::uint8_t>(L"KeyframeType");
	UObject* character = m_reflected.object_field(timeline, L"BattleCharacter");
	const auto id = id_of(character);
	if (type == nullptr || !id)
	{
		return;
	}
	const auto track = static_cast<std::uint8_t>(m_reflected.read<std::int32_t>(timeline, L"TrackIndex").value_or(0));
	core::log::trace("battle: {}'s keyframe {} on track {}", who(character), *type, track);

	if (!is_ai(character))
	{
		// The window phases of a stopped skill run on, so that its QTE ends as the game ends it
		if ((*type == combo_window_pre || *type == action_effect || *type == combo_exit_point)
			&& m_battle->stopped_keyframe(*id, track))
		{
			call.skip();
			return;
		}
		if (m_battle->defer_keyframe(*id, track, *type))
		{
			// The tick set the track's last action to this keyframe's before the call: the held one's goes back, so
			// that the track's real-time phases stay as the hold left them
			const auto held = std::ranges::find_if(m_held,
				[&](const Held& entry)
				{
					return entry.point == HoldPoint::keyframe && entry.character == *id && entry.track == track;
				});
			if (held != m_held.end())
			{
				m_reflected.write(timeline, L"LastBattleSequenceAction", held->type);
			}
			call.skip();
			return;
		}
		// A hero's own skill: its hits wait for no one's defense, only for its owner's combo histories; its combo
		// windows are its owner's
		if (*type == combo_window_pre)
		{
			// A failed press interrupts every timeline of the skill: the pre keyframes after it begin no window
			const bool interrupted = m_reflected.read_bool(timeline, L"IsQTEInterrupted").value_or(false);
			m_battle->combo_window_pre(*id, track, interrupted);
		}
		else if (*type == combo_window_start)
		{
			m_battle->combo_window_start(*id, track);
		}
		else if (*type == combo_window_end && !m_battle->combo_window_end(*id, track))
		{
			call.skip();
			hold(keyframe_hold(*id, *type, track, timeline), sequence_player(timeline));
		}
		else if (*type == action_effect)
		{
			if (!m_battle->hero_hit(*id, track))
			{
				call.skip();
				hold(keyframe_hold(*id, *type, track, timeline), sequence_player(timeline));
				return;
			}
			enter_hold_call(call);
		}
		else if (*type == combo_exit_point && !m_battle->hero_exit_point(*id, track))
		{
			call.skip();
			hold(keyframe_hold(*id, *type, track, timeline), sequence_player(timeline));
		}
		return;
	}
	if (*type != action_effect)
	{
		return;
	}
	if (defer(*id, keyframe_hold(*id, *type, track, timeline)))
	{
		call.skip();
		return;
	}
	if (const auto release = hit_at(character, *id, HoldPoint::keyframe))
	{
		put_guards(release->guards, {});
		enter_hold_call(call);
		return;
	}
	call.skip();
	hold(keyframe_hold(*id, *type, track, timeline), sequence_player(timeline));
}

void BattleAdapter::enter_hold_call(const ue::Call& call)
{
	if (!m_in_keyframe)
	{
		m_in_keyframe = true;
		m_hold_call = &call;
	}
}

void BattleAdapter::leave_hold_call(ue::Call& call)
{
	if (&call == m_hold_call)
	{
		m_hold_call = nullptr;
		m_in_keyframe = false;
	}
}

void BattleAdapter::on_director_event(ue::Call& call)
{
	if (!active() || m_own_director || !call.params_available())
	{
		return;
	}
	// A sequence event's call on an AI battle character takes it as a parameter: the turn's character, or one that
	// plays this director's sequence (an enemy's counter or last stand, outside its turn). A hero's sequence that binds
	// its target is not an attack.
	UObject* current = m_reflected.object_field(manager(), L"CurrentCharacter");
	UObject* player = m_reflected.object_field(call.object(), L"Player");
	UObject* attacker = nullptr;
	std::wstring parameter;
	for (const ue::reflection::Parameter& candidate : ue::reflection::function_parameters(call.function()))
	{
		const auto* bound = static_cast<UObject* const*>(call.param_address(candidate.property.name));
		if (!candidate.is_out && !candidate.is_return && candidate.property.class_name == L"ObjectProperty"
			&& bound != nullptr && *bound != nullptr && is_a(*bound, character_class) && is_ai(*bound)
			&& (*bound == current || (player != nullptr && character_sequence_player(*bound) == player)))
		{
			attacker = *bound;
			parameter = candidate.property.name;
			break;
		}
	}
	const auto id = id_of(attacker);
	if (attacker == nullptr || !id)
	{
		return;
	}
	const std::wstring name = ue::names::to_string(ue::objects::name_of(call.function()));
	const std::string function = core::text::to_utf8(name);
	// The sequence event's entry point calls the director's custom event, which binds the attacker too: one hit,
	// whether it went on at once here or was held and resumed
	if (m_in_keyframe)
	{
		core::log::trace(
			"battle: the director's {} calls {} inside a hold point's call: part of its hit", function, who(attacker));
		return;
	}
	// A sequence standing still (a call its slow motion reached waits behind the hold) evaluates the position it stands
	// at each tick, so a key there fires again: the held one at a sequence's start, or the waiting one
	const auto same_key = [&](const Held& held)
	{
		return held.point == HoldPoint::director && held.timeline.get() == call.object() && held.function == name;
	};
	if (std::ranges::any_of(m_held, same_key)
		|| std::ranges::any_of(m_deferred_calls,
			[&](const auto& entry)
			{
				return same_key(entry.second);
			}))
	{
		core::log::trace(
			"battle: the director's {} calls {} again while its hold stands: the same key", function, who(attacker));
		call.skip();
		return;
	}
	UObject* director = call.object();
	Held held;
	held.point = HoldPoint::director;
	held.character = *id;
	held.timeline = ue::Weak::from(director);
	held.function = name;
	held.parameter = std::move(parameter);
	held.bound = ue::Weak::from(attacker);
	if (defer(*id, held))
	{
		call.skip();
		return;
	}
	core::log::trace("battle: the director's {} calls {}", function, who(attacker));
	if (const auto release = hit_at(attacker, *id, HoldPoint::director))
	{
		put_guards(release->guards, {});
		enter_hold_call(call);
		return;
	}
	call.skip();
	hold(std::move(held), m_reflected.object_field(director, L"Player"));
}

void BattleAdapter::on_ubergraph(ue::Call& call)
{
	if (!active() || m_own_flow || m_in_keyframe || !call.params_available())
	{
		return;
	}
	UObject* attacker = call.object();
	const std::int32_t* entry = call.param<std::int32_t>(L"EntryPoint");
	if (entry == nullptr || *entry < 0 || !is_ai(attacker))
	{
		return;
	}
	if (!m_held.empty() && latent_resume(call.function(), *entry))
	{
		const auto id = id_of(attacker);
		if (id && m_battle->defer_entry(*id, ue::names::to_string(ue::objects::name_of(call.function())), *entry))
		{
			call.skip();
			return;
		}
	}
	if (!flow_hits(attacker, call.function(), *entry))
	{
		return;
	}
	const auto id = id_of(attacker);
	if (!id)
	{
		return;
	}
	core::log::trace("battle: {} enters its code at {} of {}, whose flow reaches a hit", who(attacker), *entry,
		core::text::to_utf8(ue::names::to_string(ue::objects::name_of(call.function()))));
	if (const auto release = hit_at(attacker, *id, HoldPoint::flow))
	{
		put_guards(release->guards, {});
		enter_hold_call(call);
		return;
	}
	call.skip();
	Held held;
	held.point = HoldPoint::flow;
	held.character = *id;
	held.timeline = ue::Weak::from(attacker);
	held.function = ue::names::to_string(ue::objects::name_of(call.function()));
	held.entry = *entry;
	hold(std::move(held), character_sequence_player(attacker));
}

bool BattleAdapter::flow_hits(UObject* character, UObject* ubergraph, std::int32_t entry)
{
	const ue::UClass* klass = ue::objects::class_of(character);
	const std::uint64_t key = ue::Weak::from(reinterpret_cast<UObject*>(const_cast<ue::UClass*>(klass))).pack();
	auto walk = m_walks.find(key);
	if (walk == m_walks.end())
	{
		walk = m_walks.emplace(key, std::make_unique<ue::script::Walk>(m_code, flow_rules(klass))).first;
	}
	const auto hits = walk->second->reaches(ubergraph, static_cast<std::uint32_t>(entry));
	const auto warn = [&](const UObject* function, const std::string& why)
	{
		if (m_unreadable.insert(function).second)
		{
			core::log::warn("battle: cannot read the code of {}: {}; its hits wait at no hold point",
				core::text::to_utf8(ue::objects::path_of(function)), why);
		}
	};
	for (const auto& [function, why] : walk->second->unreadable())
	{
		warn(function, why);
	}
	if (!hits)
	{
		warn(ubergraph, hits.error());
		return false;
	}
	return *hits;
}

bool BattleAdapter::latent_resume(UObject* ubergraph, std::int32_t entry)
{
	const std::uint64_t identity = m_code.identity(ubergraph);
	auto found = m_resumes.find(ubergraph);
	if (found == m_resumes.end() || found->second.identity != identity)
	{
		std::set<std::uint32_t> entries;
		if (const auto decoded = m_code.decoded(ubergraph))
		{
			entries = ue::script::latent_resumes(**decoded,
				[](const UObject* structure)
				{
					return ue::names::equal(ue::objects::name_of(structure), L"LatentActionInfo");
				});
		}
		found = m_resumes.insert_or_assign(ubergraph, Resumes{ identity, std::move(entries) }).first;
	}
	return found->second.entries.contains(static_cast<std::uint32_t>(entry));
}

ue::script::Rules BattleAdapter::flow_rules(const ue::UClass* klass)
{
	const auto named = [](const ue::script::Call& call)
	{
		return call.function != nullptr ? ue::objects::name_of(call.function) : call.name.value_or(ue::FName{});
	};
	return {
		.found =
			[named](const ue::script::Call& call, const ue::script::Decoded& in)
		{
			const ue::FName name = named(call);
			const auto is = [&](std::wstring_view function)
			{
				return ue::names::equal(name, function);
			};
			// A builder the attacker made for its own stats: a weak spot's destruction, a self damage
			const auto own_builder = [&]
			{
				const auto sources = in.sources(call);
				return !sources.empty()
					   && std::ranges::all_of(sources,
						   [&](const ue::script::Call& source)
						   {
							   return source.first_own && ue::names::equal(named(source), L"MakeDamageBuilder");
						   });
			};
			if (is(L"DealDamages") && own_builder())
			{
				return false;
			}
			return std::ranges::any_of(flow_hit_functions, is)
				   || (call.target == ue::script::Target::other && std::ranges::any_of(flow_damage_functions, is));
		},
		// The attacker's own code: its class chain's functions, called on itself
		.follow = [klass](const ue::script::Call& call) -> const UObject*
		{
			if (call.target != ue::script::Target::self)
			{
				return nullptr;
			}
			if (call.name)
			{
				return ue::reflection::find_function(klass, ue::names::to_string(*call.name));
			}
			const auto* owner = reinterpret_cast<const ue::UStruct*>(ue::objects::outer_of(call.function));
			for (const ue::UStruct* level = reinterpret_cast<const ue::UStruct*>(klass); level != nullptr;
				level = ue::objects::super_struct(level))
			{
				if (level == owner)
				{
					return call.function;
				}
			}
			return nullptr;
		},
	};
}

void BattleAdapter::on_timeline_event(ue::Call& call)
{
	if (!active() || m_own_timeline)
	{
		return;
	}
	UObject* actor = call.object();
	if (actor == nullptr || is_a(actor, character_class))
	{
		return;
	}
	UObject* attacker = bound_attacker(actor);
	const auto id = id_of(attacker);
	if (attacker == nullptr || !id)
	{
		return;
	}
	core::log::trace("battle: {}'s {}, bound to {}", who(actor),
		core::text::to_utf8(ue::names::to_string(ue::objects::name_of(call.function()))), who(attacker));
	Held held;
	held.point = HoldPoint::projectile;
	held.character = *id;
	held.timeline = ue::Weak::from(actor);
	held.function = ue::names::to_string(ue::objects::name_of(call.function()));
	if (defer(*id, held))
	{
		call.skip();
		return;
	}
	if (const auto release = hit_at(attacker, *id, HoldPoint::projectile))
	{
		put_guards(release->guards, {});
		enter_hold_call(call);
		return;
	}
	call.skip();
	// "<timeline>__<track>__EventFunc", "<timeline>__FinishedFunc": the actor's timeline component of that name
	const auto cut = held.function.find(L"__");
	UObject* timeline
		= cut != std::wstring::npos ? m_reflected.object_field(actor, held.function.substr(0, cut)) : nullptr;
	ue::Frame* rate = m_reflected.frame(timeline, L"GetPlayRate");
	ue::Frame* set = m_reflected.frame(timeline, L"SetPlayRate");
	if (rate != nullptr && set != nullptr && rate->invoke(timeline))
	{
		held.component = ue::Weak::from(timeline);
		held.component_rate = rate->get<float>(L"ReturnValue").value_or(1.0f);
		set->set<float>(L"NewRate", held.component_rate * Battle::slow_rate);
		(void)set->invoke(timeline);
	}
	hold(std::move(held), character_sequence_player(attacker));
}

std::optional<Battle::HitRelease> BattleAdapter::hit_at(UObject* character, NetId id, HoldPoint point)
{
	const auto alive_heroes = [&]
	{
		std::vector<UObject*> out;
		for (UObject* hero : m_reflected.objects_field(manager(), L"PlayerCharacters"))
		{
			if (is_alive(hero))
			{
				out.push_back(hero);
			}
		}
		return out;
	}();
	const std::vector<NetId> touched = touched_by(character);
	std::vector<Guard> own;
	const double now = game_time().value_or(0.0);
	for (UObject* hero : alive_heroes)
	{
		const auto hero_id = id_of(hero);
		if (hero_id && m_battle->controls(*hero_id))
		{
			if (const auto guard = guard_of(hero, now))
			{
				own.push_back(*guard);
			}
		}
	}
	return m_battle->hit(id, touched, std::move(own), point);
}

BattleAdapter::Held BattleAdapter::keyframe_hold(
	NetId character, std::uint8_t type, std::uint8_t track, UObject* timeline)
{
	Held held;
	held.character = character;
	held.type = type;
	held.track = track;
	held.timeline = ue::Weak::from(timeline);
	return held;
}

void BattleAdapter::hold(Held held, UObject* player)
{
	// A player another hold stopped keeps the rate it had before the first one
	const auto holding = std::ranges::find_if(m_held,
		[&](const Held& other)
		{
			return player != nullptr && other.player.get() == player;
		});
	ue::Frame* rate = m_reflected.frame(player, L"GetPlayRate");
	ue::Frame* set = m_reflected.frame(player, L"SetPlayRate");
	if (holding != m_held.end())
	{
		held.rate = holding->rate;
		held.player = holding->player;
	}
	else if (rate != nullptr && set != nullptr && rate->invoke(player))
	{
		held.rate = rate->get<float>(L"ReturnValue").value_or(1.0f);
		held.player = ue::Weak::from(player);
		set->set<float>(L"PlayRate", held.rate * Battle::slow_rate);
		(void)set->invoke(player);
	}
	core::log::trace("battle: held at {}'s {} {}{}", m_battle->name_of(held.character),
		held.function.empty() ? "keyframe" : "call", core::text::to_utf8(held.function),
		held.player.get() != nullptr ? "; its sequence slowed" : "");
	m_held.push_back(std::move(held));
}

bool BattleAdapter::defer(NetId character, Held call)
{
	if (!m_battle->defer_call(character, m_last_call + 1))
	{
		return false;
	}
	m_deferred_calls.emplace(++m_last_call, std::move(call));
	return true;
}

void BattleAdapter::slow_hold(NetId character, float factor)
{
	std::set<UObject*> slowed;
	for (const Held& held : m_held)
	{
		if (held.character != character)
		{
			continue;
		}
		if (UObject* player = held.player.get(); player != nullptr && slowed.insert(player).second)
		{
			if (ue::Frame* set = m_reflected.frame(player, L"SetPlayRate"))
			{
				set->set<float>(L"PlayRate", held.rate * factor);
				(void)set->invoke(player);
			}
		}
		if (UObject* timeline = held.component.get())
		{
			if (ue::Frame* set = m_reflected.frame(timeline, L"SetPlayRate"))
			{
				set->set<float>(L"NewRate", held.component_rate * factor);
				(void)set->invoke(timeline);
			}
		}
	}
}

void BattleAdapter::replay_call(NetId character, std::uint32_t call)
{
	const auto found = m_deferred_calls.find(call);
	if (found == m_deferred_calls.end())
	{
		return;
	}
	const Held deferred = std::move(found->second);
	m_deferred_calls.erase(found);
	core::log::trace("battle: {}'s {} kept behind its hold is made", m_battle->name_of(character),
		deferred.function.empty() ? "keyframe" : core::text::to_utf8(deferred.function));
	// As the game makes it, through its hook, where a hit is numbered and may be held again
	UObject* object = deferred.timeline.get();
	if (deferred.end || deferred.point == HoldPoint::projectile)
	{
		if (ue::Frame* event = m_reflected.frame(object, deferred.function))
		{
			if (const auto called = event->invoke(object); !called)
			{
				warn_once(called.error());
			}
		}
		return;
	}
	if (deferred.point == HoldPoint::director)
	{
		UObject* bound = deferred.bound.get();
		ue::Frame* event = m_reflected.frame(object, deferred.function);
		if (event == nullptr || bound == nullptr)
		{
			return;
		}
		event->set<UObject*>(deferred.parameter, bound);
		if (const auto called = event->invoke(object); !called)
		{
			warn_once(called.error());
		}
		return;
	}
	ue::Frame* reached = m_reflected.frame(object, L"OnBattleSequenceActionReached");
	if (reached == nullptr)
	{
		return;
	}
	m_reflected.write(object, L"LastBattleSequenceAction", deferred.type);
	reached->set<std::uint8_t>(L"KeyframeType", deferred.type);
	if (const auto called = reached->invoke(object); !called)
	{
		warn_once(called.error());
	}
}

void BattleAdapter::unpause(const Held& held)
{
	UObject* player = held.player.get();
	const bool still_held = std::ranges::any_of(m_held,
		[&](const Held& other)
		{
			return player != nullptr && other.player.get() == player;
		});
	if (player != nullptr && !still_held)
	{
		if (ue::Frame* set = m_reflected.frame(player, L"SetPlayRate"))
		{
			set->set<float>(L"PlayRate", held.rate);
			(void)set->invoke(player);
		}
	}
	if (UObject* timeline = held.component.get())
	{
		if (ue::Frame* set = m_reflected.frame(timeline, L"SetPlayRate"))
		{
			set->set<float>(L"NewRate", held.component_rate);
			(void)set->invoke(timeline);
		}
	}
}

void BattleAdapter::resume(const Held& held)
{
	core::log::trace("battle: the hold at {}'s {} goes on", m_battle->name_of(held.character),
		held.function.empty() ? std::string("keyframe") : core::text::to_utf8(held.function));
	unpause(held);
	if (held.point == HoldPoint::projectile)
	{
		UObject* actor = held.timeline.get();
		ue::Frame* event = m_reflected.frame(actor, held.function);
		if (event == nullptr)
		{
			return;
		}
		const Own own(m_own_timeline);
		m_in_keyframe = true;
		if (const auto called = event->invoke(actor); !called)
		{
			warn_once(called.error());
		}
		m_in_keyframe = false;
		return;
	}
	if (held.point == HoldPoint::flow)
	{
		UObject* attacker = held.timeline.get();
		ue::Frame* graph = m_reflected.frame(attacker, held.function);
		if (graph == nullptr)
		{
			return;
		}
		graph->set<std::int32_t>(L"EntryPoint", held.entry);
		const Own own(m_own_flow);
		m_in_keyframe = true;
		if (const auto called = graph->invoke(attacker); !called)
		{
			warn_once(called.error());
		}
		m_in_keyframe = false;
		return;
	}
	if (held.point == HoldPoint::director)
	{
		UObject* director = held.timeline.get();
		UObject* bound = held.bound.get();
		ue::Frame* event = m_reflected.frame(director, held.function);
		if (event == nullptr || bound == nullptr)
		{
			return;
		}
		event->set<UObject*>(held.parameter, bound);
		const Own own(m_own_director);
		m_in_keyframe = true;
		if (const auto called = event->invoke(director); !called)
		{
			warn_once(called.error());
		}
		m_in_keyframe = false;
		return;
	}
	UObject* timeline = held.timeline.get();
	ue::Frame* reached = m_reflected.frame(timeline, L"OnBattleSequenceActionReached");
	if (reached == nullptr)
	{
		return;
	}
	reached->set<std::uint8_t>(L"KeyframeType", held.type);
	const Own own(m_own_keyframe);
	m_in_keyframe = held.type == action_effect;
	if (const auto called = reached->invoke(timeline); !called)
	{
		warn_once(called.error());
	}
	m_in_keyframe = false;
}

void BattleAdapter::release_hit(NetId attacker, std::span<const Guard> guards, std::span<const NetId> cleared)
{
	put_guards(guards, cleared);
	const auto held = std::ranges::find_if(m_held,
		[&](const Held& entry)
		{
			return entry.character == attacker && (entry.point != HoldPoint::keyframe || entry.type == action_effect);
		});
	if (held == m_held.end())
	{
		return;
	}
	const Held done = *held;
	m_held.erase(held);
	resume(done);
}

void BattleAdapter::release_combo_window(NetId hero, std::uint8_t track)
{
	release_keyframe(hero, combo_window_end, track);
}

void BattleAdapter::release_hero_hit(NetId hero, std::uint8_t track)
{
	release_keyframe(hero, action_effect, track);
}

bool BattleAdapter::combo_successful(NetId hero, std::uint8_t track)
{
	return m_reflected.read_bool(timeline_of(character_of(hero), track), L"IsSkillComboSuccessful").value_or(false);
}

void BattleAdapter::write_combo_successful(NetId hero, std::uint8_t track, bool successful)
{
	m_reflected.write_bool(timeline_of(character_of(hero), track), L"IsSkillComboSuccessful", successful);
}

void BattleAdapter::release_exit_point(NetId hero, std::uint8_t track)
{
	release_keyframe(hero, combo_exit_point, track);
}

void BattleAdapter::set_sequence_rate(NetId character, float rate)
{
	UObject* player = character_sequence_player(character_of(character));
	if (player == nullptr)
	{
		return;
	}
	bool held = false;
	for (Held& entry : m_held)
	{
		if (entry.player.get() == player)
		{
			entry.rate = rate;
			held = true;
		}
	}
	ue::Frame* set = held ? nullptr : m_reflected.frame(player, L"SetPlayRate");
	if (set != nullptr)
	{
		set->set<float>(L"PlayRate", rate);
		(void)set->invoke(player);
	}
}

void BattleAdapter::drop_held_keyframe(NetId hero, std::uint8_t track)
{
	const auto held = std::ranges::find_if(m_held,
		[&](const Held& entry)
		{
			return entry.character == hero && entry.point == HoldPoint::keyframe
				   && (entry.type == action_effect || entry.type == combo_exit_point) && entry.track == track;
		});
	if (held == m_held.end())
	{
		return;
	}
	const Held done = *held;
	m_held.erase(held);
	core::log::trace("battle: the hold at {}'s keyframe {} ends without its call", m_battle->name_of(hero), done.type);
	unpause(done);
}

void BattleAdapter::replay_keyframe(NetId hero, std::uint8_t track, std::uint8_t type)
{
	UObject* timeline = timeline_of(character_of(hero), track);
	ue::Frame* reached = m_reflected.frame(timeline, L"OnBattleSequenceActionReached");
	if (reached == nullptr)
	{
		return;
	}
	// As the timeline's tick fires a keyframe, and through the keyframe hook as a keyframe of its own
	m_reflected.write(timeline, L"LastBattleSequenceAction", type);
	reached->set<std::uint8_t>(L"KeyframeType", type);
	if (const auto called = reached->invoke(timeline); !called)
	{
		warn_once(called.error());
	}
}

void BattleAdapter::replay_entry(NetId attacker, const std::wstring& function, std::int32_t entry)
{
	UObject* character = character_of(attacker);
	ue::Frame* graph = m_reflected.frame(character, function);
	if (graph == nullptr)
	{
		return;
	}
	// As the latent action manager resumes it, and through the ubergraph hook, where an entry that reaches a hit is
	// numbered and may be held
	graph->set<std::int32_t>(L"EntryPoint", entry);
	if (const auto called = graph->invoke(character); !called)
	{
		warn_once(called.error());
	}
}

void BattleAdapter::release_keyframe(NetId character, std::uint8_t type, std::uint8_t track)
{
	const auto held = std::ranges::find_if(m_held,
		[&](const Held& entry)
		{
			return entry.character == character && entry.point == HoldPoint::keyframe && entry.type == type
				   && entry.track == track;
		});
	if (held == m_held.end())
	{
		return;
	}
	const Held done = *held;
	m_held.erase(held);
	resume(done);
}

void BattleAdapter::end_combo_window(NetId hero, std::uint8_t track)
{
	UObject* timeline = timeline_of(character_of(hero), track);
	ue::Frame* end = m_reflected.frame(timeline, L"StartEndPhase");
	const auto last = m_reflected.read<std::uint8_t>(timeline, L"LastBattleSequenceAction");
	if (end == nullptr || !last)
	{
		return;
	}
	// The end phase runs the end through SetCurrentBattleSequenceAction(3); the hit's action goes back after it
	{
		const Own own(m_own_keyframe);
		if (const auto called = end->invoke(timeline); !called)
		{
			warn_once(called.error());
		}
	}
	m_reflected.write(timeline, L"LastBattleSequenceAction", *last);
}

ComboHistory BattleAdapter::combo_history(NetId hero)
{
	UObject* character = character_of(hero);
	const auto read = [&](std::wstring_view name)
	{
		std::vector<bool> flags;
		if (const auto array = m_reflected.read<ue::ArrayHeader>(character, name); array && array->data != nullptr)
		{
			const auto* bytes = static_cast<const std::uint8_t*>(array->data);
			for (std::int32_t i = 0; i < array->num; ++i)
			{
				flags.push_back(bytes[i] != 0);
			}
		}
		return flags;
	};
	return { read(L"ComboSuccessHistory"), read(L"ComboPerfectHistory") };
}

void BattleAdapter::write_combo_history(NetId hero, const ComboHistory& history)
{
	UObject* character = character_of(hero);
	const auto write = [&](std::wstring_view name, const std::vector<bool>& flags)
	{
		const ue::reflection::Property* property = m_reflected.field(character, name);
		if (property == nullptr
			|| !ue::reflection::type_matches(ue::reflection::array_inner(*property), ue::type_spec<bool>()))
		{
			return;
		}
		std::vector<std::byte> bytes;
		for (const bool flag : flags)
		{
			bytes.push_back(flag ? std::byte{ 1 } : std::byte{ 0 });
		}
		auto& array = *reinterpret_cast<ue::ArrayHeader*>(reinterpret_cast<std::byte*>(character) + property->offset);
		if (!ue::assign(array, bytes, 1))
		{
			warn_once("no engine memory for a hero's combo history");
		}
	};
	write(L"ComboSuccessHistory", history.successes);
	write(L"ComboPerfectHistory", history.perfects);
}

UObject* BattleAdapter::timeline_of(UObject* character, std::uint8_t track)
{
	if (character == nullptr)
	{
		return nullptr;
	}
	if (!m_timelines)
	{
		const ue::reflection::Property* property = m_reflected.field(character, L"BattleSequenceTimelines");
		if (property == nullptr)
		{
			return nullptr;
		}
		auto map = ue::maps::Map::of<std::int32_t, UObject*>(*property);
		if (!map)
		{
			warn_once(map.error());
			return nullptr;
		}
		m_timelines.emplace(std::move(*map));
	}
	const std::int32_t key = track;
	const void* value = m_timelines->find(character, std::as_bytes(std::span{ &key, 1 }));
	return value != nullptr ? *static_cast<UObject* const*>(value) : nullptr;
}

void BattleAdapter::on_combo_input(ue::Call& call, bool on_manager)
{
	if (!active() || m_replay_combo)
	{
		return;
	}
	UObject* character = on_manager ? m_reflected.object_field(manager(), L"CurrentCharacter") : call.object();
	const auto id = id_of(character);
	if (id && !m_battle->controls(*id))
	{
		call.skip();
		core::log::trace("battle: {}'s combo input refused here: its owner's comes", who(character));
	}
}

void BattleAdapter::on_try_activate(ue::Call& call)
{
	if (!active())
	{
		return;
	}
	bool* success = call.param<bool>(L"Success");
	bool* perfect = call.param<bool>(L"Perfect");
	UObject* timeline = call.object();
	if (m_replay_combo)
	{
		const bool won = (m_replay_combo->flags & Combo::success) != 0;
		const bool perfect_press = won && (m_replay_combo->flags & Combo::perfect) != 0;
		if (success != nullptr)
		{
			*success = won;
		}
		if (perfect != nullptr)
		{
			*perfect = perfect_press;
		}
		// The skill reads the timeline's own result, and the perfect quarter is timed here: the owner's goes in
		m_reflected.write_bool(timeline, L"IsSkillComboSuccessful", won);
		m_reflected.write_bool(timeline, L"IsSkillComboPerfect", perfect_press);
		if (!won)
		{
			m_reflected.write_bool(timeline, L"IsInSkillComboWindow", false);
		}
		core::log::trace("battle: the replayed combo press takes its owner's result, flags {}", m_replay_combo->flags);
		return;
	}
	const auto id = id_of(m_reflected.object_field(timeline, L"BattleCharacter"));
	if (id && success != nullptr && perfect != nullptr && m_battle->controls(*id))
	{
		const auto track
			= static_cast<std::uint8_t>(m_reflected.read<std::int32_t>(timeline, L"TrackIndex").value_or(0));
		m_battle->combo_pressed(*id, track, *success, *perfect);
	}
}

void BattleAdapter::on_sequence_start(ue::Call& call)
{
	if (!active())
	{
		return;
	}
	UObject* character = call.object();
	if (const auto id = id_of(character))
	{
		// An attack's targets are acquired before its sequence starts
		m_battle->sequence_started(*id, is_ai(character) ? touched_by(character) : std::vector<NetId>{});
	}
}

void BattleAdapter::on_sequence_end(ue::Call& call)
{
	if (!active())
	{
		return;
	}
	if (const auto id = id_of(call.object()))
	{
		m_battle->sequence_ended(*id);
	}
}

void BattleAdapter::on_sequence_actor_end(ue::Call& call)
{
	if (!active())
	{
		return;
	}
	// The character it ends for is the one playing it: OnBattleSequenceStarts set its CurrentComboSequence
	UObject* actor = call.object();
	for (UObject* character : characters())
	{
		if (m_reflected.object_field(character, L"CurrentComboSequence") != actor)
		{
			continue;
		}
		const auto id = id_of(character);
		if (!id)
		{
			return;
		}
		Held held;
		held.end = true;
		held.character = *id;
		held.timeline = ue::Weak::from(actor);
		held.function = sequence_end;
		if (defer(*id, std::move(held)))
		{
			call.skip();
		}
		return;
	}
}

void BattleAdapter::press_combo(const Combo& combo)
{
	UObject* hero = character_of(combo.hero);
	ue::Frame* press = m_reflected.frame(hero, L"Try Activate Skill Combo");
	if (press == nullptr)
	{
		return;
	}
	m_replay_combo = combo;
	if (const auto called = press->invoke(hero); !called)
	{
		warn_once(called.error());
	}
	m_replay_combo.reset();
}

void BattleAdapter::interrupt_combos(NetId hero)
{
	UObject* character = character_of(hero);
	ue::Frame* failed = m_reflected.frame(character, L"OnSkillComboFailed");
	if (failed == nullptr)
	{
		return;
	}
	if (const auto called = failed->invoke(character); !called)
	{
		warn_once(called.error());
	}
}

// --- The rest ---

// --- Jump counters ---

void BattleAdapter::on_jump_window(ue::Call& call)
{
	if (!active())
	{
		return;
	}
	const auto hero = id_of(call.object());
	UObject** attacker = call.param<UObject*>(L"Attacker");
	const auto attacker_id = attacker != nullptr ? id_of(*attacker) : std::nullopt;
	if (!hero || !attacker_id)
	{
		return;
	}
	m_battle->jump_window(*hero, *attacker_id);
	if (m_battle->controls(*hero))
	{
		m_open_jumps[*hero] = *attacker_id;
	}
}

void BattleAdapter::on_jump_trigger(ue::Call& call)
{
	if (!active() || m_own_jump)
	{
		return;
	}
	UObject* hero = call.object();
	const auto id = id_of(hero);
	if (!id)
	{
		return;
	}
	if (!m_battle->controls(*id))
	{
		call.skip();
		core::log::trace("battle: {}'s jump counter input refused here: its owner's comes", who(hero));
		return;
	}
	const auto open = m_open_jumps.find(*id);
	if (open == m_open_jumps.end() || !m_reflected.read_bool(hero, L"CanDoJumpCounterAttack").value_or(false))
	{
		return;
	}
	const NetId attacker = open->second;
	m_open_jumps.erase(open);
	m_battle->jump_countered(*id, attacker);
}

void BattleAdapter::jump_counter(NetId hero, NetId attacker)
{
	UObject* actor = character_of(hero);
	UObject* by = character_of(attacker);
	ue::Frame* trigger = m_reflected.frame(actor, L"TryTriggerJumpCounterAttack");
	if (trigger == nullptr || by == nullptr)
	{
		core::log::warn("battle: cannot replay {}'s jump counter here", to_string(hero));
		return;
	}
	// The owner's window, whether or not this one is still open
	m_reflected.write_bool(actor, L"CanDoJumpCounterAttack", true);
	m_reflected.write<UObject*>(actor, L"JumpAttacker", by);
	const Own own(m_own_jump);
	if (const auto called = trigger->invoke(actor); !called)
	{
		warn_once(called.error());
	}
}

void BattleAdapter::tick()
{
	for (auto it = m_open_jumps.begin(); it != m_open_jumps.end();)
	{
		UObject* hero = character_of(it->first);
		if (hero != nullptr && m_reflected.read_bool(hero, L"CanDoJumpCounterAttack").value_or(false))
		{
			++it;
			continue;
		}
		m_battle->jump_missed(it->first, it->second);
		it = m_open_jumps.erase(it);
	}
}

// --- Free aim ---

void BattleAdapter::on_free_aim_start(ue::Call& call)
{
	if (!active() || m_own_action)
	{
		return;
	}
	const auto id = id_of(m_reflected.object_field(manager(), L"CurrentCharacter"));
	if (!id)
	{
		return;
	}
	if (m_battle->controls(*id))
	{
		m_battle->free_aim_started(*id);
	}
	else
	{
		call.skip();
		core::log::trace("battle: {}'s free aim refused here: its owner's comes", m_battle->name_of(*id));
	}
}

void BattleAdapter::on_shoot_input(ue::Call& call)
{
	if (!active() || m_own_aim)
	{
		return;
	}
	const auto id = id_of(ue::objects::outer_of(call.object()));
	if (id && !m_battle->controls(*id))
	{
		call.skip();
		core::log::trace("battle: {}'s shot refused here: its owner's comes", m_battle->name_of(*id));
	}
}

void BattleAdapter::on_cancel_aim(ue::Call& call, bool on_manager)
{
	if (!active() || m_own_aim)
	{
		return;
	}
	UObject* hero = on_manager ? m_reflected.object_field(manager(), L"CurrentCharacter") : call.object();
	const auto id = id_of(hero);
	if (!id)
	{
		return;
	}
	if (!m_battle->controls(*id))
	{
		call.skip();
		core::log::trace("battle: {}'s free aim cancel refused here: its owner's comes", m_battle->name_of(*id));
		return;
	}
	UObject* shooter = m_reflected.object_field(hero, L"BP_FreeAimShooterBattleComponent");
	if (!on_manager && access::call_bool(shooter, L"CanCancelFreeAim").value_or(false))
	{
		m_battle->free_aim_cancelled(*id);
	}
}

void BattleAdapter::on_free_aim_end(ue::Call& call)
{
	if (!active())
	{
		return;
	}
	const auto id = id_of(call.object());
	UObject* battle = manager();
	core::log::trace("battle: {}'s free aim ended here", who(call.object()));
	// The game's own condition for the turn to go back to the hero's choice
	if (id && !m_reflected.call_bool(battle, L"IsBattleEnding").value_or(true)
		&& !m_reflected.call_bool(battle, L"IsAFullTeamDead").value_or(true))
	{
		m_battle->free_aim_ended(*id);
	}
}

void BattleAdapter::on_look_input(ue::Call& call)
{
	if (!active())
	{
		return;
	}
	const auto id = id_of(call.object());
	if (id && !m_battle->controls(*id))
	{
		call.skip();
	}
}

void BattleAdapter::on_enable_wheel(ue::Call& call)
{
	if (!active())
	{
		return;
	}
	// Another player's hero chooses on its owner's machine: the wheel stays closed here, as at its turn's choice
	const auto id = id_of(m_reflected.object_field(manager(), L"CurrentCharacter"));
	if (id && id->kind == Kind::character && !m_battle->controls(*id))
	{
		call.skip();
		core::log::trace(
			"battle: the wheel stays closed here: {} chooses on its owner's machine", m_battle->name_of(*id));
	}
}

void BattleAdapter::on_raycast(ue::Call& call, bool post)
{
	if (!active() || m_own_aim)
	{
		return;
	}
	UObject* projectile = call.object();
	const auto hero = id_of(m_reflected.object_field(projectile, L"Caster"));
	if (!hero)
	{
		return;
	}
	if (m_battle->controls(*hero))
	{
		if (!post)
		{
			m_shot.emplace();
			m_shot->hero = *hero;
		}
		else if (m_shot && m_shot->hero == *hero)
		{
			m_battle->shot_fired(*m_shot);
			m_shot.reset();
		}
		return;
	}
	if (post)
	{
		return;
	}
	// Another player's shot: its hit, not this machine's camera
	call.skip();
	if (m_replay_shots.empty())
	{
		core::log::warn("battle: {}'s projectile fired here with no shot of its owner", to_string(*hero));
		return;
	}
	const Shot shot = m_replay_shots.front();
	m_replay_shots.pop_front();
	core::log::trace(
		"battle: {}'s replayed projectile takes the owner's hit of shot {}", m_battle->name_of(*hero), shot.ordinal);
	if (shot.hit == Shot::Hit::character || shot.hit == Shot::Hit::external)
	{
		collide(projectile, shot);
	}
}

void BattleAdapter::on_collision(ue::Call& call)
{
	if (!active() || m_own_aim || !m_shot)
	{
		return;
	}
	UObject** actor = call.param<UObject*>(L"OtherActor");
	UObject** component = call.param<UObject*>(L"OtherComp");
	const auto* hit = static_cast<const std::byte*>(call.param_address(L"HitResult"));
	if (actor == nullptr || *actor == nullptr || hit == nullptr)
	{
		return;
	}
	Shot& shot = *m_shot;
	if (is_a(*actor, character_class))
	{
		shot.hit = Shot::Hit::character;
		shot.target = id_of(*actor).value_or(NetId{});
	}
	else
	{
		shot.hit = Shot::Hit::scenery;
		for (UObject* character : characters())
		{
			const auto targets = m_reflected.objects_field(character, L"ExternalFreeAimTargetActors");
			if (const auto found = std::ranges::find(targets, *actor); found != targets.end())
			{
				shot.hit = Shot::Hit::external;
				shot.target = id_of(character).value_or(NetId{});
				shot.external = static_cast<std::uint8_t>(found - targets.begin());
				break;
			}
		}
		if (shot.hit == Shot::Hit::scenery)
		{
			core::log::info("battle: a free aim shot hit {}, which the others cannot name",
				core::text::to_utf8(ue::objects::path_of(*actor)));
		}
	}
	if (component != nullptr && *component != nullptr)
	{
		shot.component = core::text::to_utf8(ue::names::to_string(ue::objects::name_of(*component)));
	}
	const auto property
		= ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(call.function()), L"HitResult");
	const ue::UStruct* result = ue::reflection::struct_of(property);
	const auto vector = [&](std::wstring_view field, std::array<double, 3>& out)
	{
		const auto member = ue::reflection::find_property(result, field);
		if (member && member.element_size == static_cast<std::int32_t>(sizeof(out)))
		{
			std::memcpy(out.data(), hit + member.offset, sizeof(out));
		}
	};
	vector(L"Location", shot.location);
	vector(L"ImpactPoint", shot.impact_point);
	vector(L"Normal", shot.normal);
	vector(L"ImpactNormal", shot.impact_normal);
	if (const auto bone = ue::reflection::find_property(result, L"BoneName"); bone && bone.element_size == 8)
	{
		shot.bone = text_of(at<ue::FName>(hit, bone.offset));
	}
	core::log::trace("battle: {}'s shot hits {} at its {}, bone {}", m_battle->name_of(shot.hero), who(*actor),
		shot.component, shot.bone);
}

void BattleAdapter::collide(UObject* projectile, const Shot& shot)
{
	UObject* actor = character_of(shot.target);
	if (shot.hit == Shot::Hit::external)
	{
		const auto targets = m_reflected.objects_field(actor, L"ExternalFreeAimTargetActors");
		actor = shot.external < targets.size() ? targets[shot.external] : nullptr;
	}
	UObject* component = nullptr;
	const std::wstring wanted = core::text::to_wide(shot.component);
	for (UObject* candidate : components_of(actor))
	{
		if (ue::names::equal(ue::objects::name_of(candidate), wanted))
		{
			component = candidate;
			break;
		}
	}
	ue::Frame* collision = m_reflected.frame(projectile, L"OnCollision");
	if (actor == nullptr || component == nullptr || collision == nullptr)
	{
		core::log::warn("battle: {}'s shot {} hit {} {}, not found here", to_string(shot.hero), shot.ordinal,
			to_string(shot.target), shot.component);
		return;
	}
	const auto bytes = [](const auto& value)
	{
		return std::as_bytes(std::span(&value, 1));
	};
	const auto name = m_reflected.name(core::text::to_wide(shot.bone.empty() ? std::string("None") : shot.bone));
	const std::uint64_t weak = ue::Weak::from(component).pack();
	const std::array<std::int32_t, 2> weak_component{ static_cast<std::int32_t>(weak >> 32),
		static_cast<std::int32_t>(weak & 0xFFFFFFFFu) };
	collision->set<UObject*>(L"OtherActor", actor).set<UObject*>(L"OtherComp", component).clear(L"HitResult");
	collision->set_field(L"HitResult", L"Location", bytes(shot.location))
		.set_field(L"HitResult", L"ImpactPoint", bytes(shot.impact_point))
		.set_field(L"HitResult", L"Normal", bytes(shot.normal))
		.set_field(L"HitResult", L"ImpactNormal", bytes(shot.impact_normal))
		.set_field(L"HitResult", L"Component", bytes(weak_component));
	if (name)
	{
		collision->set_field(L"HitResult", L"BoneName", bytes(*name));
	}
	core::log::trace("battle: {}'s shot {} hits {} {} here", m_battle->name_of(shot.hero), shot.ordinal, who(actor),
		core::text::to_utf8(ue::names::to_string(ue::objects::name_of(component))));
	const Own own(m_own_aim);
	if (const auto called = collision->invoke(projectile); !called)
	{
		warn_once(called.error());
	}
}

bool BattleAdapter::can_shoot(NetId hero)
{
	UObject* shooter = m_reflected.object_field(character_of(hero), L"BP_FreeAimShooterBattleComponent");
	return shooter != nullptr && m_replay_shots.empty() && m_reflected.read_bool(shooter, L"IsAiming").value_or(false)
		   && !m_reflected.read_bool(shooter, L"IsShootingProjectile").value_or(true)
		   && !m_reflected.read_bool(shooter, L"PreBlocked").value_or(true);
}

void BattleAdapter::shoot(const Shot& shot)
{
	UObject* shooter = m_reflected.object_field(character_of(shot.hero), L"BP_FreeAimShooterBattleComponent");
	ue::Frame* fire = m_reflected.frame(shooter, L"OnFreeAimShootAction");
	if (fire == nullptr)
	{
		core::log::warn("battle: cannot replay {}'s shot {} here", to_string(shot.hero), shot.ordinal);
		return;
	}
	// The projectile's raycast comes a tick later and takes this shot's hit
	m_replay_shots.push_back(shot);
	const Own own(m_own_aim);
	if (const auto called = fire->invoke(shooter); !called)
	{
		warn_once(called.error());
	}
}

std::optional<Look> BattleAdapter::look(NetId hero)
{
	UObject* actor = aiming(hero);
	if (actor == nullptr)
	{
		return std::nullopt;
	}
	const auto x = m_reflected.read<double>(actor, L"LookX");
	const auto y = m_reflected.read<double>(actor, L"LookY");
	if (!x || !y)
	{
		return std::nullopt;
	}
	return Look{ static_cast<float>(*x), static_cast<float>(*y) };
}

void BattleAdapter::set_look(NetId hero, Look look)
{
	if (UObject* actor = aiming(hero))
	{
		m_reflected.write<double>(actor, L"LookX", look.x);
		m_reflected.write<double>(actor, L"LookY", look.y);
	}
}

void BattleAdapter::cancel_free_aim(NetId hero)
{
	UObject* actor = character_of(hero);
	ue::Frame* cancel = m_reflected.frame(actor, L"TryCancelFreeAim");
	if (cancel == nullptr)
	{
		return;
	}
	const Own own(m_own_aim);
	if (const auto called = cancel->invoke(actor); !called)
	{
		warn_once(called.error());
	}
}

// --- After a defeat ---

void BattleAdapter::on_game_over_choice(ue::Call& call)
{
	if (client_in_game() && active() && !m_own_choice)
	{
		call.skip();
	}
}

void BattleAdapter::on_retry_choice(ue::Call& call)
{
	if (!active() || m_own_choice)
	{
		return;
	}
	if (client_in_game())
	{
		call.skip();
		return;
	}
	if (const bool* retry = call.param<bool>(L"ShouldRetry"); hosting() && retry != nullptr)
	{
		if (*retry)
		{
			m_battle->retry_chosen(retry_reloads());
		}
		else
		{
			m_battle->decline_chosen();
		}
	}
}

void BattleAdapter::on_reserve_choice(ue::Call& call)
{
	if (!active() || m_own_choice)
	{
		return;
	}
	if (client_in_game())
	{
		call.skip();
		return;
	}
	if (const bool* send = call.param<bool>(L"ShouldSendReserve"); hosting() && send != nullptr)
	{
		m_battle->reserve_chosen(*send);
	}
}

void BattleAdapter::on_abandon(ue::Call& call)
{
	if (!active() || m_own_choice)
	{
		return;
	}
	if (client_in_game())
	{
		call.skip();
		m_battle->abandon_refused();
		return;
	}
	if (hosting())
	{
		m_battle->abandon_chosen();
	}
}

void BattleAdapter::on_backup_loaded()
{
	if (!active())
	{
		return;
	}
	std::vector<Hero> heroes;
	for (UObject* hero : m_reflected.objects_field(manager(), L"PlayerCharacters"))
	{
		UObject* stats = m_reflected.object_field(hero, L"AC_jRPG_CharacterStats");
		if (const auto name = m_reflected.read<ue::FName>(stats, L"CharacterHardcodedName"))
		{
			const std::wstring text = ue::names::to_string(*name);
			heroes.push_back({ character_id(text), core::text::to_utf8(text) });
		}
	}
	m_battle->heroes_changed(heroes);
}

void BattleAdapter::release_game_over_mix(UObject* screen)
{
	UObject* mix = m_reflected.object_field(screen, L"ControlBusMix");
	ue::Frame* deactivate = m_reflected.static_frame(audio_modulation_library, L"DeactivateBusMix");
	if (mix == nullptr || deactivate == nullptr)
	{
		return;
	}
	deactivate->set<UObject*>(L"WorldContextObject", screen).set<UObject*>(L"Mix", mix);
	if (const auto called = deactivate->invoke_static(); !called)
	{
		warn_once(called.error());
	}
}

// While a trigger zone's game action runs, RequestRestartCurrentEncounter loads the save that action made instead
bool BattleAdapter::retry_reloads()
{
	UObject* executor = m_reflected.object_field(m_game.world_controller(), L"BP_GameActionExecutorComponent");
	return m_reflected.call_bool(executor, L"HasAnyGameActionInExecutionFromTriggerZones").value_or(false);
}

void BattleAdapter::retry()
{
	UObject* battle = manager();
	if (ue::Frame* choice = m_reflected.frame(battle, L"OnRetryEncounterResponse"))
	{
		choice->set<bool>(L"ShouldRetry", true);
		m_game_over.replaying();
		const Own own(m_own_choice);
		if (const auto called = choice->invoke(battle); !called)
		{
			warn_once(called.error());
		}
	}
}

// No retry goes back to exploration when the encounter's start parameters say so, else loads the last checkpoint
bool BattleAdapter::decline()
{
	UObject* battle = manager();
	const ue::reflection::Property* params = m_reflected.field(battle, L"CurrentBattleStartParams");
	const ue::reflection::Property back
		= params != nullptr
			  ? ue::reflection::find_property_prefix(ue::reflection::struct_of(*params), L"BackToExplorationOnLost")
			  : ue::reflection::Property{};
	ue::Frame* choice = m_reflected.frame(battle, L"OnRetryEncounterResponse");
	if (!back || back.class_name != L"BoolProperty" || choice == nullptr)
	{
		return false;
	}
	const auto* at = reinterpret_cast<const std::byte*>(battle) + params->offset + back.offset;
	if ((std::to_integer<std::uint8_t>(*at) & back.bool_mask) == 0)
	{
		return false;
	}
	choice->set<bool>(L"ShouldRetry", false);
	m_game_over.replaying();
	const Own own(m_own_choice);
	if (const auto called = choice->invoke(battle); !called)
	{
		warn_once(called.error());
		return false;
	}
	return true;
}

void BattleAdapter::send_reserve(bool send)
{
	UObject* battle = manager();
	if (ue::Frame* choice = m_reflected.frame(battle, L"OnReserveTeamResponse"))
	{
		choice->set<bool>(L"ShouldSendReserve", send);
		// Not sent, the screen stays for the host's retry prompt
		if (send)
		{
			m_game_over.replaying();
		}
		const Own own(m_own_choice);
		if (const auto called = choice->invoke(battle); !called)
		{
			warn_once(called.error());
		}
	}
}

void BattleAdapter::abandon()
{
	UObject* battle = manager();
	if (ue::Frame* choice = m_reflected.frame(battle, L"TriggerAbandonBattle"))
	{
		m_avatars.abandoned();
		const Own own(m_own_choice);
		if (const auto called = choice->invoke(battle); !called)
		{
			warn_once(called.error());
		}
	}
}

std::string BattleAdapter::enemy_name()
{
	UObject* boss = nullptr;
	UObject* lowest = nullptr;
	std::int32_t lowest_spot = 0;
	for (UObject* enemy : m_reflected.objects_field(manager(), L"Enemies"))
	{
		UObject* stats = m_reflected.object_field(enemy, L"AC_jRPG_CharacterStats");
		if (stats == nullptr)
		{
			continue;
		}
		if (m_reflected.read_bool(stats, L"IsBoss").value_or(false))
		{
			boss = stats;
			break;
		}
		const auto spot = m_reflected.read<std::int32_t>(enemy, L"BattleSpotIndex");
		if (spot && (lowest == nullptr || *spot < lowest_spot))
		{
			lowest = stats;
			lowest_spot = *spot;
		}
	}
	UObject* stats = boss != nullptr ? boss : lowest;
	const auto name
		= stats != nullptr ? m_reflected.read<ue::TextHeader>(stats, L"CharacterDisplayName") : std::nullopt;
	if (!name || name->data == nullptr)
	{
		return {};
	}
	return m_reflected.text(*name).value_or(std::string());
}

void BattleAdapter::on_end_flow(ue::Call& call)
{
	if (m_battle == nullptr)
	{
		return;
	}
	if (const std::uint8_t* result = call.param<std::uint8_t>(L"BattleEndResult"))
	{
		m_battle->ending(*result);
	}
}

void BattleAdapter::on_receive_damage(ue::Call& call)
{
	if (!active())
	{
		return;
	}
	UObject** builder_param = call.param<UObject*>(L"DamageBuilder");
	UObject* builder = builder_param != nullptr ? *builder_param : nullptr;
	const ue::reflection::Property* source = m_reflected.field(builder, L"DamageSource");
	UObject* from
		= source != nullptr ? at<UObject*>(reinterpret_cast<const std::byte*>(builder), source->offset) : nullptr;
	// The draws while the hit applies are counted by its source too: heroes' hits that land at once (jump counters)
	// come in another order on each machine
	m_hit_sources.emplace_back(&call, from != nullptr ? context_of(from) : NetId{});
	if (core::log::enabled(core::log::Level::trace))
	{
		core::log::trace("battle: {} receives damage: reason {}, from {}{}", who(ue::objects::outer_of(call.object())),
			m_reflected.read<std::uint8_t>(builder, L"DamageReason").value_or(0), who(from),
			m_in_keyframe ? ", in a hold point" : "");
	}
	if (m_in_keyframe)
	{
		return;
	}
	const auto id = id_of(ue::objects::outer_of(call.object()));
	if (!id || id->kind != Kind::character || m_battle->controls(*id) || builder == nullptr)
	{
		return;
	}
	// Only a hit a defense could meet: an attack or a skill of an AI character, not damage over time
	const auto reason = m_reflected.read<std::uint8_t>(builder, L"DamageReason");
	UObject* attacker = from != nullptr && !is_a(from, character_class) ? ue::objects::outer_of(from) : from;
	if ((reason == damage_skill_cast || reason == damage_attack) && attacker != nullptr
		&& is_a(attacker, character_class) && is_ai(attacker))
	{
		m_battle->outside_hold_point(*id);
	}
}

void BattleAdapter::on_received_damage(ue::Call& call)
{
	if (!m_hit_sources.empty() && m_hit_sources.back().first == &call)
	{
		m_hit_sources.pop_back();
	}
}

std::uint64_t BattleAdapter::site_of(UObject* function, std::uint32_t offset)
{
	const std::uint64_t key = ue::Weak::from(function).pack();
	auto it = m_function_hashes.find(key);
	if (it == m_function_hashes.end())
	{
		it = m_function_hashes.emplace(key, name_hash(ue::objects::path_of(function))).first;
	}
	net::Hasher hasher(it->second);
	hasher.value(offset);
	return hasher.digest();
}

NetId BattleAdapter::context_of(UObject* object)
{
	const std::uint64_t key = ue::Weak::from(object).pack();
	if (const auto it = m_contexts.find(key); it != m_contexts.end())
	{
		return it->second;
	}
	// The object, or the battle character that owns it: a component's or a spawned script's outer
	NetId context;
	UObject* candidate = object;
	for (int depth = 0; depth < 3 && candidate != nullptr; ++depth, candidate = ue::objects::outer_of(candidate))
	{
		if (is_a(candidate, character_class))
		{
			context = id_of(candidate).value_or(NetId{});
			break;
		}
	}
	m_contexts.emplace(key, context);
	return context;
}

const std::string& BattleAdapter::trace_text(UObject* object, std::string (*make)(BattleAdapter&, UObject*))
{
	const std::uint64_t key = ue::Weak::from(object).pack();
	auto it = m_trace_texts.find(key);
	if (it == m_trace_texts.end())
	{
		it = m_trace_texts.emplace(key, make(*this, object)).first;
	}
	return it->second;
}

void BattleAdapter::on_random(ue::Call& call)
{
	if (!active())
	{
		return;
	}
	const auto caller = call.caller();
	if (!caller)
	{
		return;
	}
	// Every random call of the battle comes here: its text is built only for the trace, its parts once
	if (core::log::enabled(core::log::Level::trace))
	{
		core::log::trace("battle: {} from {} at {} on {}",
			trace_text(call.function(),
				[](BattleAdapter&, UObject* function)
				{
					return core::text::to_utf8(ue::names::to_string(ue::objects::name_of(function)));
				}),
			trace_text(caller->function,
				[](BattleAdapter&, UObject* function)
				{
					return core::text::to_utf8(ue::objects::path_of(function));
				}),
			caller->offset,
			trace_text(caller->object,
				[](BattleAdapter& self, UObject* object)
				{
					return self.who(object);
				}));
	}
	const NetId source = m_hit_sources.empty() ? NetId{} : m_hit_sources.back().second;
	if (const auto seed = m_battle->draw(site_of(caller->function, caller->offset), context_of(caller->object), source))
	{
		ue::crt::seed(*seed);
	}
}

} // namespace e33::game
