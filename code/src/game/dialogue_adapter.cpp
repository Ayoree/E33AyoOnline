#include "dialogue_adapter.hpp"

#include "game_adapter.hpp"
#include "ue_access.hpp"

#include <e33/ue/build_check.hpp>
#include <e33/ue/frame.hpp>
#include <e33/ue/reflection.hpp>
#include <e33/ue/spawn.hpp>
#include <e33/ue/values.hpp>

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <span>

namespace e33::game
{

namespace
{

using access::warn_once;
using ue::UObject;

constexpr std::wstring_view system_class
	= L"/Game/Gameplay/DialogueSystem/BP_DialogueSystemComponent.BP_DialogueSystemComponent_C";
constexpr std::wstring_view overlay_class
	= L"/Game/UI/Widgets/DialogueSystem/WBP_DialogueOverlay.WBP_DialogueOverlay_C";
constexpr std::wstring_view question_class = L"/Game/Gameplay/GameActionsSystem/Question/"
											 L"BP_GameActionInstance_AskQuestion.BP_GameActionInstance_AskQuestion_C";
constexpr std::wstring_view interaction_system_class
	= L"/Game/Gameplay/Exploration/BP_InteractionSystem.BP_InteractionSystem_C";
// /Game/LevelTools/NPCs/BP_jRPG_NPC_Dialog, and the subclasses that override its OnInteractionRequested
constexpr std::wstring_view npc_class = L"BP_jRPG_NPC_Dialog_C";
constexpr std::wstring_view text_library = L"/Script/Engine.KismetTextLibrary";
constexpr std::wstring_view string_table_library = L"/Script/Engine.KismetStringTableLibrary";
// The game's own gender context
constexpr std::wstring_view gender_argument_name = L"PlayerCharacterGender";
constexpr std::uint8_t gender_argument_type = 5; // EFormatArgumentType::Gender
constexpr std::wstring_view controller_class
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_Controller_World.BP_jRPG_Controller_World_C";
constexpr std::wstring_view pause_input = L"InpActEvt_IA_UI_Menu_Pause_K2Node_EnhancedInputActionEvent_7";
constexpr std::wstring_view game_menu_input = L"InpActEvt_IA_UI_Menu_Game_K2Node_EnhancedInputActionEvent_8";
constexpr std::wstring_view cine_camera_actor_class = L"/Script/CinematicCamera.CineCameraActor";
constexpr std::wstring_view cine_camera_component_class = L"CineCameraComponent";
constexpr std::wstring_view camera_modifier_class = L"/Script/GameplayCameras.CameraAnimationCameraModifier";
constexpr std::wstring_view sound_class = L"SoundBase";
// The game's dialogue actor, whose begin play registers its listener with the voices' lipsync envelope preset
constexpr std::wstring_view dialogue_actor_class = L"/Game/Gameplay/DialogueSystem/BP_Dialogue.BP_Dialogue_C";
constexpr std::wstring_view system_library = L"/Script/Engine.KismetSystemLibrary";
constexpr std::wstring_view actor_class = L"/Script/Engine.Actor";
// FCameraAnimationParams: the struct's size, written back from a SceneAnimation at the same offsets
// read_camera_animations reads
constexpr std::size_t camera_animation_params_size = 0x48;
// EAttachmentRule::KeepRelative, EDetachmentRule::KeepWorld
constexpr std::byte attach_keep_relative{ 0 };
constexpr std::byte detach_keep_world{ 1 };
// FActiveCameraAnimationInfo: the element stride, the FCameraAnimationParams at 0x08 and the FCameraAnimationHandle (a
// u32) at 0x50
constexpr std::size_t active_animation_stride = 0x78;
constexpr std::size_t active_animation_params = 0x08;
constexpr std::size_t active_animation_handle = 0x50;
// UCineCameraComponent: SensorWidth and SensorHeight at the start of Filmback, ManualFocusDistance at +4 of
// FocusSettings
constexpr std::size_t focus_manual_distance = 0x4;
constexpr std::wstring_view handle_struct = L"SF_ReferenceCounterHandle";
// The counters assert on an empty debug name
constexpr std::wstring_view blocker_name = L"E33AyoOnline: watching a dialogue";
// The handle's FString debug name, after its GUID
constexpr std::size_t handle_name_offset = 0x10;
// ESlateVisibility
constexpr std::uint8_t collapsed = 1;
constexpr std::uint8_t hidden = 2;
constexpr std::uint8_t self_hit_test_invisible = 4;
// FS_Dialogue_AnimationParameters: the fields a line's animation replay reads
constexpr std::size_t anim_idle = 0x00; // E_NPC_Body_IdleType
constexpr std::size_t anim_facial = 0x01; // E_Expressions_Metahuman
constexpr std::size_t anim_facial_strength = 0x08; // double
constexpr std::size_t anim_head_direction = 0x10; // E_NPC_ForceHeadDirection
constexpr std::size_t anim_enable_look_at = 0x11; // bool
constexpr std::size_t anim_idle_override = 0x18; // FS_IdleNpcParameters
constexpr std::size_t anim_idle_override_size = 0x58;
constexpr std::size_t anim_body_override = 0x70; // TSoftObjectPtr<UAnimSequence>
constexpr std::size_t anim_eyes_look = 0xC0; // E_Facial_LookAt
// FS_IdleNpcParameters.IdleAnim at 0x00 (a hard UAnimSequence*): a valid custom idle
constexpr std::size_t idle_override_anim = 0x00;
constexpr std::uint8_t custom_idle_type = 12; // SetIdleType(12) for a custom idle
// The body animation as a DefaultSlot dynamic montage, with the game's blend settings
constexpr std::wstring_view anim_montage_class = L"/Script/Engine.AnimMontage";
constexpr std::wstring_view default_slot = L"DefaultSlot";
constexpr float dialogue_blend_time = 0.35f;
constexpr std::uint8_t dialogue_blend_option = 1; // EAlphaBlendOption
constexpr float dialogue_body_rate = 1.0f;
constexpr std::int32_t dialogue_body_loops = 1;
constexpr float dialogue_body_trigger = -1.0f; // the engine's default BlendOutTriggerTime
// FMontageBlendSettings: FAlphaBlendArgs Blend at 0x08; BlendTime at +0x08, BlendOption at +0x0C
constexpr std::size_t montage_blend_settings_size = 0x20;
constexpr std::size_t blend_time_offset = 0x10;
constexpr std::size_t blend_option_offset = 0x14;
// The talker's avatar animated as the talker's own pawn: the world character's NPC animation component, with its
// template's settings, and the hero face's anim class
constexpr std::wstring_view npc_anim_component_class
	= L"/Game/Characters/NPCs/Animations/BP_NPCAnimationComponent.BP_NPCAnimationComponent_C";
constexpr std::wstring_view hero_face_anim_class
	= L"/Game/MetaHumans/Common/Face/Face_AnimBP_HumanNPC.Face_AnimBP_HumanNPC_C";
constexpr std::uint8_t world_look_at_bone = 0; // E_LookAtEndBones::NewEnumerator0
// PlaySoundForCharacter sets it on each voice: its envelope follower feeds the dialogue actor's lipsync listener
constexpr std::wstring_view voice_sync_chain
	= L"/Game/Gameplay/DialogueSystem/Test/SEPC_VoiceSyncPresetChain.SEPC_VoiceSyncPresetChain";

std::wstring hook_path(std::wstring_view klass, std::wstring_view function)
{
	return std::wstring(klass) + L":" + std::wstring(function);
}

template<typename T> std::span<const std::byte> bytes_of(const T& value)
{
	return std::as_bytes(std::span(&value, 1));
}

// FCameraFilmbackSettings' first two floats (SensorWidth, SensorHeight); its third is the read-only aspect ratio
struct Filmback
{
	float sensor_width = 0;
	float sensor_height = 0;
	float sensor_aspect = 0;
};
static_assert(sizeof(Filmback) == 0xC);

// PlayAudioForCurrentSpeaker's line's voice (FRichDialogueLine's Sound_67_...): the asset's path, empty for none
std::string voice_of(const ue::Call& call)
{
	const ue::reflection::Property line
		= ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(call.function()), L"DialogueLine");
	const ue::UStruct* line_struct = ue::reflection::struct_of(line);
	const ue::reflection::Property sound
		= line_struct != nullptr ? ue::reflection::find_property_prefix(line_struct, L"Sound_") : line;
	const auto* bytes = static_cast<const std::byte*>(call.param_address(L"DialogueLine"));
	if (!line || !sound || sound.class_name != L"ObjectProperty" || bytes == nullptr)
	{
		warn_once("dialogue views: a line's voice cannot be read");
		return {};
	}
	UObject* asset = nullptr;
	std::memcpy(&asset, bytes + sound.offset, sizeof(asset));
	return asset != nullptr && !ue::objects::is_garbage(asset) ? core::text::to_utf8(ue::objects::path_of(asset))
															   : std::string();
}

// FCameraAnimationParams built from a SceneAnimation, laid out as read_camera_animations reads it.
std::array<std::byte, camera_animation_params_size> camera_animation_params(const SceneAnimation& a)
{
	std::array<std::byte, camera_animation_params_size> p{};
	const auto put_f = [&](std::size_t off, float v)
	{
		std::memcpy(p.data() + off, &v, sizeof(v));
	};
	put_f(0x00, a.play_rate);
	put_f(0x04, a.scale);
	p[0x08] = static_cast<std::byte>(a.ease_in_type);
	put_f(0x0C, a.ease_in_duration);
	p[0x10] = static_cast<std::byte>(a.ease_out_type);
	put_f(0x14, a.ease_out_duration);
	p[0x18] = static_cast<std::byte>(a.loop ? 1 : 0);
	const std::int32_t start_offset = a.start_offset;
	std::memcpy(p.data() + 0x1C, &start_offset, sizeof(start_offset));
	p[0x20] = static_cast<std::byte>(a.random_start ? 1 : 0);
	put_f(0x24, a.duration_override);
	p[0x28] = static_cast<std::byte>(a.play_space);
	const double rotation[3] = { a.user_play_space.pitch, a.user_play_space.yaw, a.user_play_space.roll };
	std::memcpy(p.data() + 0x30, rotation, sizeof(rotation));
	return p;
}

} // namespace

