#include "cinematics_adapter.hpp"

#include "ue_access.hpp"

#include <e33/ue/build_check.hpp>
#include <e33/ue/fname.hpp>
#include <e33/ue/frame.hpp>
#include <e33/ue/layout.hpp>
#include <e33/ue/values.hpp>

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <array>
#include <cstring>

namespace e33::game
{

namespace
{

using access::warn_once;
using ue::UObject;

constexpr std::wstring_view system_class = L"/Game/Gameplay/CinematicSystem/BP_CinematicSystem.BP_CinematicSystem_C";
constexpr std::wstring_view world_character_path
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_Character_World.BP_jRPG_Character_World_C";
constexpr std::wstring_view world_character_class = L"BP_jRPG_Character_World_C";
constexpr std::wstring_view esquie_class = L"BP_WorldMapCharacter_C";
// EMovementMode's MOVE_Custom, and the grapple's custom mode (BP_ExplorationCapacityComponent_GrappleHook)
constexpr std::uint8_t move_custom = 6;
constexpr std::uint8_t grapple_mode = 7;
constexpr std::wstring_view lighting_action_class
	= L"/Game/Gameplay/GameActionsSystem/Cinematic/BP_GameActionInstance_CinematicWithLightingScenario."
	  L"BP_GameActionInstance_CinematicWithLightingScenario_C";
constexpr std::wstring_view main_lighting_class
	= L"/Game/Lighting/LightingScenarios/BP_LighingScenarioMain_DONOTTOUCH.BP_LighingScenarioMain_DONOTTOUCH_C";
// /Game/Lighting/LightingScenarios/BP_LightingScenarioReference: what the game action casts its scenario to
constexpr std::wstring_view scenario_class = L"BP_LightingScenarioReference_C";
constexpr std::wstring_view system_library = L"/Script/Engine.KismetSystemLibrary";

std::wstring hook_path(std::wstring_view klass, std::wstring_view function)
{
	return std::wstring(klass) + L":" + std::wstring(function);
}

// A struct property's member by the start of its name (a Blueprint struct's names end in a GUID), of the class and
// size the code reads; empty otherwise.
ue::reflection::Property member(
	const ue::reflection::Property& owner, std::wstring_view prefix, std::wstring_view klass, std::int32_t size)
{
	const ue::UStruct* structure = owner ? ue::reflection::struct_of(owner) : nullptr;
	ue::reflection::Property found
		= structure != nullptr ? ue::reflection::find_property_prefix(structure, prefix) : ue::reflection::Property{};
	if (!found || found.class_name != klass || found.element_size != size)
	{
		return {};
	}
	return found;
}

std::string text_of(ue::FName name)
{
	const std::wstring text = ue::names::to_string(name);
	return text == L"None" ? std::string() : core::text::to_utf8(text);
}

} // namespace

CinematicsAdapter::CinematicsAdapter(GameAdapter& game) : m_game(game)
{}

void CinematicsAdapter::add_hooks(const AddHook& add)
{
	add(hook_path(system_class, L"TriggerCinematic"),
		[this](ue::Call& call)
		{
			triggered(call);
		},
		{});
	// A copy takes this player off a climb or a rope first, as a battle's start does: the cinematic mode's flying stops
	// the animation whose notifies end either, which would leave the player held there after it
	add(hook_path(world_character_path, L"EnterCinematicMode"),
		[this](ue::Call& call)
		{
			if (m_cinematics->in_copy())
			{
				this->call(call.object(), L"StopCustomMovement");
			}
		},
		{});
	add(hook_path(system_class, L"PlayCinematicWithLevelSequence"),
		[this](ue::Call& call)
		{
			if (m_cinematics->hold_start(CinematicStart::sequence))
			{
				call.skip();
			}
		},
		{});
	add(hook_path(system_class, L"PlayCinematicWithMediaPlayer"),
		[this](ue::Call& call)
		{
			if (m_cinematics->hold_start(CinematicStart::video))
			{
				call.skip();
			}
		},
		{});
	// A pre hook: without an exit point or a game action after it, as on every copy, the call cleans the cinematic up
	// within it
	add(hook_path(system_class, L"ExecutePostCinematicTransition"),
		[this](ue::Call&)
		{
			m_cinematics->post_transition();
		},
		{});
	add(hook_path(system_class, L"CleanUpAfterCinematic"),
		[this](ue::Call&)
		{
			m_cinematics->ending();
		},
		{});
	add(
		hook_path(system_class, L"PauseCinematic"),
		[this](ue::Call& call)
		{
			m_paused_before.push_back(m_reflected.read_bool(call.object(), L"CinematicPaused").value_or(false));
		},
		[this](ue::Call& call)
		{
			if (m_paused_before.empty())
			{
				return;
			}
			const bool before = m_paused_before.back();
			m_paused_before.pop_back();
			const bool now = m_reflected.read_bool(call.object(), L"CinematicPaused").value_or(before);
			// The photo mode's entry unpauses through this call; it holds the pause for everyone
			if (now != before && !m_reflected.read_bool(call.object(), L"PhotoModeRequested").value_or(false))
			{
				m_cinematics->pause_changed(now);
			}
		});
	add(hook_path(system_class, L"OnExitPhotoMode"), {},
		[this](ue::Call&)
		{
			m_cinematics->photo_mode_left();
		});
	add(hook_path(system_class, L"SkipCinematic"),
		[this](ue::Call& call)
		{
			if (m_cinematics->skip_pressed())
			{
				call.skip();
			}
		},
		{});
	// The game action changes the lighting after its cinematic, which a copy repeats
	add(
		hook_path(lighting_action_class, L"ExecuteGameAction"),
		[this](ue::Call& call)
		{
			m_lighting.push_back(scenario_of(call.object()));
		},
		[this](ue::Call&)
		{
			if (!m_lighting.empty())
			{
				m_lighting.pop_back();
			}
		});
}

bool CinematicsAdapter::free()
{
	// Use the same readiness check as host travel
	const Busy busy = m_game.busy();
	if ((busy != Busy::none && busy != Busy::not_on_ground) || m_game.game_paused()
		|| (m_game.gameplay_paused() && !(m_shown_fade && m_shown_fade())))
	{
		return false;
	}
	return !grappling() && !m_reflected.read_bool(system(), L"IsPlayingCinematic").value_or(true);
}

bool CinematicsAdapter::grappling()
{
	// The grapple ends at its montage's notify alone, which nothing else stands in for; it lasts a moment
	UObject* pawn = access::first_player(m_game.game_instance(), L"GetPlayerPawn");
	if (!access::is_a(pawn, world_character_class) || access::is_a(pawn, esquie_class))
	{
		return false;
	}
	UObject* movement = m_reflected.object_field(pawn, L"CharacterMovement");
	return m_reflected.read<std::uint8_t>(movement, L"MovementMode") == move_custom
		   && m_reflected.read<std::uint8_t>(movement, L"CustomMovementMode") == grapple_mode;
}

bool CinematicsAdapter::start_copy(std::span<const std::byte> parameters, bool lighting)
{
	UObject* cinematics = system();
	UObject* function = cinematics != nullptr
							? ue::reflection::find_function(ue::objects::class_of(cinematics), L"TriggerCinematic")
							: nullptr;
	const Layout* at = function != nullptr ? layout(function) : nullptr;
	if (at == nullptr)
	{
		return false;
	}
	m_kept_scenario
		= lighting ? ue::Weak::from(m_reflected.object_field(main_lighting(cinematics), L"CurrentLightingScenario"))
				   : ue::Weak{};
	// A frame of its own: a frame keeps its first error, and parameters that do not decode fail this copy alone
	auto trigger = ue::Frame::resolve(function);
	if (!trigger)
	{
		warn_once("cinematics: " + trigger.error());
		return false;
	}
	const std::array<std::wstring_view, 2> skipped{ at->media_texture_name, at->game_action_name };
	// Decoded and called at once: an asset found or loaded is held by nothing until the call copies the struct
	trigger
		->set_decoded(
			L"TriggerCinematicVariableStruct", parameters,
			[this](std::wstring_view text)
			{
				return m_reflected.name(std::wstring(text));
			},
			[](std::wstring_view package, std::wstring_view asset)
			{
				return ue::build_check::load_blocking(package, asset, false);
			},
			skipped)
		.set<UObject*>(L"LatentAction", nullptr);
	m_copying = true;
	const auto called = trigger->invoke(cinematics);
	m_copying = false;
	if (!called)
	{
		core::log::warn("cinematics: the copy could not start: {}", called.error());
		return false;
	}
	return m_reflected.read_bool(cinematics, L"IsPlayingCinematic").value_or(false);
}

void CinematicsAdapter::leave_out_game_action()
{
	UObject* cinematics = system();
	UObject* function = cinematics != nullptr
							? ue::reflection::find_function(ue::objects::class_of(cinematics), L"TriggerCinematic")
							: nullptr;
	const Layout* at = function != nullptr ? layout(function) : nullptr;
	const ue::reflection::Property* current
		= at != nullptr ? m_reflected.field(cinematics, L"CurrentTriggerCinematicParameters") : nullptr;
	if (current == nullptr || ue::reflection::struct_of(*current) != ue::reflection::struct_of(at->parameters))
	{
		warn_once("cinematics: the game action after a cinematic made a copy could not be left out: it runs here too");
		return;
	}
	std::memset(reinterpret_cast<std::byte*>(cinematics) + current->offset + at->game_action, 0, at->game_action_size);
}

void CinematicsAdapter::release_start(CinematicStart start)
{
	call(system(),
		start == CinematicStart::sequence ? L"PlayCinematicWithLevelSequence" : L"PlayCinematicWithMediaPlayer");
}

void CinematicsAdapter::make_lighting(std::string_view scenario)
{
	UObject* cinematics = system();
	UObject* main = cinematics != nullptr ? main_lighting(cinematics) : nullptr;
	UObject* target = main != nullptr && !scenario.empty() ? resolve_scenario(scenario) : nullptr;
	if (target == nullptr && main != nullptr)
	{
		target = m_kept_scenario.get();
	}
	m_kept_scenario = {};
	if (target == nullptr)
	{
		core::log::info("cinematics: no lighting to change to here{}", main == nullptr ? ": no main lighting" : "");
		return;
	}
	call(main, L"HideLightingScenarioReferences");
	call(main, L"SetMainScenarioVisible");
	if (ue::Frame* change = m_reflected.frame(main, L"ChangeLightingToScenario"))
	{
		change->set<UObject*>(L"LightingScenarioReference", target).set<float>(L"ChangeSpeedMultiplier", 0.0f);
		if (const auto called = change->invoke(main); !called)
		{
			warn_once("cinematics: " + called.error());
		}
	}
}

bool CinematicsAdapter::paused()
{
	return m_reflected.read_bool(system(), L"CinematicPaused").value_or(false);
}

bool CinematicsAdapter::in_photo_mode()
{
	return m_reflected.read_bool(system(), L"PhotoModeRequested").value_or(false);
}

void CinematicsAdapter::press_pause()
{
	call(system(), L"PauseCinematic");
}

void CinematicsAdapter::press_skip()
{
	call(system(), L"SkipCinematic");
}

void CinematicsAdapter::exit_photo_mode()
{
	call(m_game.game_instance(), L"ExitPhotoMode");
}

const CinematicsAdapter::Layout* CinematicsAdapter::layout(UObject* function)
{
	if (m_layout || m_layout_failed)
	{
		return m_layout ? &*m_layout : nullptr;
	}
	Layout at;
	at.parameters = ue::reflection::find_property(
		reinterpret_cast<const ue::UStruct*>(function), L"TriggerCinematicVariableStruct");
	const auto sequence = member(at.parameters, L"Cinematic_LevelSequence_SequenceToPlay_", L"SoftObjectProperty",
		static_cast<std::int32_t>(ue::layout::soft_object_ptr::size));
	const auto id = member(at.parameters, L"Cinematic_LevelSequence_ID_", L"NameProperty", sizeof(ue::FName));
	const auto source = member(at.parameters, L"Cinematic_Media_MediaSource_", L"ObjectProperty", sizeof(UObject*));
	const auto texture = member(at.parameters, L"Cinematic_Media_MediaTexture_", L"ObjectProperty", sizeof(UObject*));
	const auto post = member(at.parameters, L"PostCinematicParameters_", L"StructProperty", 0x60);
	// FGameAction_Wrapper: GameActionReference, GameActionInline
	const auto action = member(post, L"GameActionToExecute_", L"StructProperty", 2 * sizeof(UObject*));
	if (!sequence || !id || !source || !texture || !action)
	{
		m_layout_failed = true;
		warn_once("cinematics: TriggerCinematic's parameters are not laid out as the code reads them: every cinematic "
				  "plays on its own machine alone");
		return nullptr;
	}
	at.sequence = sequence.offset;
	at.id = id.offset;
	at.media_source = source.offset;
	at.game_action = post.offset + action.offset;
	at.game_action_size = static_cast<std::uint32_t>(action.element_size);
	at.media_texture_name = texture.name;
	at.game_action_name = action.name;
	return &m_layout.emplace(std::move(at));
}

UObject* CinematicsAdapter::system()
{
	return m_reflected.object_field(m_game.world_controller(), L"BP_CinematicSystem");
}

UObject* CinematicsAdapter::main_lighting(UObject* context)
{
	UObject* klass = ue::objects::find_object(main_lighting_class);
	ue::Frame* find
		= klass != nullptr ? m_reflected.static_frame(access::gameplay_statics, L"GetActorOfClass") : nullptr;
	if (find == nullptr)
	{
		return nullptr;
	}
	find->set<UObject*>(L"WorldContextObject", context).set<UObject*>(L"ActorClass", klass);
	if (const auto called = find->invoke_static(); !called)
	{
		warn_once("cinematics: " + called.error());
		return nullptr;
	}
	return find->get<UObject*>(L"ReturnValue").value_or(nullptr);
}

UObject* CinematicsAdapter::resolve_scenario(std::string_view path)
{
	const auto bytes = ue::values::encode_soft(path);
	ue::UClass* library = ue::reflection::find_class(system_library);
	if (!bytes || library == nullptr)
	{
		warn_once("cinematics: a lighting scenario cannot be resolved: "
				  + (bytes ? "no KismetSystemLibrary" : bytes.error()));
		return nullptr;
	}
	// A frame of its own: a frame keeps its first error, and a path from another machine may not decode
	auto resolve = ue::Frame::resolve(library, L"Conv_SoftObjectReferenceToObject");
	if (!resolve)
	{
		warn_once("cinematics: " + resolve.error());
		return nullptr;
	}
	resolve->set_decoded(L"SoftObject", *bytes,
		[this](std::wstring_view text)
		{
			return m_reflected.name(std::wstring(text));
		});
	if (const auto called = resolve->invoke_static(); !called)
	{
		core::log::warn("cinematics: the lighting scenario {} could not be resolved here: {}", path, called.error());
		return nullptr;
	}
	UObject* found = resolve->get<UObject*>(L"ReturnValue").value_or(nullptr);
	return access::is_a(found, scenario_class) ? found : nullptr;
}

std::string CinematicsAdapter::scenario_of(UObject* action)
{
	// The instance's definition, a BP_GameAction_CinematicWithLightingScenario_C
	const UObject* definition = m_reflected.object_field(action, L"GameAction");
	const ue::reflection::Property* end
		= definition != nullptr ? m_reflected.field(definition, L"ScenarioReferenceOnEnd") : nullptr;
	if (end == nullptr || end->class_name != L"SoftObjectProperty"
		|| end->element_size != static_cast<std::int32_t>(ue::layout::soft_object_ptr::size))
	{
		warn_once("cinematics: a lighting game action's scenario could not be read: its copies go back to the "
				  "lighting from before");
		return {};
	}
	return ue::values::soft_text(reinterpret_cast<const std::byte*>(definition) + end->offset);
}

CinematicPlay CinematicsAdapter::play_of(const Layout& at, const std::byte* parameters, bool encode)
{
	CinematicPlay play;
	play.sequence = ue::values::soft_text(parameters + at.sequence);
	if (play.sequence.empty())
	{
		UObject* source = nullptr;
		std::memcpy(&source, parameters + at.media_source, sizeof(source));
		if (source != nullptr)
		{
			play.sequence = core::text::to_utf8(ue::objects::path_of(source));
		}
	}
	ue::FName id;
	std::memcpy(&id, parameters + at.id, sizeof(id));
	play.id = text_of(id);
	if (!m_lighting.empty())
	{
		play.lighting = m_lighting.back();
	}
	if (encode)
	{
		const std::array<std::wstring_view, 2> skipped{ at.media_texture_name, at.game_action_name };
		if (auto bytes = ue::values::encode(at.parameters, parameters, skipped))
		{
			play.parameters = std::move(*bytes);
		}
		else
		{
			warn_once("cinematics: a cinematic's parameters could not be encoded: " + bytes.error());
		}
	}
	return play;
}

void CinematicsAdapter::triggered(ue::Call& call)
{
	auto* parameters = static_cast<std::byte*>(call.param_address(L"TriggerCinematicVariableStruct"));
	const Layout* at = parameters != nullptr ? layout(call.function()) : nullptr;
	if (at == nullptr)
	{
		// Unread, it plays here alone; the subsystem still knows a cinematic plays
		(void)m_cinematics->triggered({});
		return;
	}
	// A copy's own call: the subsystem takes it as the copy, its parameters the origin's already
	const CinematicPlay play = play_of(*at, parameters, !m_copying);
	if (m_cinematics->triggered(play) == Cinematics::Call::matched)
	{
		// The game action after it is the origin's
		std::memset(parameters + at->game_action, 0, at->game_action_size);
	}
}

void CinematicsAdapter::call(UObject* object, std::wstring_view function)
{
	ue::Frame* frame = object != nullptr ? m_reflected.frame(object, function) : nullptr;
	if (frame == nullptr)
	{
		return;
	}
	if (const auto called = frame->invoke(object); !called)
	{
		warn_once("cinematics: " + called.error());
	}
}

} // namespace e33::game