void DialogueAdapter::add_hooks(const AddHook& add)
{
	// A pre hook: the dialogue's script may reach its first line within the call
	add(hook_path(system_class, L"ActivateDialogue"),
		[this](ue::Call& call)
		{
			++m_activations;
			hide_native();
			UObject* const* dialogue = call.param<UObject*>(L"Dialogue");
			UObject* npc = dialogue != nullptr ? m_reflected.object_field(*dialogue, L"NPC") : nullptr;
			m_npc = ue::Weak::from(npc);
			m_dialogue = ue::Weak::from(dialogue != nullptr ? *dialogue : nullptr);
			m_scene_actors.clear();
			m_views->dialogue_started(npc_of(npc));
		},
		{});
	// A placed actor this machine's dialogue's own script hides or shows (the gardens' first duel hides Maelle's
	// run) joins its scene; the others' calls (the props, the condition checkers, the mod's) are not its script's
	add(hook_path(actor_class, L"SetActorHiddenInGame"), {},
		[this](ue::Call& call)
		{
			const auto caller = call.caller();
			UObject* const dialogue = m_dialogue.get();
			UObject* const actor = call.object();
			if (!caller || dialogue == nullptr || caller->object != dialogue || npc_of(actor).kind != Kind::placed)
			{
				return;
			}
			const bool known = std::ranges::any_of(m_scene_actors,
				[&](const ue::Weak& w)
				{
					return w.get() == actor;
				});
			if (!known && m_scene_actors.size() < max_scene_state_speakers)
			{
				m_scene_actors.push_back(ue::Weak::from(actor));
			}
		});
	// After its broadcasts, whose listeners may still write; unless another dialogue began within it
	add(
		hook_path(system_class, L"EndDialogue"),
		[this](ue::Call&)
		{
			m_ending.push_back(m_activations);
		},
		[this](ue::Call&)
		{
			if (m_ending.empty())
			{
				return;
			}
			const std::uint64_t began_at = m_ending.back();
			m_ending.pop_back();
			if (began_at == m_activations)
			{
				m_views->dialogue_ended();
			}
		});
	// A line's key is its text before the gender format, which has none
	add(hook_path(system_class, L"AddGenderContextToText"), {},
		[this](ue::Call& call)
		{
			const auto* before = static_cast<const ue::TextHeader*>(call.param_address(L"Text"));
			const auto* result = static_cast<const ue::TextHeader*>(call.param_address(L"EnrichedText"));
			if (before == nullptr || result == nullptr)
			{
				warn_once("dialogue views: a line's gender format cannot be read");
				m_formatted.reset();
				return;
			}
			m_formatted = Formatted{ ue::Text::copy_of(*before), ue::Text::copy_of(*result), gender_of(call.object()) };
		});
	// Either may begin a question here, which needs the overlay a watch shows
	add(hook_path(overlay_class, L"SetDialogueLines"),
		[this](ue::Call& call)
		{
			hide_native();
			++m_scene_line; // a line's voice belongs to this count
			const auto* line = static_cast<const ue::TextHeader*>(call.param_address(L"DialogueLine"));
			DialogueText said;
			DialogueView::Gender gender = DialogueView::Gender::none;
			const std::optional<Formatted> formatted = std::exchange(m_formatted, std::nullopt);
			if (line != nullptr && formatted && formatted->result && line->data == formatted->result.header().data)
			{
				said.text = text_of(line).value_or(std::string());
				read_key(formatted->before.header(), said);
				gender = formatted->gender;
			}
			else
			{
				said = keyed_text(line);
			}
			const DialogueText speaker
				= keyed_text(static_cast<const ue::TextHeader*>(call.param_address(L"CharacterName")));
			m_views->lines(speaker, said, gender);
		},
		{});
	add(hook_path(overlay_class, L"SetChoices"),
		[this](ue::Call& call)
		{
			hide_native();
			const auto* choices = static_cast<const ue::ArrayHeader*>(call.param_address(L"Choices"));
			m_views->choices(choices != nullptr ? texts_of(*choices) : std::vector<DialogueText>{});
		},
		{});
	// Pre hooks: the pick shows before the next line the choice leads to
	const auto choice_made = [this](ue::Call& call)
	{
		if (const std::int32_t* index = call.param<std::int32_t>(L"ChoiceIndex"))
		{
			m_views->choice_made(*index);
		}
	};
	add(hook_path(system_class, L"PlayAudioForCurrentSpeaker"),
		[this](ue::Call& call)
		{
			const std::string voice = voice_of(call);
			m_views->scene_voice(speaker_id(current_speaker_actor(call.object())), m_scene_line, voice);
		},
		{});
	// A line's animation on its speaker, every PlaySpeakerAnimation and ActionPlayAnimation reach it
	add(hook_path(system_class, L"PlayAnimation"),
		[this](ue::Call& call)
		{
			scene_animation(call);
		},
		{});
	add(hook_path(system_class, L"OnChoiceMade"), choice_made, {});
	add(hook_path(question_class, L"OnChoiceMade"), choice_made, {});

	const auto step_ended = [this](ue::Call&)
	{
		m_views->step_ended();
	};
	add(hook_path(system_class, L"OpenCharacterSelectorWindow"), {},
		[this](ue::Call&)
		{
			m_views->step_started(DialogueView::Step::characters);
		});
	add(hook_path(system_class, L"OnCharacterSelectionDone"), {}, step_ended);
	add(hook_path(system_class, L"OnCharacterSelectionCanceled"), {}, step_ended);
	add(hook_path(system_class, L"OpenMerchantWindow"), {},
		[this](ue::Call& call)
		{
			if (const bool* opened = call.param<bool>(L"IsOpened"); opened != nullptr && *opened)
			{
				m_views->step_started(DialogueView::Step::trading);
			}
		});
	add(hook_path(system_class, L"OnMerchantWindowClosed"), {}, step_ended);
	add(hook_path(system_class, L"ActionStartBattle"),
		[this](ue::Call&)
		{
			m_views->step_started(DialogueView::Step::battle);
		},
		{});
	add(hook_path(system_class, L"OnBattleFinished"), {}, step_ended);

	// The press on an NPC another player is talking to (the world hook handles chests)
	add(hook_path(interaction_system_class, L"OnInteract"),
		[this](ue::Call& call)
		{
			const ue::reflection::Property* active = m_reflected.field(call.object(), L"ActiveInteraction");
			if (active == nullptr || active->class_name != L"InterfaceProperty")
			{
				return;
			}
			// A script interface holds its object first
			UObject* object = nullptr;
			std::memcpy(&object, reinterpret_cast<const std::byte*>(call.object()) + active->offset, sizeof(object));
			if (object == nullptr || ue::objects::is_garbage(object) || !access::is_a(object, npc_class))
			{
				return;
			}
			if (m_views->press(npc_of(object)))
			{
				call.skip();
			}
		},
		{});

	// The pause input leaves a watch instead of pausing; the game menu does not open during one
	add(hook_path(controller_class, pause_input),
		[this](ue::Call& call)
		{
			if (m_views->watching() && !m_suspended)
			{
				call.skip();
				m_views->stop_watching();
			}
		},
		{});
	add(hook_path(controller_class, game_menu_input),
		[this](ue::Call& call)
		{
			if (m_views->watching() && !m_suspended)
			{
				call.skip();
			}
		},
		{});
}

void DialogueAdapter::tick(std::uint64_t now_us, bool in_battle)
{
	m_hidden_talker.reset();
	const auto talker = m_views->watching();
	if (!talker)
	{
		m_suspended = false;
		let_go(true);
		show_native(std::nullopt);
		return;
	}
	// The cinematic's and the battle's own cameras hold the view, and the player plays them
	m_suspended = in_battle || playing_cinematic();
	show_native(native_dialogue(m_views->watched(), m_suspended));
	if (m_suspended)
	{
		let_go(false);
		return;
	}
	block_input(true);
	block_interactions(true);
	// The scene: the watcher keeps its own view, speakers and voice until a scene state has arrived
	if (const auto scene = m_views->watched_scene())
	{
		apply_scene_camera(*scene);
		take_talker_avatar(*talker);
		apply_scene_speakers(*scene);
		apply_scene_voice(*scene, now_us);
		// The talker's avatar is hidden while the NPC does not spawn the talker's pawn, read from its copy here
		UObject* npc = m_views->watched() ? m_resolve(m_views->watched()->view.npc) : nullptr;
		if (npc != nullptr && !ue::objects::is_garbage(npc)
			&& !m_reflected.read_bool(npc, L"SpawnCurrentPlayerCharacter").value_or(true))
		{
			m_hidden_talker = talker;
		}
	}
	else
	{
		stop_camera_animations();
		give_view_back();
		m_shot.reset();
		stop_voice();
		stop_talking();
		m_voiced_scene = false;
	}
}

void DialogueAdapter::apply_scene_camera(const WatchedScene& scene)
{
	if (!m_shot || *m_shot != scene.shot)
	{
		apply_shot(scene.shot);
	}
	// Start the camera animations new since the last tick, stop those gone
	for (const SceneAnimation& animation : scene.animations)
	{
		if (!m_camera_animations.contains(animation.handle))
		{
			start_camera_animation(animation);
		}
	}
	std::vector<std::uint32_t> gone;
	for (const auto& [handle, bytes] : m_camera_animations)
	{
		if (std::ranges::none_of(scene.animations,
				[handle = handle](const SceneAnimation& a)
				{
					return a.handle == handle;
				}))
		{
			gone.push_back(handle);
		}
	}
	for (const std::uint32_t handle : gone)
	{
		stop_camera_animation(handle);
	}
}

void DialogueAdapter::apply_shot(const SceneShot& shot)
{
	if (shot.placement == SceneShot::Placement::own_view)
	{
		// The talker has no dialogue camera (the world map): the watcher keeps its own view
		give_view_back();
		m_shot = shot;
		return;
	}
	UObject* actor = ensure_camera_actor();
	if (actor == nullptr)
	{
		return; // retry next tick, m_shot left as it was
	}
	const bool world = shot.placement == SceneShot::Placement::world;
	UObject* owner = world ? nullptr : m_resolve(shot.owner);
	if (!world && (owner == nullptr || ue::objects::is_garbage(owner)))
	{
		// Its owner is not loaded here: the shot before it stays
		if (m_shot_missing != shot)
		{
			core::log::info("dialogue views: a watched shot's owner {} is not here", to_string(shot.owner));
			m_shot_missing = shot;
		}
		return;
	}
	attach_camera(actor, owner, shot.transform, world);
	set_lens(m_reflected.object_field(actor, L"CameraComponent"), shot.lens);
	take_view(actor);
	m_shot = shot;
}

ue::UObject* DialogueAdapter::ensure_camera_actor()
{
	if (m_camera_actor.valid())
	{
		return m_camera_actor.get();
	}
	UObject* controller = m_game.player_controller();
	if (controller == nullptr)
	{
		return nullptr;
	}
	UObject* klass = reinterpret_cast<UObject*>(ue::reflection::find_class(cine_camera_actor_class));
	const ue::spawn::Placement placement{};
	auto spawned = klass != nullptr ? ue::spawn::begin(controller, klass, placement)
									: std::unexpected(std::string("no CineCameraActor class"));
	if (spawned)
	{
		spawned = ue::spawn::finish(*spawned, placement);
	}
	if (!spawned)
	{
		warn_once("dialogue views: the watch's camera: " + spawned.error());
		return nullptr;
	}
	m_camera_actor = ue::Weak::from(*spawned);
	// The watcher's own screen, not a letterbox of the default aspect ratio
	(void)m_reflected.write_bool(
		m_reflected.object_field(*spawned, L"CameraComponent"), L"bConstrainAspectRatio", false);
	return *spawned;
}

void DialogueAdapter::set_lens(UObject* component, const SceneLens& lens)
{
	if (component == nullptr)
	{
		return;
	}
	if (!lens.cine)
	{
		(void)m_reflected.write<float>(component, L"FieldOfView", lens.fov);
		return;
	}
	(void)m_reflected.write<float>(component, L"CurrentFocalLength", lens.focal_length);
	(void)m_reflected.write<float>(component, L"CurrentAperture", lens.aperture);
	if (const ue::reflection::Property* filmback = m_reflected.field(component, L"Filmback"); filmback != nullptr)
	{
		auto* at = reinterpret_cast<std::byte*>(component) + filmback->offset;
		std::memcpy(at, &lens.sensor_width, sizeof(float));
		std::memcpy(at + sizeof(float), &lens.sensor_height, sizeof(float));
	}
	if (const ue::reflection::Property* settings = m_reflected.field(component, L"FocusSettings"); settings != nullptr)
	{
		std::memcpy(reinterpret_cast<std::byte*>(component) + settings->offset + focus_manual_distance,
			&lens.focus_distance, sizeof(float));
	}
}

void DialogueAdapter::attach_camera(UObject* actor, UObject* owner, const SceneTransform& transform, bool world)
{
	UObject* root = m_reflected.object_field(actor, L"RootComponent");
	const Vec location{ transform.location.x, transform.location.y, transform.location.z };
	const Vec rotation{ transform.rotation.pitch, transform.rotation.yaw, transform.rotation.roll };
	if (world)
	{
		// A dynamic speaker's camera (out of scope): detached from any owner, placed in the world
		if (ue::Frame* detach = root != nullptr ? m_reflected.frame(root, L"K2_DetachFromComponent") : nullptr)
		{
			const std::span rule = bytes_of(detach_keep_world);
			detach->set_raw(L"LocationRule", rule)
				.set_raw(L"RotationRule", rule)
				.set_raw(L"ScaleRule", rule)
				.set<bool>(L"bCallModify", false);
			(void)detach->invoke(root);
		}
		place(actor, location, rotation, true);
		return;
	}
	if (ue::Frame* attach = m_reflected.frame(actor, L"K2_AttachToActor"))
	{
		const std::span rule = bytes_of(attach_keep_relative);
		attach->set<UObject*>(L"ParentActor", owner)
			.set<ue::FName>(L"SocketName", ue::FName{})
			.set_raw(L"LocationRule", rule)
			.set_raw(L"RotationRule", rule)
			.set_raw(L"ScaleRule", rule)
			.set<bool>(L"bWeldSimulatedBodies", false);
		(void)attach->invoke(actor);
	}
	if (ue::Frame* set = root != nullptr ? m_reflected.frame(root, L"K2_SetRelativeLocationAndRotation") : nullptr)
	{
		set->set_struct(L"NewLocation", L"Vector", bytes_of(location))
			.set_struct(L"NewRotation", L"Rotator", bytes_of(rotation))
			.set<bool>(L"bSweep", false)
			.set<bool>(L"bTeleport", true);
		(void)set->invoke(root);
	}
}

void DialogueAdapter::take_view(UObject* actor)
{
	if (m_view_taken)
	{
		return;
	}
	UObject* controller = m_game.player_controller();
	ue::Frame* view = controller != nullptr ? m_reflected.frame(controller, L"SetViewTargetWithBlend") : nullptr;
	if (view == nullptr)
	{
		return;
	}
	view->set<UObject*>(L"NewViewTarget", actor).set<float>(L"BlendTime", 0.0f).set<bool>(L"bLockOutgoing", false);
	const auto called = view->invoke(controller);
	if (!called)
	{
		warn_once("dialogue views: " + called.error());
		return;
	}
	m_view_taken = true;
}

ue::UObject* DialogueAdapter::camera_modifier()
{
	UObject* controller = m_game.player_controller();
	ue::Frame* get
		= m_reflected.static_frame(camera_modifier_class, L"GetCameraAnimationCameraModifierFromPlayerController");
	if (get == nullptr || controller == nullptr)
	{
		return nullptr;
	}
	get->set<UObject*>(L"PlayerController", controller);
	if (!get->invoke_static())
	{
		return nullptr;
	}
	return get->get<UObject*>(L"ReturnValue").value_or(nullptr);
}

void DialogueAdapter::start_camera_animation(const SceneAnimation& animation)
{
	if (animation.sequence.empty())
	{
		return;
	}
	const std::wstring wide = core::text::to_wide(animation.sequence);
	UObject* sequence = ue::objects::find_object(wide);
	if (sequence == nullptr)
	{
		const std::size_t slash = wide.find_last_of(L'/');
		const std::size_t dot = wide.find(L'.', slash == std::wstring::npos ? 0 : slash);
		const std::wstring_view whole(wide);
		const auto loaded = dot != std::wstring::npos
								? ue::build_check::load_blocking(whole.substr(0, dot), whole.substr(dot + 1), false)
								: std::unexpected(std::string("not an asset's path"));
		if (!loaded)
		{
			core::log::warn(
				"dialogue views: the camera animation {} could not be loaded: {}", animation.sequence, loaded.error());
			return;
		}
		sequence = *loaded;
	}
	UObject* const modifier = camera_modifier();
	ue::Frame* play = modifier != nullptr ? m_reflected.frame(modifier, L"PlayCameraAnimation") : nullptr;
	if (play == nullptr)
	{
		warn_once("dialogue views: a watched camera animation cannot be played");
		return;
	}
	const auto params = camera_animation_params(animation);
	play->set<UObject*>(L"Sequence", sequence).set_raw(L"Params", params);
	if (const auto called = play->invoke(modifier); !called)
	{
		warn_once("dialogue views: " + called.error());
		return;
	}
	const auto handle = play->get_raw(L"ReturnValue");
	if (!handle)
	{
		warn_once("dialogue views: a watched camera animation's handle: " + handle.error());
		return;
	}
	m_camera_animations.insert_or_assign(animation.handle, std::vector<std::byte>(handle->begin(), handle->end()));
}

void DialogueAdapter::stop_camera_animation(std::uint32_t talker_handle)
{
	const auto found = m_camera_animations.find(talker_handle);
	if (found == m_camera_animations.end())
	{
		return;
	}
	UObject* const modifier = camera_modifier();
	if (ue::Frame* stop = modifier != nullptr ? m_reflected.frame(modifier, L"StopCameraAnimation") : nullptr)
	{
		stop->set_raw(L"Handle", found->second).set<bool>(L"bImmediate", true);
		(void)stop->invoke(modifier);
	}
	m_camera_animations.erase(found);
}

void DialogueAdapter::stop_camera_animations()
{
	if (m_camera_animations.empty())
	{
		return;
	}
	UObject* const modifier = camera_modifier();
	ue::Frame* stop = modifier != nullptr ? m_reflected.frame(modifier, L"StopCameraAnimation") : nullptr;
	for (const auto& [handle, bytes] : m_camera_animations)
	{
		if (stop != nullptr)
		{
			stop->set_raw(L"Handle", bytes).set<bool>(L"bImmediate", true);
			(void)stop->invoke(modifier);
		}
	}
	m_camera_animations.clear();
}

void DialogueAdapter::give_view_back()
{
	m_view_taken = false;
	UObject* actor = m_camera_actor.get();
	UObject* controller = actor != nullptr ? m_game.player_controller() : nullptr;
	ue::Frame* target = controller != nullptr ? m_reflected.frame(controller, L"GetViewTarget") : nullptr;
	if (target == nullptr || !target->invoke(controller)
		|| target->get<UObject*>(L"ReturnValue").value_or(nullptr) != actor)
	{
		return;
	}
	UObject* pawn = access::first_player(m_game.game_instance(), L"GetPlayerPawn");
	if (ue::Frame* view = pawn != nullptr ? m_reflected.frame(controller, L"SetViewTargetWithBlend") : nullptr)
	{
		view->set<UObject*>(L"NewViewTarget", pawn).set<float>(L"BlendTime", 0.0f).set<bool>(L"bLockOutgoing", false);
		(void)view->invoke(controller);
	}
}

void DialogueAdapter::place(UObject* actor, const Vec& location, const Vec& rotation, bool teleport)
{
	if (ue::Frame* set = m_reflected.frame(actor, L"K2_SetActorLocationAndRotation"))
	{
		set->set_struct(L"NewLocation", L"Vector", bytes_of(location))
			.set_struct(L"NewRotation", L"Rotator", bytes_of(rotation))
			.set<bool>(L"bSweep", false)
			.set<bool>(L"bTeleport", teleport);
		(void)set->invoke(actor);
	}
}

std::optional<DialogueAdapter::Vec> DialogueAdapter::vec_of(
	UObject* object, std::wstring_view function, std::wstring_view type)
{
	ue::Frame* get = object != nullptr ? m_reflected.frame(object, function) : nullptr;
	if (get == nullptr || !get->invoke(object))
	{
		return std::nullopt;
	}
	const auto bytes = get->get_struct(L"ReturnValue", type);
	if (!bytes || bytes->size() != sizeof(Vec))
	{
		return std::nullopt;
	}
	Vec out;
	std::memcpy(&out, bytes->data(), sizeof(out));
	return out;
}

SceneReads DialogueAdapter::read_scene()
{
	SceneReads reads;
	UObject* const system = m_reflected.object_field(m_game.world_controller(), L"BP_DialogueSystemComponent");
	UObject* const controller = m_game.player_controller();

	// The shot: the active dialogue camera component, else the talker's own view
	UObject* component = system != nullptr ? m_reflected.object_field(system, L"CurrentCameraComponent") : nullptr;
	if (component != nullptr
		&& (ue::objects::is_garbage(component) || !m_reflected.read_bool(component, L"bIsActive").value_or(false)))
	{
		component = nullptr;
	}
	UObject* target = nullptr;
	if (ue::Frame* get = controller != nullptr ? m_reflected.frame(controller, L"GetViewTarget") : nullptr;
		get != nullptr && get->invoke(controller))
	{
		target = get->get<UObject*>(L"ReturnValue").value_or(nullptr);
	}
	const std::uint64_t component_packed = ue::Weak::from(component).pack();
	const std::uint64_t target_packed = ue::Weak::from(target).pack();
	reads.shot_cut = component_packed != m_scene_component || target_packed != m_scene_target;
	m_scene_component = component_packed;
	m_scene_target = target_packed;
	reads.shot = component != nullptr ? read_shot(component) : SceneShot{};

	reads.animations = read_camera_animations();
	reads.speakers = read_scene_speakers(system);
	return reads;
}

SceneShot DialogueAdapter::read_shot(UObject* component)
{
	SceneShot shot;
	UObject* owner = nullptr;
	if (ue::Frame* get = m_reflected.frame(component, L"GetOwner"); get != nullptr && get->invoke(component))
	{
		owner = get->get<UObject*>(L"ReturnValue").value_or(nullptr);
	}
	UObject* const pawn = access::first_player(m_game.game_instance(), L"GetPlayerPawn");
	const NetId placed = npc_of(owner);
	if (owner != nullptr && owner == pawn)
	{
		shot.placement = SceneShot::Placement::owner;
		shot.owner = player_id(m_local ? m_local() : 0);
		shot.transform = component_relative(component);
	}
	else if (placed.kind == Kind::placed)
	{
		shot.placement = SceneShot::Placement::owner;
		shot.owner = placed;
		shot.transform = component_relative(component);
	}
	else
	{
		// A dynamic speaker's camera: no copy on the watcher, so a world transform
		shot.placement = SceneShot::Placement::world;
		if (const auto location = vec_of(component, L"K2_GetComponentLocation", L"Vector"))
		{
			shot.transform.location
				= { static_cast<float>(location->x), static_cast<float>(location->y), static_cast<float>(location->z) };
		}
		if (const auto rotation = vec_of(component, L"K2_GetComponentRotation", L"Rotator"))
		{
			shot.transform.rotation
				= { static_cast<float>(rotation->x), static_cast<float>(rotation->y), static_cast<float>(rotation->z) };
		}
	}
	shot.lens = read_lens(component);
	return shot;
}

SceneTransform DialogueAdapter::component_relative(UObject* component)
{
	SceneTransform t;
	if (const auto location = m_reflected.read<Vec>(component, L"RelativeLocation"))
	{
		t.location
			= { static_cast<float>(location->x), static_cast<float>(location->y), static_cast<float>(location->z) };
	}
	// FRotator: pitch, yaw, roll
	if (const auto rotation = m_reflected.read<Vec>(component, L"RelativeRotation"))
	{
		t.rotation
			= { static_cast<float>(rotation->x), static_cast<float>(rotation->y), static_cast<float>(rotation->z) };
	}
	return t;
}

SceneLens DialogueAdapter::read_lens(UObject* component)
{
	SceneLens lens;
	if (access::is_a(component, cine_camera_component_class))
	{
		lens.cine = true;
		lens.focal_length = m_reflected.read<float>(component, L"CurrentFocalLength").value_or(0.0f);
		lens.aperture = m_reflected.read<float>(component, L"CurrentAperture").value_or(0.0f);
		if (const auto filmback = m_reflected.read<Filmback>(component, L"Filmback"))
		{
			lens.sensor_width = filmback->sensor_width;
			lens.sensor_height = filmback->sensor_height;
		}
		if (const ue::reflection::Property* settings = m_reflected.field(component, L"FocusSettings");
			settings != nullptr)
		{
			std::memcpy(&lens.focus_distance,
				reinterpret_cast<const std::byte*>(component) + settings->offset + focus_manual_distance,
				sizeof(float));
		}
	}
	else
	{
		lens.cine = false;
		lens.fov = m_reflected.read<float>(component, L"FieldOfView").value_or(0.0f);
	}
	return lens;
}

std::vector<SceneAnimation> DialogueAdapter::read_camera_animations()
{
	std::vector<SceneAnimation> out;
	UObject* const modifier = camera_modifier();
	const ue::reflection::Property* list
		= modifier != nullptr ? m_reflected.field(modifier, L"ActiveAnimations") : nullptr;
	if (list == nullptr)
	{
		return out;
	}
	ue::ArrayHeader header{};
	std::memcpy(&header, reinterpret_cast<const std::byte*>(modifier) + list->offset, sizeof(header));
	const auto* data = static_cast<const std::byte*>(header.data);
	for (std::int32_t i = 0; data != nullptr && i < header.num && out.size() < max_scene_animations; ++i)
	{
		const std::byte* const elem = data + static_cast<std::size_t>(i) * active_animation_stride;
		UObject* sequence = nullptr;
		std::memcpy(&sequence, elem, sizeof(sequence));
		// A stopped animation's slot stays, reset with no sequence, for the next play: its handle indexes the array
		if (sequence == nullptr || ue::objects::is_garbage(sequence))
		{
			continue;
		}
		const std::byte* const p = elem + active_animation_params;
		SceneAnimation a;
		std::memcpy(&a.handle, elem + active_animation_handle, sizeof(a.handle));
		std::memcpy(&a.play_rate, p + 0x00, sizeof(float));
		std::memcpy(&a.scale, p + 0x04, sizeof(float));
		a.ease_in_type = std::to_integer<std::uint8_t>(p[0x08]);
		std::memcpy(&a.ease_in_duration, p + 0x0C, sizeof(float));
		a.ease_out_type = std::to_integer<std::uint8_t>(p[0x10]);
		std::memcpy(&a.ease_out_duration, p + 0x14, sizeof(float));
		a.loop = std::to_integer<std::uint8_t>(p[0x18]) != 0;
		std::memcpy(&a.start_offset, p + 0x1C, sizeof(std::int32_t));
		a.random_start = std::to_integer<std::uint8_t>(p[0x20]) != 0;
		std::memcpy(&a.duration_override, p + 0x24, sizeof(float));
		a.play_space = std::to_integer<std::uint8_t>(p[0x28]);
		double user_rotation[3] = {};
		std::memcpy(user_rotation, p + 0x30, sizeof(user_rotation));
		a.user_play_space = { static_cast<float>(user_rotation[0]), static_cast<float>(user_rotation[1]),
			static_cast<float>(user_rotation[2]) };
		a.sequence = core::text::to_utf8(ue::objects::path_of(sequence));
		if (a.sequence.size() > max_scene_sequence)
		{
			a.sequence.resize(max_scene_sequence);
		}
		out.push_back(std::move(a));
	}
	return out;
}

std::vector<SceneStateSpeaker> DialogueAdapter::read_scene_speakers(UObject* system)
{
	std::vector<SceneStateSpeaker> out;
	UObject* const pawn = access::first_player(m_game.game_instance(), L"GetPlayerPawn");
	std::vector<UObject*> actors = m_reflected.objects_field(system, L"AllSpeakerActors");
	actors.insert(actors.begin(), m_npc.get());
	for (const ue::Weak& touched : m_scene_actors)
	{
		actors.push_back(touched.get());
	}
	for (UObject* actor : actors)
	{
		if (actor == nullptr || actor == pawn || ue::objects::is_garbage(actor)
			|| out.size() == max_scene_state_speakers)
		{
			continue;
		}
		const NetId id = npc_of(actor);
		if (id.kind != Kind::placed || std::ranges::contains(out, id, &SceneStateSpeaker::id))
		{
			continue;
		}
		const auto location = vec_of(actor, L"K2_GetActorLocation", L"Vector");
		const auto rotation = vec_of(actor, L"K2_GetActorRotation", L"Rotator");
		if (!location || !rotation)
		{
			continue;
		}
		SceneStateSpeaker sp;
		sp.id = id;
		sp.transform.location
			= { static_cast<float>(location->x), static_cast<float>(location->y), static_cast<float>(location->z) };
		sp.transform.rotation
			= { static_cast<float>(rotation->x), static_cast<float>(rotation->y), static_cast<float>(rotation->z) };
		sp.hidden = m_reflected.read_bool(actor, L"bHidden").value_or(false);
		sp.visible = root_visible(actor);
		out.push_back(std::move(sp));
	}
	return out;
}

void DialogueAdapter::scene_animation(const ue::Call& call)
{
	const ue::reflection::Property param
		= ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(call.function()), L"AnimationParameters");
	const auto* value = static_cast<const std::byte*>(call.param_address(L"AnimationParameters"));
	if (!param || value == nullptr)
	{
		warn_once("dialogue views: a line's animation parameters cannot be read");
		return;
	}
	UObject* const* character = call.param<UObject*>(L"Character");
	const NetId speaker = speaker_id(character != nullptr ? speaker_actor(call.object(), *character) : nullptr);
	if (speaker.kind != Kind::placed && speaker.kind != Kind::player)
	{
		return; // a dynamic speaker has no copy on the watcher (out of scope)
	}
	auto bytes = ue::values::encode(param, value);
	if (!bytes)
	{
		warn_once("dialogue views: a line's animation parameters: " + bytes.error());
		return;
	}
	m_views->scene_line_animation(speaker, std::move(*bytes));
}

UObject* DialogueAdapter::speaker_actor(UObject* system, UObject* character)
{
	ue::Frame* get = system != nullptr ? m_reflected.frame(system, L"GetSpeaker") : nullptr;
	if (get == nullptr)
	{
		return nullptr;
	}
	get->set<UObject*>(L"Character", character);
	if (!get->invoke(system))
	{
		return nullptr;
	}
	return get->get<UObject*>(L"Actor").value_or(nullptr);
}

UObject* DialogueAdapter::current_speaker_actor(UObject* system)
{
	ue::Frame* get = system != nullptr ? m_reflected.frame(system, L"GetCurrentSpeakerActor") : nullptr;
	if (get == nullptr || !get->invoke(system))
	{
		return nullptr;
	}
	return get->get<UObject*>(L"CurrentSpeakerActor").value_or(nullptr);
}

NetId DialogueAdapter::speaker_id(UObject* actor)
{
	if (actor == nullptr || ue::objects::is_garbage(actor))
	{
		return {};
	}
	if (actor == access::first_player(m_game.game_instance(), L"GetPlayerPawn"))
	{
		return player_id(m_local ? m_local() : 0);
	}
	return npc_of(actor);
}

void DialogueAdapter::let_go(bool destroy)
{
	stop_camera_animations();
	m_shot.reset();
	m_shot_missing.reset();
	give_view_back();
	block_input(false);
	block_interactions(false);
	stop_voice();
	stop_talking();
	m_voiced_scene = false;
	speakers_back();
	if (destroy && m_camera_actor.valid())
	{
		ue::spawn::destroy(m_camera_actor.get());
		m_camera_actor = {};
	}
	if (m_envelope_source.valid())
	{
		ue::spawn::destroy(m_envelope_source.get());
		m_envelope_source = {};
	}
}

void DialogueAdapter::block_input(bool on)
{
	if (on == m_input.taken)
	{
		return;
	}
	// Movement and camera, as a dialogue with its cameras locks them
	constexpr std::array affect{ std::byte{ 1 }, std::byte{ 1 } };
	const auto set = [&](ue::Frame& frame)
	{
		frame.set_struct(L"Parameters", L"S_InputLockParameters", affect);
		if (on)
		{
			frame.set_string(L"DebugName", blocker_name);
		}
	};
	// Each lock change refreshes the input contexts, so the menu's is kept before the lock and let go before its end
	if (on)
	{
		keep_menu_input(true);
		UObject* lock = m_reflected.object_field(m_game.world_controller(), L"BP_InputLockComponent");
		take_blocker(lock, L"AddInputLock", L"InputLockBlocker", m_input, set);
		if (!m_input.taken)
		{
			keep_menu_input(false);
		}
	}
	else
	{
		keep_menu_input(false);
		release_blocker(L"RemoveInputLock", L"InputLockBlocker", m_input, set);
	}
}

void DialogueAdapter::keep_menu_input(bool on)
{
	// Under a movement lock the input context component drops the menu's mapping, the pause input with it
	const auto keep = [&](UObject* contexts, bool kept)
	{
		ue::Frame* call = m_reflected.frame(contexts, L"SetIgnoreMovementInputLockForUI");
		if (call == nullptr)
		{
			warn_once("dialogue views: the menu's input cannot be kept during a watch");
			return false;
		}
		call->set<bool>(L"Ignore", kept);
		const auto called = call->invoke(contexts);
		if (!called)
		{
			warn_once("dialogue views: " + called.error());
		}
		return called.has_value();
	};
	if (!on)
	{
		if (UObject* contexts = m_menu_input.get())
		{
			(void)keep(contexts, false);
		}
		m_menu_input = {};
		return;
	}
	UObject* contexts = m_reflected.object_field(m_game.world_controller(), L"BP_InputContextComponent");
	// Kept already by the game's own owner, which also lets it go
	if (m_menu_input.valid() || contexts == nullptr
		|| m_reflected.read_bool(contexts, L"IgnoreMovementInputLockForUI").value_or(true))
	{
		return;
	}
	if (keep(contexts, true))
	{
		m_menu_input = ue::Weak::from(contexts);
	}
}

void DialogueAdapter::block_interactions(bool on)
{
	if (on == m_interactions.taken)
	{
		return;
	}
	const auto set = [&](ue::Frame& frame)
	{
		frame.set<bool>(L"Enabled", !on).set_string(L"DebugName", blocker_name);
	};
	if (on)
	{
		UObject* system = m_reflected.object_field(m_game.world_controller(), L"BP_InteractionSystem");
		take_blocker(system, L"SetInteractionsEnabled", L"BlockerReferenceHandle", m_interactions, set);
	}
	else
	{
		release_blocker(L"SetInteractionsEnabled", L"BlockerReferenceHandle", m_interactions, set);
	}
}

void DialogueAdapter::take_blocker(UObject* owner, std::wstring_view function, std::wstring_view parameter,
	Blocker& blocker, const std::function<void(ue::Frame&)>& set)
{
	if (owner != nullptr && call_with_blocker(owner, function, parameter, blocker, set))
	{
		blocker.owner = ue::Weak::from(owner);
		blocker.taken = true;
	}
	else
	{
		free_blocker(blocker);
	}
}

void DialogueAdapter::release_blocker(std::wstring_view function, std::wstring_view parameter, Blocker& blocker,
	const std::function<void(ue::Frame&)>& set)
{
	// An owner gone with its world took its counter along
	if (UObject* owner = blocker.owner.get())
	{
		(void)call_with_blocker(owner, function, parameter, blocker, set);
	}
	free_blocker(blocker);
}

bool DialogueAdapter::call_with_blocker(UObject* owner, std::wstring_view function, std::wstring_view parameter,
	Blocker& blocker, const std::function<void(ue::Frame&)>& set)
{
	ue::Frame* call = m_reflected.frame(owner, function);
	if (call == nullptr)
	{
		return false;
	}
	set(*call);
	call->set_struct(parameter, handle_struct, blocker.bytes);
	const auto called = call->invoke(owner);
	// What the counter left in the handle is the blocker's now; the cached frame keeps no alias of its name
	if (const auto left = call->get_struct(parameter, handle_struct); left && left->size() == blocker.bytes.size())
	{
		std::memcpy(blocker.bytes.data(), left->data(), blocker.bytes.size());
	}
	call->clear(parameter);
	if (!called)
	{
		warn_once("dialogue views: " + called.error());
	}
	return called.has_value();
}

void DialogueAdapter::free_blocker(Blocker& blocker) noexcept
{
	void* name = nullptr;
	std::memcpy(&name, blocker.bytes.data() + handle_name_offset, sizeof(name));
	ue::memory::free(name);
	blocker = {};
}

bool DialogueAdapter::playing_cinematic()
{
	UObject* system = m_reflected.object_field(m_game.world_controller(), L"BP_CinematicSystem");
	return m_reflected.read_bool(system, L"IsPlayingCinematic").value_or(false);
}

void DialogueAdapter::apply_scene_voice(const WatchedScene& scene, std::uint64_t now_us)
{
	// The talking idle stops once the sound's time has passed, as UpdateSpeakerTalkingAnimation stops it on the talker
	if (m_talking.valid() && now_us >= m_talking_until)
	{
		stop_talking();
	}
	pass_envelope();
	if (!m_voiced_scene)
	{
		// The scene's first appearance: the line voiced last is already under way, so it is not replayed
		m_voice_line = scene.voice.line;
		m_voiced_scene = true;
		return;
	}
	if (scene.voice.line == m_voice_line)
	{
		return;
	}
	m_voice_line = scene.voice.line;
	play_scene_voice(scene.voice, now_us);
}

void DialogueAdapter::play_scene_voice(const SceneVoice& voice, std::uint64_t now_us)
{
	stop_voice();
	stop_talking();
	if (voice.sound.empty())
	{
		return; // a line with no voice stops the last and plays none
	}
	UObject* const sound = load_sound(voice.sound);
	if (sound == nullptr)
	{
		return;
	}
	UObject* const actor = voice_speaker(voice.speaker);
	UObject* const component = npc_anim_component(actor);
	// Its listener is registered before the voice's envelope follower starts
	if (component != nullptr)
	{
		(void)ensure_envelope_source();
	}
	if (actor != nullptr && has_dialogue_audio(actor))
	{
		play_for_character(sound, actor);
	}
	else
	{
		// The talker's avatar has no dialogue audio: its lines are 2D by design, its mouth fed as the game feeds one
		if (actor == nullptr)
		{
			core::log::info("dialogue views: a watched line's voice plays in 2D: its speaker {} is not here",
				to_string(voice.speaker));
		}
		if (component != nullptr)
		{
			with_voice_sync(sound);
		}
		play_voice_2d(sound);
	}
	// The speaker talks for the sound's time, as the talker's UpdateSpeakerTalkingAnimation does
	if (component != nullptr)
	{
		set_talking(component, true);
		m_talking = ue::Weak::from(component);
		m_talking_until = now_us + sound_duration_us(sound);
	}
}

void DialogueAdapter::with_voice_sync(UObject* sound)
{
	UObject* const chain = ue::objects::find_object(voice_sync_chain);
	if (chain == nullptr || !m_reflected.write<UObject*>(sound, L"SourceEffectChain", chain))
	{
		warn_once("dialogue views: the talker's avatar's voice cannot feed its lipsync");
	}
}

ue::UObject* DialogueAdapter::ensure_envelope_source()
{
	if (m_envelope_source.valid())
	{
		return m_envelope_source.get();
	}
	// Its begin play asserts an initiator NPC
	UObject* const npc = m_views->watched() ? m_resolve(m_views->watched()->view.npc) : nullptr;
	UObject* const controller = m_game.player_controller();
	if (npc == nullptr || ue::objects::is_garbage(npc) || controller == nullptr)
	{
		return nullptr;
	}
	UObject* klass = reinterpret_cast<UObject*>(ue::reflection::find_class(dialogue_actor_class));
	const ue::spawn::Placement placement{};
	auto spawned = klass != nullptr ? ue::spawn::begin(controller, klass, placement)
									: std::unexpected(std::string("no BP_Dialogue class"));
	if (spawned)
	{
		(void)m_reflected.write<UObject*>(*spawned, L"NPC", npc);
		spawned = ue::spawn::finish(*spawned, placement);
	}
	if (!spawned)
	{
		warn_once("dialogue views: the watch's lipsync: " + spawned.error());
		return nullptr;
	}
	m_envelope_source = ue::Weak::from(*spawned);
	return *spawned;
}

void DialogueAdapter::pass_envelope()
{
	UObject* const component = m_talking.get();
	if (component == nullptr)
	{
		return;
	}
	UObject* const system = m_reflected.object_field(m_game.world_controller(), L"BP_DialogueSystemComponent");
	const auto envelope = system != nullptr ? m_reflected.read<double>(system, L"EnvelopeValue") : std::nullopt;
	ue::Frame* update = envelope ? m_reflected.frame(component, L"UpdateEnvelopeVolume") : nullptr;
	if (update == nullptr)
	{
		return;
	}
	update->set<double>(L"SoundWaveVolume", *envelope);
	if (const auto called = update->invoke(component); !called)
	{
		warn_once("dialogue views: a speaker's lipsync: " + called.error());
	}
}

ue::UObject* DialogueAdapter::voice_speaker(NetId speaker)
{
	if (speaker.kind == Kind::none)
	{
		return nullptr;
	}
	UObject* const actor = m_resolve(speaker);
	return actor != nullptr && !ue::objects::is_garbage(actor) ? actor : nullptr;
}

bool DialogueAdapter::has_dialogue_audio(UObject* actor)
{
	const ue::UClass* klass = actor != nullptr ? ue::objects::class_of(actor) : nullptr;
	return klass != nullptr && ue::reflection::find_function(klass, L"BPI_GetDialogueAudioComponent") != nullptr;
}

ue::UObject* DialogueAdapter::load_sound(const std::string& path)
{
	const std::wstring wide = core::text::to_wide(path);
	UObject* sound = ue::objects::find_object(wide);
	if (sound == nullptr)
	{
		// "/Game/A/VO_Line.VO_Line" is the package "/Game/A/VO_Line" and its asset
		const std::size_t slash = wide.find_last_of(L'/');
		const std::size_t dot = wide.find(L'.', slash == std::wstring::npos ? 0 : slash);
		const std::wstring_view whole(wide);
		const auto loaded = dot != std::wstring::npos
								? ue::build_check::load_blocking(whole.substr(0, dot), whole.substr(dot + 1), false)
								: std::unexpected(std::string("not an asset's path"));
		if (!loaded)
		{
			core::log::warn("dialogue views: the voice {} could not be loaded: {}", path, loaded.error());
			return nullptr;
		}
		sound = *loaded;
	}
	return access::is_a(sound, sound_class) ? sound : nullptr;
}

void DialogueAdapter::play_for_character(UObject* sound, UObject* actor)
{
	UObject* system = m_reflected.object_field(m_game.world_controller(), L"BP_DialogueSystemComponent");
	ue::Frame* play = system != nullptr ? m_reflected.frame(system, L"PlaySoundForCharacter") : nullptr;
	if (play == nullptr)
	{
		warn_once("dialogue views: a watched line's voice cannot be played for its speaker");
		return;
	}
	play->set<UObject*>(L"Sound", sound).set<UObject*>(L"Actor", actor);
	if (const auto called = play->invoke(system); !called)
	{
		warn_once("dialogue views: " + called.error());
	}
}

void DialogueAdapter::play_voice_2d(UObject* sound)
{
	ue::Frame* spawn = m_reflected.static_frame(access::gameplay_statics, L"SpawnSound2D");
	UObject* controller = m_game.player_controller();
	if (spawn == nullptr || controller == nullptr)
	{
		warn_once("dialogue views: a watched line's voice cannot be played");
		return;
	}
	// The sound's own class and concurrency, so the player's voice volume applies
	spawn->set<UObject*>(L"WorldContextObject", controller)
		.set<UObject*>(L"Sound", sound)
		.set<float>(L"VolumeMultiplier", 1.0f)
		.set<float>(L"PitchMultiplier", 1.0f)
		.set<float>(L"StartTime", 0.0f)
		.set<UObject*>(L"ConcurrencySettings", nullptr)
		.set<bool>(L"bPersistAcrossLevelTransition", false)
		.set<bool>(L"bAutoDestroy", true);
	const auto called = spawn->invoke_static();
	if (!called)
	{
		warn_once("dialogue views: " + called.error());
		return;
	}
	m_voice = ue::Weak::from(spawn->get<UObject*>(L"ReturnValue").value_or(nullptr));
}

void DialogueAdapter::stop_voice()
{
	UObject* voice = m_voice.get();
	m_voice = {};
	if (ue::Frame* stop = voice != nullptr ? m_reflected.frame(voice, L"Stop") : nullptr)
	{
		(void)stop->invoke(voice);
	}
}

void DialogueAdapter::set_talking(UObject* component, bool on)
{
	if (ue::Frame* call = component != nullptr ? m_reflected.frame(component, L"SetIsTalking") : nullptr)
	{
		call->set<bool>(L"IsTalking", on);
		if (const auto called = call->invoke(component); !called)
		{
			warn_once("dialogue views: a speaker's talking: " + called.error());
		}
	}
}

void DialogueAdapter::stop_talking()
{
	if (UObject* component = m_talking.get())
	{
		set_talking(component, false);
	}
	m_talking = {};
}

std::uint64_t DialogueAdapter::sound_duration_us(UObject* sound)
{
	const float duration = m_reflected.read<float>(sound, L"Duration").value_or(0.0f);
	return duration > 0 && std::isfinite(duration) ? static_cast<std::uint64_t>(duration * 1'000'000.0f) : 0;
}

void DialogueAdapter::apply_scene_speakers(const WatchedScene& scene)
{
	const NetId npc_id = m_views->watched() ? m_views->watched()->view.npc : NetId{};
	for (const SceneStateSpeaker& sp : scene.speakers)
	{
		if (sp.id.kind == Kind::player)
		{
			apply_talker_pawn_line(sp); // the talker's own pawn: its line on its avatar, no take or place
			continue;
		}
		if (sp.id.kind != Kind::placed)
		{
			continue;
		}
		auto it = m_speakers.find(sp.id);
		// One unloaded since: what it stood at went with it, so take it anew once it loads
		if (it != m_speakers.end() && !it->second.actor.valid())
		{
			m_speakers.erase(it);
			it = m_speakers.end();
		}
		if (it == m_speakers.end())
		{
			take_speaker(sp.id, sp, sp.id == npc_id);
			continue;
		}
		Speaker& s = it->second;
		UObject* const actor = s.actor.get();
		if (actor == nullptr)
		{
			continue;
		}
		// Hidden or shown by this game meanwhile (a condition checker at a shared story change): its own state to
		// restore
		if (const bool game_hidden = m_reflected.read_bool(actor, L"bHidden").value_or(s.watch_hidden);
			game_hidden != s.watch_hidden)
		{
			s.hidden = game_hidden;
		}
		// A hide or a show applies at once; a transform change (a jump or a rest) only when the copy stands away
		// from it, so a walking speaker is left to its animation
		if (sp.hidden != s.watch_hidden)
		{
			set_hidden(actor, sp.hidden);
			s.watch_hidden = sp.hidden;
		}
		if (sp.visible != s.watch_visible)
		{
			set_root_visible(actor, sp.visible);
			s.watch_visible = sp.visible;
		}
		if (sp.transform != s.placed)
		{
			if (copy_far(actor, sp.transform))
			{
				place(actor, { sp.transform.location.x, sp.transform.location.y, sp.transform.location.z },
					{ sp.transform.rotation.pitch, sp.transform.rotation.yaw, sp.transform.rotation.roll }, true);
			}
			s.placed = sp.transform;
		}
		// A fresh line event: the whole animation, its body montage too (a line walking its speaker by root motion)
		if (sp.line != s.line)
		{
			apply_line_animation(actor, sp.line, true);
			s.line = sp.line;
		}
	}
}

void DialogueAdapter::take_speaker(NetId id, const SceneStateSpeaker& speaker, bool is_npc)
{
	UObject* const actor = m_resolve(id);
	if (actor == nullptr || ue::objects::is_garbage(actor))
	{
		return; // not loaded here: a late speaker is taken when its copy loads
	}
	const auto location = vec_of(actor, L"K2_GetActorLocation", L"Vector");
	const auto rotation = vec_of(actor, L"K2_GetActorRotation", L"Rotator");
	if (!location || !rotation)
	{
		warn_once("dialogue views: a watched speaker cannot be placed");
		return;
	}
	Speaker s;
	s.actor = ue::Weak::from(actor);
	s.location = *location;
	s.rotation = *rotation;
	s.hidden = m_reflected.read_bool(actor, L"bHidden").value_or(false);
	s.is_npc = is_npc;
	// The dialogue's start as the talker's game made it
	if (is_npc)
	{
		take_npc(actor);
	}
	dialogue_setup(camera_controller(actor), true);
	set_in_dialogue(npc_anim_component(actor), true);
	// Placed where the talker has it; an actor already there (one the script only hid) is not moved
	if (copy_far(actor, speaker.transform))
	{
		place(actor, { speaker.transform.location.x, speaker.transform.location.y, speaker.transform.location.z },
			{ speaker.transform.rotation.pitch, speaker.transform.rotation.yaw, speaker.transform.rotation.roll },
			true);
	}
	set_hidden(actor, speaker.hidden);
	// The root shown or hidden as the talker's script left it (the gardens' first duel shows its NPC so)
	if (root_visible(actor) != speaker.visible)
	{
		set_root_visible(actor, speaker.visible);
	}
	s.placed = speaker.transform;
	s.watch_hidden = speaker.hidden;
	s.watch_visible = speaker.visible;
	// The last line applied without its body: a montage under way is not replayed
	apply_line_animation(actor, speaker.line, false);
	s.line = speaker.line;
	m_speakers.emplace(id, std::move(s));
}

void DialogueAdapter::apply_talker_pawn_line(const SceneStateSpeaker& speaker)
{
	if (speaker.line == m_talker_line)
	{
		return;
	}
	UObject* const avatar = m_resolve(speaker.id);
	if (avatar == nullptr || ue::objects::is_garbage(avatar))
	{
		return; // the avatar is not loaded here yet: its line is taken when it loads
	}
	// Without its body when the avatar first takes a line here (a take), with it on a fresh line
	apply_line_animation(avatar, speaker.line, !m_talker_line.empty(), npc_anim_component(avatar) == nullptr);
	m_talker_line = speaker.line;
}

void DialogueAdapter::take_talker_avatar(net::PlayerId talker)
{
	UObject* const avatar = m_resolve(player_id(talker));
	if (avatar == nullptr || ue::objects::is_garbage(avatar))
	{
		return; // not loaded here yet: taken when it loads
	}
	if (m_talker_avatar.actor.get() != avatar)
	{
		talker_avatar_back();
		m_talker_avatar = TalkerAvatar{};
		m_talker_avatar.actor = ue::Weak::from(avatar);
		m_talker_line.clear(); // the new avatar takes the line anew, without its body
	}
	if (!m_talker_avatar.taken)
	{
		// Once per watch: what fails here fails again
		m_talker_avatar.taken = true;
		set_up_talker_avatar(avatar);
	}
	// It looks at this machine's copy of the NPC, as PrepareInteractingCharacterForDialogue makes the talker's own look
	// at the NPC; the copy may load only later in the watch, or unload and load anew
	UObject* const component = m_talker_avatar.component.get();
	UObject* npc = m_views->watched() ? m_resolve(m_views->watched()->view.npc) : nullptr;
	if (npc != nullptr && ue::objects::is_garbage(npc))
	{
		npc = nullptr;
	}
	if (component != nullptr && npc != nullptr && npc != m_talker_avatar.npc.get())
	{
		set_interacting_npc(component, npc);
		m_talker_avatar.npc = ue::Weak::from(npc);
	}
}

void DialogueAdapter::set_up_talker_avatar(UObject* avatar)
{
	UObject* const component = ensure_npc_anim_component(avatar);
	m_talker_avatar.component = ue::Weak::from(component);
	if (component == nullptr)
	{
		return;
	}
	// As PrepareInteractingCharacterForDialogue sets the talker's own: its body takes its dialogue animation graph
	set_in_dialogue(component, true);
	// The face that reads the component's expression, talking and envelope; its anim instance, made anew, finds it
	UObject* const face = m_reflected.object_field(avatar, L"Face");
	UObject* const hero_face = reinterpret_cast<UObject*>(m_reflected.load_class(std::wstring(hero_face_anim_class)));
	const auto own_class = face != nullptr ? m_reflected.read<UObject*>(face, L"AnimClass") : std::nullopt;
	if (face == nullptr || hero_face == nullptr || !own_class)
	{
		warn_once("dialogue views: the talker's avatar's face cannot be given the hero's");
	}
	else if (*own_class != hero_face)
	{
		m_talker_avatar.face = ue::Weak::from(face);
		m_talker_avatar.face_class = ue::Weak::from(*own_class);
		set_anim_class(face, hero_face);
	}
	UObject* const anim = m_reflected.object_field(m_reflected.object_field(avatar, L"Mesh"), L"AnimScriptInstance");
	if (anim != nullptr && !m_reflected.read_bool(anim, L"HasDialogueABP").value_or(false))
	{
		core::log::info("dialogue views: the talker's avatar has no dialogue animation graph: its body keeps its idle");
	}
}

UObject* DialogueAdapter::ensure_npc_anim_component(UObject* avatar)
{
	UObject* const klass = reinterpret_cast<UObject*>(m_reflected.load_class(std::wstring(npc_anim_component_class)));
	ue::Frame* find = m_reflected.frame(avatar, L"GetComponentByClass");
	ue::Frame* add = m_reflected.frame(avatar, L"AddComponentByClass");
	ue::Frame* finish = m_reflected.frame(avatar, L"FinishAddComponent");
	if (klass == nullptr || find == nullptr || add == nullptr || finish == nullptr)
	{
		warn_once("dialogue views: the talker's avatar cannot be given an NPC animation component");
		return nullptr;
	}
	// One an earlier watch gave it: the game's readers take the first of the class
	find->set<UObject*>(L"ComponentClass", klass);
	if (UObject* had = find->invoke(avatar) ? find->get<UObject*>(L"ReturnValue").value_or(nullptr) : nullptr;
		had != nullptr && !ue::objects::is_garbage(had))
	{
		return had;
	}
	using Transform = std::array<double, 12>; // rotation (x, y, z, w), translation and scale, each padded to four
	constexpr Transform identity{ 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 1, 0 };
	add->set<UObject*>(L"Class", klass)
		.set<bool>(L"bManualAttachment", false)
		.set_struct(L"RelativeTransform", L"Transform", bytes_of(identity))
		.set<bool>(L"bDeferredFinish", true);
	const auto added = add->invoke(avatar);
	UObject* const component = added ? add->get<UObject*>(L"ReturnValue").value_or(nullptr) : nullptr;
	if (component == nullptr)
	{
		warn_once("dialogue views: the talker's avatar's NPC animation component: "
				  + (added ? std::string("none made") : added.error()));
		return nullptr;
	}
	// The world character's component template's settings, where they differ from the class's
	const ue::reflection::Property* idle = m_reflected.field(component, L"IdleOverride");
	const bool set = idle != nullptr && m_reflected.write_bool(component, L"KeepWorldIdleInDialogue", false)
					 && m_reflected.write_bool(component, L"AllowNPCLookAt", true)
					 && m_reflected.write_bool(component, L"LookAtOnlyWhenTalking", true)
					 && m_reflected.write_bool(component, L"OwnerIsCharacterWorld", true)
					 && m_reflected.write<std::uint8_t>(component, L"LookAtBone", world_look_at_bone);
	if (set)
	{
		UObject* const no_anim = nullptr;
		std::memcpy(
			reinterpret_cast<std::byte*>(component) + idle->offset + idle_override_anim, &no_anim, sizeof(no_anim));
	}
	else
	{
		warn_once("dialogue views: the talker's avatar's NPC animation component cannot be set as the hero's");
	}
	finish->set<UObject*>(L"Component", component)
		.set<bool>(L"bManualAttachment", false)
		.set_struct(L"RelativeTransform", L"Transform", bytes_of(identity));
	if (const auto finished = finish->invoke(avatar); !finished)
	{
		warn_once("dialogue views: the talker's avatar's NPC animation component: " + finished.error());
	}
	return component;
}

void DialogueAdapter::set_interacting_npc(UObject* component, UObject* npc)
{
	if (ue::Frame* call = m_reflected.frame(component, L"SetInteractingNPC"))
	{
		call->set<UObject*>(L"InteractingNPC", npc);
		(void)call->invoke(component);
	}
}

void DialogueAdapter::set_anim_class(UObject* mesh, UObject* klass)
{
	if (ue::Frame* call = m_reflected.frame(mesh, L"SetAnimClass"))
	{
		call->set<UObject*>(L"NewClass", klass);
		if (const auto called = call->invoke(mesh); !called)
		{
			warn_once("dialogue views: the talker's avatar's face: " + called.error());
		}
	}
}

void DialogueAdapter::talker_avatar_back()
{
	if (!m_talker_avatar.taken)
	{
		return;
	}
	m_talker_avatar.taken = false;
	if (UObject* component = m_talker_avatar.component.get())
	{
		set_talking(component, false);
		set_interacting_npc(component, nullptr);
		set_in_dialogue(component, false);
	}
	m_talker_avatar.npc = {};
	UObject* const face = m_talker_avatar.face.get();
	UObject* const own_class = m_talker_avatar.face_class.get();
	if (face != nullptr && own_class != nullptr)
	{
		set_anim_class(face, own_class);
	}
	m_talker_avatar.face = {};
	m_talker_avatar.face_class = {};
}

const ue::reflection::Property* DialogueAdapter::animation_parameters()
{
	if (m_animation_params)
	{
		return &*m_animation_params;
	}
	UObject* system = m_reflected.object_field(m_game.world_controller(), L"BP_DialogueSystemComponent");
	UObject* function
		= system != nullptr ? ue::reflection::find_function(ue::objects::class_of(system), L"PlayAnimation") : nullptr;
	if (function == nullptr)
	{
		return nullptr;
	}
	ue::reflection::Property param
		= ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(function), L"AnimationParameters");
	if (!param)
	{
		return nullptr;
	}
	m_animation_params = std::move(param);
	return &*m_animation_params;
}

void DialogueAdapter::apply_line_animation(
	UObject* actor, std::span<const std::byte> params, bool with_body, bool body_alone)
{
	// The component's calls below do nothing on a null component
	UObject* const component = body_alone ? nullptr : npc_anim_component(actor);
	const ue::reflection::Property* const param = animation_parameters();
	if ((component == nullptr && !body_alone) || param == nullptr || params.empty())
	{
		return; // nothing on a speaker without the component, as in the game
	}
	std::vector<std::byte> value(static_cast<std::size_t>(param->element_size));
	const auto decoded = ue::values::decode(
		*param, params, value.data(),
		[this](std::wstring_view text)
		{
			return m_reflected.name(std::wstring(text));
		},
		[](std::wstring_view package, std::wstring_view asset)
		{
			return ue::build_check::load_blocking(package, asset, false);
		});
	if (!decoded)
	{
		warn_once("dialogue views: a watched line's animation: " + decoded.error());
		return;
	}
	const std::byte* const b = value.data();
	// SetFacialExpression(FacialExpression, FacialExpressionStrength, EyesLookAtDirection)
	if (ue::Frame* set = m_reflected.frame(component, L"SetFacialExpression"))
	{
		double strength = 0;
		std::memcpy(&strength, b + anim_facial_strength, sizeof(double));
		set->set_raw(L"FacialExpression", std::span<const std::byte>(b + anim_facial, 1))
			.set<double>(L"FacialExpressionStrength", strength)
			.set_raw(L"EyesLook", std::span<const std::byte>(b + anim_eyes_look, 1));
		(void)set->invoke(component);
	}
	// A valid custom idle override, else the plain idle type
	UObject* custom_idle = nullptr;
	std::memcpy(&custom_idle, b + anim_idle_override + idle_override_anim, sizeof(UObject*));
	if (custom_idle != nullptr)
	{
		if (ue::Frame* idle = m_reflected.frame(component, L"UpdateCustomIdleAndSendToABP"))
		{
			idle->set_raw(L"CustomIdle", std::span<const std::byte>(b + anim_idle_override, anim_idle_override_size));
			(void)idle->invoke(component);
		}
		if (ue::Frame* type = m_reflected.frame(component, L"SetIdleType"))
		{
			type->set_raw(L"IdleType", bytes_of(custom_idle_type));
			(void)type->invoke(component);
		}
	}
	else if (ue::Frame* type = m_reflected.frame(component, L"SetIdleType"))
	{
		type->set_raw(L"IdleType", std::span<const std::byte>(b + anim_idle, 1));
		(void)type->invoke(component);
	}
	// The body animation as a dynamic montage, only on a fresh line
	if (with_body)
	{
		play_body_montage(actor, ue::values::soft_text(b + anim_body_override));
	}
	if (ue::Frame* look = m_reflected.frame(component, L"SetEnableLookAt"))
	{
		look->set<bool>(L"AllowNPCLookAt", b[anim_enable_look_at] != std::byte{ 0 });
		(void)look->invoke(component);
	}
	if (ue::Frame* head = m_reflected.frame(component, L"SetForceHeadDirection"))
	{
		head->set_raw(L"ForceHeadDirection", std::span<const std::byte>(b + anim_head_direction, 1));
		(void)head->invoke(component);
	}
	ue::values::free(*param, value.data());
}

void DialogueAdapter::play_body_montage(UObject* actor, const std::string& path)
{
	if (path.empty())
	{
		return;
	}
	const std::wstring wide = core::text::to_wide(path);
	UObject* anim = ue::objects::find_object(wide);
	if (anim == nullptr)
	{
		const std::size_t slash = wide.find_last_of(L'/');
		const std::size_t dot = wide.find(L'.', slash == std::wstring::npos ? 0 : slash);
		const std::wstring_view whole(wide);
		const auto loaded = dot != std::wstring::npos
								? ue::build_check::load_blocking(whole.substr(0, dot), whole.substr(dot + 1), false)
								: std::unexpected(std::string("not an asset's path"));
		if (!loaded)
		{
			core::log::warn(
				"dialogue views: a watched line's body animation {} could not be loaded: {}", path, loaded.error());
			return;
		}
		anim = *loaded;
	}
	ue::Frame* make
		= m_reflected.static_frame(anim_montage_class, L"CreateSlotAnimationAsDynamicMontage_WithBlendSettings");
	const auto slot = m_reflected.name(std::wstring(default_slot));
	if (make == nullptr || !slot)
	{
		return;
	}
	// FMontageBlendSettings for the blend in and out: the game's 0.35 s, option 1
	std::array<std::byte, montage_blend_settings_size> blend{};
	std::memcpy(blend.data() + blend_time_offset, &dialogue_blend_time, sizeof(float));
	blend[blend_option_offset] = static_cast<std::byte>(dialogue_blend_option);
	make->set<UObject*>(L"Asset", anim)
		.set<ue::FName>(L"SlotNodeName", *slot)
		.set_raw(L"BlendInSettings", blend)
		.set_raw(L"BlendOutSettings", blend)
		.set<float>(L"InPlayRate", dialogue_body_rate)
		.set<std::int32_t>(L"LoopCount", dialogue_body_loops)
		.set<float>(L"InBlendOutTriggerTime", dialogue_body_trigger);
	if (!make->invoke_static())
	{
		warn_once("dialogue views: a watched line's body montage could not be made");
		return;
	}
	UObject* const montage = make->get<UObject*>(L"ReturnValue").value_or(nullptr);
	if (montage == nullptr)
	{
		return;
	}
	// On the speaker as a Character; a speaker that is not one has no PlayAnimMontage and is left as the game leaves it
	if (ue::Frame* play = m_reflected.frame(actor, L"PlayAnimMontage"))
	{
		play->set<UObject*>(L"AnimMontage", montage).set<float>(L"InPlayRate", dialogue_body_rate);
		(void)play->invoke(actor);
	}
}

void DialogueAdapter::speakers_back()
{
	for (const auto& [id, s] : m_speakers)
	{
		if (UObject* actor = s.actor.get())
		{
			stop_running_animations(actor);
			dialogue_setup(camera_controller(actor), false);
			if (s.is_npc)
			{
				npc_props(actor, false);
			}
			place(actor, s.location, s.rotation, true);
			set_hidden(actor, s.hidden);
		}
	}
	m_speakers.clear();
	// The talker's avatar is the avatar system's again; its line is taken anew at the next scene
	talker_avatar_back();
	m_talker_line.clear();
}

void DialogueAdapter::dialogue_setup(UObject* actor, bool on)
{
	if (actor == nullptr)
	{
		return;
	}
	if (ue::Frame* call = m_reflected.frame(actor, on ? L"StartDialogueSetup" : L"EndDialogueSetup"))
	{
		(void)call->invoke(actor);
	}
}

void DialogueAdapter::set_in_dialogue(UObject* actor, bool on)
{
	if (ue::Frame* call = actor != nullptr ? m_reflected.frame(actor, L"SetIsInDialogue") : nullptr)
	{
		call->set<bool>(L"IsInDialogue", on);
		(void)call->invoke(actor);
	}
}

void DialogueAdapter::stop_running_animations(UObject* actor)
{
	UObject* system = m_reflected.object_field(m_game.world_controller(), L"BP_DialogueSystemComponent");
	if (ue::Frame* call = system != nullptr ? m_reflected.frame(system, L"StopRunningAnimationsForActor") : nullptr)
	{
		call->set<UObject*>(L"Actor", actor);
		(void)call->invoke(system);
	}
}

void DialogueAdapter::take_npc(UObject* npc)
{
	npc_props(npc, true);
	// The NPC to its custom dialogue location's Capsule_NPC, as GoBackToOriginalLocationAfterDialogue puts it back here
	const ue::reflection::Property* field = m_reflected.field(npc, L"UseCustomDialogueLocation");
	if (field == nullptr)
	{
		return;
	}
	const std::string path = ue::values::soft_text(reinterpret_cast<const std::byte*>(npc) + field->offset);
	UObject* location = !path.empty() ? resolve_soft(path) : nullptr;
	UObject* capsule = location != nullptr ? m_reflected.object_field(location, L"Capsule_NPC") : nullptr;
	if (capsule == nullptr)
	{
		return;
	}
	const auto at = vec_of(capsule, L"K2_GetComponentLocation", L"Vector");
	const auto turn = vec_of(capsule, L"K2_GetComponentRotation", L"Rotator");
	if (at && turn)
	{
		place(npc, *at, *turn, false);
	}
}

void DialogueAdapter::npc_props(UObject* npc, bool visible)
{
	if (ue::Frame* call = npc != nullptr ? m_reflected.frame(npc, L"SetActorsVisibilityForDialogue") : nullptr)
	{
		call->set<bool>(L"ShouldBeVisible", visible);
		(void)call->invoke(npc);
	}
}

UObject* DialogueAdapter::npc_anim_component(UObject* actor)
{
	if (actor == nullptr)
	{
		return nullptr;
	}
	if (actor == m_talker_avatar.actor.get())
	{
		return m_talker_avatar.component.get();
	}
	return m_reflected.object_field(actor, L"BP_NPCAnimationComponent");
}

UObject* DialogueAdapter::camera_controller(UObject* actor)
{
	return actor != nullptr ? m_reflected.object_field(actor, L"BP_DialogueCameraControllerComponent") : nullptr;
}

UObject* DialogueAdapter::resolve_soft(const std::string& path)
{
	const auto bytes = ue::values::encode_soft(path);
	ue::UClass* library = ue::reflection::find_class(system_library);
	if (!bytes || library == nullptr)
	{
		return nullptr;
	}
	// A frame of its own: a frame keeps its first error, and a path from another machine may not decode
	auto resolve = ue::Frame::resolve(library, L"Conv_SoftObjectReferenceToObject");
	if (!resolve)
	{
		warn_once("dialogue views: " + resolve.error());
		return nullptr;
	}
	resolve->set_decoded(L"SoftObject", *bytes,
		[this](std::wstring_view text)
		{
			return m_reflected.name(std::wstring(text));
		});
	if (!resolve->invoke_static())
	{
		return nullptr;
	}
	UObject* found = resolve->get<UObject*>(L"ReturnValue").value_or(nullptr);
	return found != nullptr && !ue::objects::is_garbage(found) ? found : nullptr;
}

bool DialogueAdapter::copy_far(UObject* actor, const SceneTransform& target)
{
	const auto location = vec_of(actor, L"K2_GetActorLocation", L"Vector");
	const auto rotation = vec_of(actor, L"K2_GetActorRotation", L"Rotator");
	if (!location || !rotation)
	{
		return true;
	}
	const double dx = location->x - target.location.x;
	const double dy = location->y - target.location.y;
	const double dz = location->z - target.location.z;
	if (dx * dx + dy * dy + dz * dz > static_cast<double>(scene_rest_cm) * scene_rest_cm)
	{
		return true;
	}
	// The shortest angular distance per axis
	const auto apart = [](double a, double b)
	{
		double d = std::fmod(a - b + 180.0, 360.0);
		if (d < 0)
		{
			d += 360.0;
		}
		return std::abs(d - 180.0);
	};
	return apart(rotation->x, target.rotation.pitch) > scene_rest_deg
		   || apart(rotation->y, target.rotation.yaw) > scene_rest_deg
		   || apart(rotation->z, target.rotation.roll) > scene_rest_deg;
}

void DialogueAdapter::set_hidden(UObject* actor, bool hidden)
{
	if (ue::Frame* set = m_reflected.frame(actor, L"SetActorHiddenInGame"))
	{
		set->set<bool>(L"bNewHidden", hidden);
		(void)set->invoke(actor);
	}
}

bool DialogueAdapter::root_visible(UObject* actor)
{
	UObject* root = m_reflected.object_field(actor, L"RootComponent");
	return root == nullptr || m_reflected.read_bool(root, L"bVisible").value_or(true);
}

void DialogueAdapter::set_root_visible(UObject* actor, bool visible)
{
	UObject* root = m_reflected.object_field(actor, L"RootComponent");
	if (ue::Frame* set = root != nullptr ? m_reflected.frame(root, L"SetVisibility") : nullptr)
	{
		set->set<bool>(L"bNewVisibility", visible).set<bool>(L"bPropagateToChildren", true);
		(void)set->invoke(root);
	}
}

void DialogueAdapter::show_native(const std::optional<NativeDialogue>& wanted)
{
	// An overlay gone with its world showed nothing that needs undoing
	if (m_native.shown && (!m_native.overlay.valid() || !m_native.container.valid()))
	{
		m_native = {};
	}
	for (const NativeStep step : native_steps(m_native.shown, wanted))
	{
		if (!native_step(step, *(wanted ? wanted : m_native.shown)))
		{
			// Hidden, so the next tick starts over from nothing shown
			hide_native();
			return;
		}
	}
	m_native.shown = wanted;
}

void DialogueAdapter::hide_native()
{
	// Also after a show that failed halfway: it acts only on what it found
	(void)native_step(NativeStep::hide, {});
	m_native = {};
}

bool DialogueAdapter::native_step(NativeStep step, const NativeDialogue& wanted)
{
	UObject* container = m_native.container.get();
	switch (step)
	{
		case NativeStep::show:
		{
			UObject* system = m_reflected.object_field(m_game.world_controller(), L"BP_DialogueSystemComponent");
			UObject* overlay = m_reflected.object_field(system, L"DialogueUI");
			container = m_reflected.object_field(overlay, L"WBP_DialogueContainer");
			UObject* buttons = m_reflected.object_field(container, L"HorizontalBox_Buttons");
			UObject* appear = m_reflected.object_field(container, L"Anim_Appear");
			ue::Frame* visibility = buttons != nullptr ? m_reflected.frame(buttons, L"GetVisibility") : nullptr;
			ue::Frame* play = container != nullptr ? m_reflected.frame(container, L"PlayAnimation") : nullptr;
			const auto kept = visibility != nullptr && visibility->invoke(buttons) ? visibility->get_raw(L"ReturnValue")
																				   : std::unexpected(std::string());
			if (appear == nullptr || play == nullptr || !kept || kept->size() != 1)
			{
				warn_once("dialogue views: the dialogue overlay cannot show a watched dialogue");
				return false;
			}
			m_native.overlay = ue::Weak::from(overlay);
			m_native.container = ue::Weak::from(container);
			m_native.buttons = ue::Weak::from(buttons);
			m_native.buttons_visibility = std::to_integer<std::uint8_t>(kept->front());
			// Its confirm and Leave prompts name the dialogue's own keys, which do nothing here
			if (!set_visibility(buttons, hidden) || !set_visibility(overlay, self_hit_test_invisible))
			{
				return false;
			}
			// As AppearAnim plays it, without the activation that would take the input
			constexpr std::array forward{ std::byte{ 0 } };
			play->set<UObject*>(L"InAnimation", appear)
				.set<float>(L"StartAtTime", 0.0f)
				.set<std::int32_t>(L"NumLoopsToPlay", 1)
				.set_raw(L"PlayMode", forward)
				.set<float>(L"PlaybackSpeed", 1.0f)
				.set<bool>(L"bRestoreState", false);
			if (const auto called = play->invoke(container); !called)
			{
				warn_once("dialogue views: " + called.error());
			}
			return true;
		}
		case NativeStep::line:
			return native_line(wanted);
		case NativeStep::choices:
			return native_choices(wanted);
		case NativeStep::pick:
			native_pick(wanted.picked);
			return true;
		case NativeStep::clear_choices:
			clear_options();
			return true;
		case NativeStep::hide:
		{
			clear_options();
			UObject* overlay = m_native.overlay.get();
			UObject* buttons = m_native.buttons.get();
			// Collapsed, as the overlay stands while no dialogue runs
			if (overlay != nullptr)
			{
				(void)set_visibility(overlay, collapsed);
			}
			if (buttons != nullptr)
			{
				(void)set_visibility(buttons, m_native.buttons_visibility);
			}
			return true;
		}
	}
	return false;
}

bool DialogueAdapter::native_line(const NativeDialogue& wanted)
{
	clear_options();
	UObject* container = m_native.container.get();
	ue::Frame* show = container != nullptr ? m_reflected.frame(container, L"ShowDialogueLine") : nullptr;
	const auto speaker = native_text(wanted.talker, { DialogueViews::TextAt::Part::speaker }, wanted.speaker);
	const auto line = native_text(wanted.talker, { DialogueViews::TextAt::Part::line }, wanted.line);
	if (show == nullptr || !speaker || !line)
	{
		warn_once("dialogue views: a watched line cannot be shown in the dialogue overlay");
		return false;
	}
	show->set_text(L"DialogueLine", *line).set_text(L"CharacterName", *speaker);
	const auto called = show->invoke(container);
	// Released after, so the cached frame keeps no reference to the texts
	show->set_text(L"DialogueLine", {}).set_text(L"CharacterName", {});
	if (!called)
	{
		warn_once("dialogue views: " + called.error());
	}
	return called.has_value();
}

bool DialogueAdapter::native_choices(const NativeDialogue& wanted)
{
	clear_options();
	UObject* container = m_native.container.get();
	ue::Frame* set = container != nullptr ? m_reflected.frame(container, L"SetChoices") : nullptr;
	std::vector<ue::Text> texts;
	for (std::size_t i = 0; i < wanted.choices.size(); ++i)
	{
		auto text = native_text(
			wanted.talker, { DialogueViews::TextAt::Part::choice, static_cast<std::uint8_t>(i) }, wanted.choices[i]);
		if (!text)
		{
			break;
		}
		texts.push_back(std::move(*text));
	}
	if (set == nullptr || texts.size() != wanted.choices.size())
	{
		warn_once("dialogue views: a watched choice cannot be shown in the dialogue overlay");
		return false;
	}
	set->set_texts(L"Choices", texts);
	const auto called = set->invoke(container);
	set->set_texts(L"Choices", {});
	if (!called)
	{
		warn_once("dialogue views: " + called.error());
		return false;
	}
	m_native.options = true;
	// Disabled, they take no click and no accept; with no alpha on disable they look as enabled ones
	for (UObject* option : m_reflected.objects_field(container, L"CurrentChoiceWidgets"))
	{
		ue::Frame* disable = m_reflected.frame(option, L"Disable");
		if (!m_reflected.write_bool(option, L"bApplyAlphaOnDisable", false) || disable == nullptr
			|| !disable->invoke(option))
		{
			warn_once("dialogue views: a watched choice's option cannot be disabled");
			return false;
		}
	}
	return true;
}

void DialogueAdapter::native_pick(std::int32_t picked)
{
	const std::vector<UObject*> options = m_reflected.objects_field(m_native.container.get(), L"CurrentChoiceWidgets");
	if (picked < 0 || static_cast<std::size_t>(picked) >= options.size())
	{
		return;
	}
	// Lit as the game lights a hovered option, the talker's last sight of it before its press
	UObject* option = options[static_cast<std::size_t>(picked)];
	ue::Frame* color = m_reflected.frame(option, L"SetOptionTextColor");
	UObject* background = m_reflected.object_field(option, L"WBP_BackgroundDialog");
	ue::Frame* appear = background != nullptr ? m_reflected.frame(background, L"AnimAppear") : nullptr;
	if (color == nullptr || appear == nullptr)
	{
		warn_once("dialogue views: a watched pick cannot be lit");
		return;
	}
	color->set<bool>(L"bIsEnabled", true);
	(void)color->invoke(option);
	(void)appear->invoke(background);
}

void DialogueAdapter::clear_options()
{
	UObject* container = m_native.container.get();
	if (!m_native.options || container == nullptr)
	{
		m_native.options = false;
		return;
	}
	m_native.options = false;
	if (ue::Frame* clear = m_reflected.frame(container, L"DisableChoices"))
	{
		(void)clear->invoke(container);
	}
}

bool DialogueAdapter::set_visibility(UObject* widget, std::uint8_t visibility)
{
	ue::Frame* set = widget != nullptr ? m_reflected.frame(widget, L"SetVisibility") : nullptr;
	if (set == nullptr)
	{
		return false;
	}
	const std::array value{ std::byte{ visibility } };
	set->set_raw(L"InVisibility", value);
	const auto called = set->invoke(widget);
	if (!called)
	{
		warn_once("dialogue views: " + called.error());
	}
	return called.has_value();
}

std::optional<ue::Text> DialogueAdapter::native_text(
	net::PlayerId talker, DialogueViews::TextAt at, const NativeText& text)
{
	if (text.built)
	{
		if (const auto kept = m_built.find(std::tuple{ talker, at.part, at.choice });
			kept != m_built.end() && kept->second)
		{
			return kept->second;
		}
	}
	if (text.text.empty())
	{
		return empty_text() ? std::optional(empty_text()) : std::nullopt;
	}
	ue::Frame* make = m_reflected.static_frame(text_library, L"Conv_StringToText");
	if (make == nullptr)
	{
		return std::nullopt;
	}
	make->set_string(L"InString", core::text::to_wide(text.text));
	const auto called = make->invoke_static();
	auto made = called ? make->get_text(L"ReturnValue") : std::unexpected(called.error());
	if (!made || !*made)
	{
		return std::nullopt;
	}
	return std::move(*made);
}

const ue::Text& DialogueAdapter::empty_text()
{
	if (!m_empty_text)
	{
		if (ue::Frame* empty = m_reflected.static_frame(text_library, L"GetEmptyText");
			empty != nullptr && empty->invoke_static())
		{
			m_empty_text = empty->get_text(L"ReturnValue").value_or(ue::Text());
		}
	}
	return m_empty_text;
}

std::optional<std::string> DialogueAdapter::text_of(const void* text)
{
	ue::Frame* convert = text != nullptr ? m_reflected.static_frame(text_library, L"Conv_TextToString") : nullptr;
	if (convert == nullptr)
	{
		return std::nullopt;
	}
	// Released after, so the cached frame keeps no reference to the dialogue's text
	convert->set_text(L"InText", ue::Text::copy_of(*static_cast<const ue::TextHeader*>(text)));
	const auto called = convert->invoke_static();
	auto value = called ? convert->get_string(L"ReturnValue") : std::unexpected(called.error());
	convert->set_text(L"InText", {});
	if (!value)
	{
		warn_once("dialogue views: " + value.error());
		return std::nullopt;
	}
	return core::text::to_utf8(*value);
}

DialogueText DialogueAdapter::keyed_text(const ue::TextHeader* text)
{
	DialogueText out;
	if (text != nullptr)
	{
		out.text = text_of(text).value_or(std::string());
		read_key(*text, out);
	}
	return out;
}

void DialogueAdapter::read_key(const ue::TextHeader& text, DialogueText& out)
{
	// Each frame released after, so it keeps no reference to the dialogue's text
	if (ue::Frame* table = m_reflected.static_frame(text_library, L"StringTableIdAndKeyFromText"))
	{
		table->set_text(L"Text", ue::Text::copy_of(text));
		const auto called = table->invoke_static();
		table->set_text(L"Text", {});
		if (called && table->get<bool>(L"ReturnValue").value_or(false))
		{
			const auto id = table->get<ue::FName>(L"OutTableId");
			const auto key = table->get_string(L"OutKey");
			if (id && key)
			{
				out.source = DialogueText::Source::table;
				out.id = core::text::to_utf8(ue::names::to_string(*id));
				out.key = core::text::to_utf8(*key);
				return;
			}
		}
	}
	if (ue::Frame* localized = m_reflected.static_frame(text_library, L"GetTextId"))
	{
		localized->set_text(L"Text", ue::Text::copy_of(text));
		const auto called = localized->invoke_static();
		localized->set_text(L"Text", {});
		if (called && localized->get<bool>(L"ReturnValue").value_or(false))
		{
			const auto space = localized->get_string(L"OutNamespace");
			const auto key = localized->get_string(L"OutKey");
			if (space && key)
			{
				out.source = DialogueText::Source::localized;
				out.id = core::text::to_utf8(*space);
				out.key = core::text::to_utf8(*key);
			}
		}
	}
}

std::vector<DialogueText> DialogueAdapter::texts_of(const ue::ArrayHeader& texts)
{
	std::vector<DialogueText> out;
	if (m_reflected.static_frame(text_library, L"Conv_TextToString") == nullptr)
	{
		return out;
	}
	for (std::int32_t i = 0; texts.data != nullptr && i < texts.num; ++i)
	{
		out.push_back(keyed_text(static_cast<const ue::TextHeader*>(texts.data) + i));
	}
	return out;
}

DialogueView::Gender DialogueAdapter::gender_of(UObject* system)
{
	ue::Frame* get = system != nullptr ? m_reflected.frame(system, L"GetActivePlayerCharacterGender") : nullptr;
	if (get == nullptr || !get->invoke(system))
	{
		warn_once("dialogue views: the talker's gender cannot be read");
		return DialogueView::Gender::none;
	}
	const auto tag = get->get_raw(L"GenderTag");
	if (!tag || tag->size() != 1 || std::to_integer<std::uint8_t>(tag->front()) > 2)
	{
		warn_once("dialogue views: the talker's gender is not an ETextGender");
		return DialogueView::Gender::none;
	}
	return static_cast<DialogueView::Gender>(tag->front());
}

std::expected<std::string, std::string> DialogueAdapter::build(
	net::PlayerId talker, DialogueViews::TextAt at, const DialogueText& text, DialogueView::Gender gender)
{
	const auto place = std::tuple{ talker, at.part, at.choice };
	m_built.erase(place);
	auto built = text.source == DialogueText::Source::table ? from_table(text) : from_localization(text);
	if (built && gender != DialogueView::Gender::none)
	{
		built = with_gender(*built, gender);
	}
	if (!built)
	{
		return std::unexpected(built.error());
	}
	auto shown = text_of(&built->header());
	if (!shown)
	{
		return std::unexpected("its string cannot be read");
	}
	m_built.emplace(place, std::move(*built));
	return std::move(*shown);
}

void DialogueAdapter::session_ended()
{
	if (!m_tables.empty())
	{
		core::log::info("dialogue views: {} string tables loaded for the session let go", m_tables.size());
	}
	m_tables.clear();
	m_missing_tables.clear();
	m_built.clear();
}

std::expected<ue::Text, std::string> DialogueAdapter::from_table(const DialogueText& text)
{
	const auto table = m_reflected.name(core::text::to_wide(text.id));
	if (!table)
	{
		return std::unexpected("its table's name cannot be made");
	}
	auto registered = table_registered(*table);
	if (registered && !*registered)
	{
		load_table(text.id);
		registered = table_registered(*table);
	}
	if (!registered)
	{
		return std::unexpected("the string table calls cannot be made");
	}
	if (!*registered)
	{
		return std::unexpected("its table is not registered here");
	}
	const std::wstring key = core::text::to_wide(text.key);
	ue::Frame* entry = m_reflected.static_frame(string_table_library, L"IsRegisteredTableEntry");
	if (entry == nullptr)
	{
		return std::unexpected("the string table calls cannot be made");
	}
	entry->set<ue::FName>(L"TableId", *table).set_string(L"Key", key);
	if (const auto called = entry->invoke_static(); !called)
	{
		return std::unexpected(called.error());
	}
	if (!entry->get<bool>(L"ReturnValue").value_or(false))
	{
		return std::unexpected("its table has no such entry here");
	}
	ue::Frame* make = m_reflected.static_frame(text_library, L"TextFromStringTable");
	if (make == nullptr)
	{
		return std::unexpected("the string table calls cannot be made");
	}
	make->set<ue::FName>(L"TableId", *table).set_string(L"Key", key);
	if (const auto called = make->invoke_static(); !called)
	{
		return std::unexpected(called.error());
	}
	auto made = make->get_text(L"ReturnValue");
	if (!made || !*made)
	{
		return std::unexpected("its entry gave no text");
	}
	return std::move(*made);
}

std::expected<ue::Text, std::string> DialogueAdapter::from_localization(const DialogueText& text)
{
	ue::Frame* find = m_reflected.static_frame(text_library, L"FindTextInLocalizationTable");
	if (find == nullptr)
	{
		return std::unexpected("the localization call cannot be made");
	}
	// No source string: the lookup would compare it with its entry's, and the talker's may be another language's
	find->set_string(L"NameSpace", core::text::to_wide(text.id))
		.set_string(L"Key", core::text::to_wide(text.key))
		.set_string(L"SourceString", {});
	if (const auto called = find->invoke_static(); !called)
	{
		return std::unexpected(called.error());
	}
	if (!find->get<bool>(L"ReturnValue").value_or(false))
	{
		return std::unexpected("no such localized text here");
	}
	auto found = find->get_text(L"OutText");
	if (!found || !*found)
	{
		return std::unexpected("the localized text is empty");
	}
	return std::move(*found);
}

std::expected<ue::Text, std::string> DialogueAdapter::with_gender(const ue::Text& line, DialogueView::Gender gender)
{
	ue::Frame* format = m_reflected.static_frame(text_library, L"Format");
	if (format == nullptr || !empty_text())
	{
		return std::unexpected("the format calls cannot be made");
	}
	const std::array<ue::FormatArgument, 1> arguments{ { { std::wstring(gender_argument_name), gender_argument_type,
		empty_text(), static_cast<std::uint8_t>(gender) } } };
	format->set_text(L"InPattern", line).set_format_arguments(L"InArgs", arguments);
	const auto called = format->invoke_static();
	auto formatted = called ? format->get_text(L"ReturnValue") : std::unexpected(called.error());
	// Released after, so the cached frame keeps no reference to the line
	format->set_text(L"InPattern", {}).set_format_arguments(L"InArgs", {});
	if (!formatted)
	{
		return std::unexpected(formatted.error());
	}
	if (!*formatted)
	{
		return std::unexpected("its format gave no text");
	}
	return std::move(*formatted);
}

std::optional<bool> DialogueAdapter::table_registered(ue::FName table)
{
	ue::Frame* registered = m_reflected.static_frame(string_table_library, L"IsRegisteredTableId");
	if (registered == nullptr)
	{
		return std::nullopt;
	}
	registered->set<ue::FName>(L"TableId", table);
	if (!registered->invoke_static())
	{
		return std::nullopt;
	}
	return registered->get<bool>(L"ReturnValue").value_or(false);
}

void DialogueAdapter::load_table(const std::string& id)
{
	if (m_tables.contains(id) || m_missing_tables.contains(id))
	{
		return;
	}
	// "/Game/StringTables/ST_Characters_Name.ST_Characters_Name": the package, then the asset after the last '.'
	const std::wstring wide = core::text::to_wide(id);
	const std::size_t dot = wide.find_last_of(L'.');
	const std::wstring_view whole(wide);
	const auto loaded = dot != std::wstring::npos
							? ue::build_check::load_blocking(whole.substr(0, dot), whole.substr(dot + 1), false)
							: std::unexpected(std::string("not an asset's path"));
	if (!loaded)
	{
		m_missing_tables.insert(id);
		core::log::warn("dialogue views: the string table {} could not be loaded: {}", id, loaded.error());
		return;
	}
	m_tables.emplace(id, ue::Rooted(*loaded));
	core::log::info("dialogue views: the string table {} loaded for the session", id);
}

NetId DialogueAdapter::npc_of(const UObject* npc)
{
	return npc != nullptr && ue::objects::was_loaded(npc) ? placed_id(ue::objects::path_of(npc)) : NetId{};
}

} // namespace e33::game
