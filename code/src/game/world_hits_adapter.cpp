#include "world_hits_adapter.hpp"

#include "ue_access.hpp"

#include <e33/ue/fname.hpp>
#include <e33/ue/frame.hpp>
#include <e33/ue/values.hpp>

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <cstring>
#include <span>
#include <string>
#include <utility>

namespace e33::game
{

using access::is_a;
using ue::UObject;

namespace
{

constexpr std::wstring_view element_class = L"BP_DamageableLevelElement_Parent_C";
constexpr std::wstring_view prop_class = L"BP_EnviroDestructible_Props_C";
constexpr std::wstring_view floor_class = L"BP_GPE_CrushingWall_DestroyFloor_C";
constexpr std::wstring_view jar_class = L"BP_jRPG_NPC_JarNeedLight_C";
constexpr std::wstring_view spirit_class = L"BP_jRPG_NPC_SpiritPortier_C";
constexpr std::wstring_view world_character_class = L"BP_jRPG_Character_World_C";

constexpr std::wstring_view element_damage
	= L"/Game/LevelTools/BP_DamageableLevelElement_Parent.BP_DamageableLevelElement_Parent_C:OnDamageReceived";
constexpr std::wstring_view prop_hit = L"/Game/Meshes/Destructibles/ParentClasses/"
									   L"BP_EnviroDestructible_Props.BP_EnviroDestructible_Props_C:OnHitReceived";
constexpr std::wstring_view floor_destruction = L"/Game/Gameplay/GPE/BonusLevels/CrushingWall/"
												L"BP_GPE_CrushingWall_DestroyFloor.BP_GPE_CrushingWall_DestroyFloor_C:"
												L"TriggerDestruction";
constexpr std::wstring_view jar_aim_hit
	= L"/Game/Characters/NPCs/Nevrons/Jar/BP_jRPG_NPC_JarNeedLight.BP_jRPG_NPC_JarNeedLight_C:FreeAimHit";
constexpr std::wstring_view spirit_aim_hit
	= L"/Game/Characters/NPCs/Nevrons/Portier/BP_jRPG_NPC_SpiritPortier.BP_jRPG_NPC_SpiritPortier_C:FreeAimHit";

// Esquie's obstacles on the world map; both name their box's overlap event after the coral's
constexpr std::wstring_view rock_class = L"BP_HardenLands_C";
constexpr std::wstring_view coral_class = L"BP_CoralDeepWater_C";
constexpr std::wstring_view obstacle_overlap
	= L"BndEvt__BP_CoralDeepWater_Box_K2Node_ComponentBoundEvent_1_ComponentBeginOverlapSignature__DelegateSignature";
constexpr std::wstring_view rock_path = L"/Game/LevelTools/WorldMap/BP_HardenLands.BP_HardenLands_C";
constexpr std::wstring_view coral_path = L"/Game/LevelTools/WorldMap/BP_CoralDeepWater.BP_CoralDeepWater_C";

constexpr std::wstring_view animation_execute = L"/Game/Gameplay/GameActionsSystem/LevelScripting/"
												L"BP_GameActionInstance_PlayCharacterAnimation."
												L"BP_GameActionInstance_PlayCharacterAnimation_C:ExecuteGameAction";
constexpr std::wstring_view animation_action_class = L"BP_GameAction_PlayCharacterAnimation_C";

constexpr std::wstring_view bark_play
	= L"/Game/Gameplay/DialogueSystem/BP_DialogueSystemComponent.BP_DialogueSystemComponent_C:PlayInWorldDialogue";
constexpr std::wstring_view bark_data_class = L"BP_DA_IWD_data_C";

// Its outer is a package: the path a soft reference to it holds
bool is_asset(const UObject* object)
{
	const UObject* outer = object != nullptr ? ue::objects::outer_of(object) : nullptr;
	return outer != nullptr
		   && ue::names::equal(
			   ue::objects::name_of(reinterpret_cast<const UObject*>(ue::objects::class_of(outer))), L"Package");
}

// FVector and FRotator (pitch, yaw, roll) of UE 5
struct Vec
{
	double x = 0;
	double y = 0;
	double z = 0;
};

std::array<float, 3> read_vector(const ue::Call& call, std::wstring_view name)
{
	Vec vector;
	if (const void* at = call.param_address(name))
	{
		std::memcpy(&vector, at, sizeof(vector));
	}
	return { static_cast<float>(vector.x), static_cast<float>(vector.y), static_cast<float>(vector.z) };
}

Vec vec(const std::array<float, 3>& vector)
{
	return { vector[0], vector[1], vector[2] };
}

template<typename T> std::span<const std::byte> bytes_of(const T& value)
{
	return std::as_bytes(std::span(&value, 1));
}

} // namespace

WorldHitsAdapter::WorldHitsAdapter(Placed placed, Controller controller, Watching watching)
	: m_placed(std::move(placed)), m_controller(std::move(controller)), m_watching(std::move(watching))
{}

void WorldHitsAdapter::add_hooks(const AddHook& add)
{
	const auto ended = [this](ue::Call&)
	{
		if (m_hits != nullptr)
		{
			m_hits->ended();
		}
	};
	add(
		element_damage,
		[this](ue::Call& call)
		{
			started(call, WorldHit::Kind::damage);
		},
		ended);
	add(
		prop_hit,
		[this](ue::Call& call)
		{
			started(call, WorldHit::Kind::prop);
		},
		ended);
	add(
		floor_destruction,
		[this](ue::Call& call)
		{
			started(call, WorldHit::Kind::crush);
		},
		ended);
	for (const std::wstring_view path : { jar_aim_hit, spirit_aim_hit })
	{
		add(
			path,
			[this](ue::Call& call)
			{
				started(call, WorldHit::Kind::aim);
			},
			ended);
	}
	// Every overlap runs it; it breaks the obstacle only for this machine's pawn with the capacity, which the
	// obstacle's IsDisolving turning true tells
	for (const std::wstring_view klass : { rock_path, coral_path })
	{
		add(
			std::wstring(klass) + L":" + std::wstring(obstacle_overlap),
			[this](ue::Call& call)
			{
				m_obstacles_whole.push_back(!m_reflected.read_bool(call.object(), L"IsDisolving").value_or(true));
				if (m_hits != nullptr)
				{
					m_hits->started(std::nullopt);
				}
			},
			[this](ue::Call& call)
			{
				bool was_whole = false;
				if (!m_obstacles_whole.empty())
				{
					was_whole = m_obstacles_whole.back();
					m_obstacles_whole.pop_back();
				}
				if (m_hits == nullptr)
				{
					return;
				}
				std::optional<WorldHit> hit;
				if (was_whole && m_reflected.read_bool(call.object(), L"IsDisolving").value_or(false))
				{
					if (const std::optional<NetId> id = id_of(call.object()))
					{
						hit = WorldHit{ .kind = WorldHit::Kind::obstacle, .target = *id };
					}
				}
				m_hits->ended(hit);
			});
	}
	add(
		animation_execute,
		[this](ue::Call& call)
		{
			animation_started(call);
		},
		ended);
	// A bark already playing is not started again, which only the system's widget tells at the call's end
	add(
		bark_play,
		[this](ue::Call& call)
		{
			m_bark_widgets.push_back(m_reflected.object_field(call.object(), L"CurrentInWorldDialogueWidget"));
			if (m_hits != nullptr)
			{
				m_hits->started(std::nullopt);
			}
		},
		[this](ue::Call& call)
		{
			bark_ended(call);
		});
}

void WorldHitsAdapter::bark_ended(ue::Call& call)
{
	const UObject* before = nullptr;
	if (!m_bark_widgets.empty())
	{
		before = m_bark_widgets.back();
		m_bark_widgets.pop_back();
	}
	if (m_hits == nullptr)
	{
		return;
	}
	std::optional<WorldHit> hit;
	const UObject* widget = m_reflected.object_field(call.object(), L"CurrentInWorldDialogueWidget");
	UObject* const* data = call.param<UObject*>(L"DialogToPlay");
	if (widget != nullptr && widget != before && data != nullptr && is_asset(*data))
	{
		hit = WorldHit{ .kind = WorldHit::Kind::bark, .path = core::text::to_utf8(ue::objects::path_of(*data)) };
		if (hit->path.size() > WorldHit::max_path_bytes)
		{
			hit.reset();
		}
	}
	m_hits->ended(hit);
}

void WorldHitsAdapter::animation_started(ue::Call& call)
{
	if (m_hits == nullptr)
	{
		return;
	}
	// Only a game action loaded from a package has the same path on every machine
	const UObject* action = m_reflected.object_field(call.object(), L"GameAction");
	std::optional<WorldHit> hit;
	if (action != nullptr && ue::objects::was_loaded(action))
	{
		hit = WorldHit{ .kind = WorldHit::Kind::animation, .path = core::text::to_utf8(ue::objects::path_of(action)) };
		if (hit->path.size() > WorldHit::max_path_bytes)
		{
			hit.reset();
		}
	}
	m_hits->started(hit);
}

void WorldHitsAdapter::started(ue::Call& call, WorldHit::Kind kind)
{
	UObject* target = call.object();
	if (kind == WorldHit::Kind::damage || kind == WorldHit::Kind::prop)
	{
		mark_breaking(target);
	}
	if (m_hits == nullptr)
	{
		return;
	}
	const std::optional<NetId> id = id_of(target);
	if (!id)
	{
		m_hits->started(std::nullopt);
		return;
	}
	WorldHit hit;
	hit.kind = kind;
	hit.target = *id;
	switch (kind)
	{
		case WorldHit::Kind::damage:
			hit.point = read_vector(call, L"ImpactPoint");
			break;
		case WorldHit::Kind::prop:
			hit.point = read_vector(call, L"Location");
			hit.rotation = read_vector(call, L"Rotation");
			break;
		case WorldHit::Kind::crush:
		case WorldHit::Kind::obstacle:
		case WorldHit::Kind::animation:
		case WorldHit::Kind::bark:
			break;
		case WorldHit::Kind::aim:
		{
			// Only this machine's own player shoots here
			UObject* const* shooter = call.param<UObject*>(L"PlayerCharacterWorld");
			if (shooter == nullptr || *shooter != access::first_player(target, L"GetPlayerCharacter"))
			{
				m_hits->started(std::nullopt);
				return;
			}
			hit.point = read_vector(call, L"HitLocation");
			const bool* disabled = call.param<bool>(L"IsDisabled");
			hit.disabled = disabled != nullptr && *disabled;
			break;
		}
	}
	m_hits->started(hit);
}

std::optional<NetId> WorldHitsAdapter::id_of(UObject* actor)
{
	const UObject* level = actor != nullptr ? ue::objects::outer_of(actor) : nullptr;
	if (level == nullptr || !ue::objects::was_loaded(actor))
	{
		return std::nullopt;
	}
	return PlacedIds(ue::objects::path_of(level)).child(ue::names::to_string(ue::objects::name_of(actor)));
}

void WorldHitsAdapter::mark_breaking(UObject* target)
{
	std::erase_if(m_breaking,
		[](std::uint64_t ref)
		{
			return !ue::Weak::unpack(ref).valid();
		});
	m_breaking.insert(ue::Weak::from(target).pack());
}

bool WorldHitsAdapter::is_breaking(UObject* target) const
{
	return target != nullptr && m_breaking.contains(ue::Weak::from(target).pack());
}

bool WorldHitsAdapter::breaking(UObject* element) const
{
	return is_breaking(element);
}

UObject* WorldHitsAdapter::world_character(UObject* context)
{
	UObject* character = access::first_player(context, L"GetPlayerCharacter");
	return character != nullptr && is_a(character, world_character_class) ? character : nullptr;
}

WorldHitGame::Replayed WorldHitsAdapter::replay_animation(const WorldHit& hit)
{
	UObject* action = ue::objects::find_object(core::text::to_wide(hit.path));
	if (action == nullptr)
	{
		return Replayed::not_loaded;
	}
	// Nothing but a character animation runs from another machine's message
	if (!is_a(action, animation_action_class))
	{
		return Replayed::failed;
	}
	// The game action plays its actor's animation when that actor is loaded here, as on the machine that ran it
	UObject* executor = m_reflected.object_field(m_controller(), L"BP_GameActionExecutorComponent");
	ue::Frame* frame = m_reflected.frame(executor, L"ExecuteGameAction");
	if (frame == nullptr)
	{
		return Replayed::failed;
	}
	frame->set<UObject*>(L"GameAction", action);
	if (const auto called = frame->invoke(executor); !called)
	{
		core::log::warn("world hits: the animation {} failed here: {}", hit.path, called.error());
		return Replayed::failed;
	}
	return Replayed::done;
}

WorldHitGame::Replayed WorldHitsAdapter::replay_bark(const WorldHit& hit)
{
	// Where the game would pause or interrupt its own: a battle, a dialogue (a watched one too), a cinematic
	UObject* controller = m_controller();
	if (controller == nullptr || m_reflected.call_bool(controller, L"IsInBattle").value_or(true)
		|| m_reflected.call_bool(controller, L"IsInBattleBeginTransition").value_or(true))
	{
		return Replayed::busy;
	}
	UObject* system = m_reflected.object_field(controller, L"BP_DialogueSystemComponent");
	if (system == nullptr)
	{
		return Replayed::failed;
	}
	if (m_reflected.call_bool(system, L"HasActiveDialogue").value_or(true)
		|| m_reflected.read_bool(m_reflected.object_field(controller, L"BP_CinematicSystem"), L"IsPlayingCinematic")
			.value_or(true)
		|| m_watching())
	{
		return Replayed::busy;
	}
	UObject* data = ue::objects::find_object(core::text::to_wide(hit.path));
	if (data == nullptr)
	{
		// The game's own load, as for a loot's bark: it starts it through PlayInWorldDialogue once loaded
		const auto bytes = ue::values::encode_soft(hit.path);
		if (!bytes)
		{
			core::log::warn("world hits: the bark {} cannot load here: {}", hit.path, bytes.error());
			return Replayed::failed;
		}
		// A frame of its own: a frame keeps its first error, and a path from another machine may not decode
		auto load = ue::Frame::resolve(ue::objects::class_of(system), L"PlayInWorldDialogueFromSoftRef");
		if (!load)
		{
			core::log::warn("world hits: the bark {} cannot load here: {}", hit.path, load.error());
			return Replayed::failed;
		}
		load->set_decoded(L"IWDRef", *bytes,
			[this](std::wstring_view text)
			{
				return m_reflected.name(std::wstring(text));
			});
		if (const auto called = load->invoke(system); !called)
		{
			core::log::warn("world hits: the bark {} failed to load here: {}", hit.path, called.error());
			return Replayed::failed;
		}
		return Replayed::loading;
	}
	if (!is_a(data, bark_data_class))
	{
		return Replayed::failed;
	}
	const UObject* widget = m_reflected.object_field(system, L"CurrentInWorldDialogueWidget");
	if (widget != nullptr && m_reflected.object_field(widget, L"InWorldDialogue") == data)
	{
		return Replayed::broken;
	}
	ue::Frame* frame = m_reflected.frame(system, L"PlayInWorldDialogue");
	if (frame == nullptr)
	{
		return Replayed::failed;
	}
	frame->set<UObject*>(L"DialogToPlay", data);
	if (const auto called = frame->invoke(system); !called)
	{
		core::log::warn("world hits: the bark {} failed here: {}", hit.path, called.error());
		return Replayed::failed;
	}
	return Replayed::done;
}

WorldHitGame::Replayed WorldHitsAdapter::replay(const WorldHit& hit)
{
	if (hit.kind == WorldHit::Kind::animation)
	{
		return replay_animation(hit);
	}
	if (hit.kind == WorldHit::Kind::bark)
	{
		return replay_bark(hit);
	}
	UObject* target = m_placed(hit.target);
	if (target == nullptr)
	{
		return Replayed::not_loaded;
	}
	ue::Frame* frame = nullptr;
	switch (hit.kind)
	{
		case WorldHit::Kind::damage:
		{
			if (!is_a(target, element_class))
			{
				return Replayed::not_loaded;
			}
			if (is_breaking(target) || m_reflected.read_bool(target, L"IsDestroyed").value_or(true))
			{
				return Replayed::broken;
			}
			// The break's field is turned by this machine's own character, as its own hit would turn it
			UObject* character = world_character(target);
			frame = m_reflected.frame(target, L"OnDamageReceived");
			if (character == nullptr || frame == nullptr)
			{
				return Replayed::failed;
			}
			frame->set<UObject*>(L"PlayerCharacter", character)
				.set_struct(L"ImpactPoint", L"Vector", bytes_of(vec(hit.point)));
			break;
		}
		case WorldHit::Kind::prop:
			if (!is_a(target, prop_class))
			{
				return Replayed::not_loaded;
			}
			if (is_breaking(target) || m_reflected.read_bool(target, L"IsDestroyed").value_or(true))
			{
				return Replayed::broken;
			}
			frame = m_reflected.frame(target, L"OnHitReceived");
			if (frame == nullptr)
			{
				return Replayed::failed;
			}
			frame->set_struct(L"Location", L"Vector", bytes_of(vec(hit.point)))
				.set_struct(L"Rotation", L"Rotator", bytes_of(vec(hit.rotation)));
			break;
		case WorldHit::Kind::crush:
			if (!is_a(target, floor_class))
			{
				return Replayed::not_loaded;
			}
			if (m_reflected.read_bool(target, L"HasBeenDestroyed").value_or(true))
			{
				return Replayed::broken;
			}
			frame = m_reflected.frame(target, L"TriggerDestruction");
			if (frame == nullptr)
			{
				return Replayed::failed;
			}
			break;
		case WorldHit::Kind::aim:
		{
			if (!is_a(target, jar_class) && !is_a(target, spirit_class))
			{
				return Replayed::not_loaded;
			}
			UObject* character = world_character(target);
			frame = m_reflected.frame(target, L"FreeAimHit");
			if (character == nullptr || frame == nullptr)
			{
				return Replayed::failed;
			}
			frame->set<UObject*>(L"PlayerCharacterWorld", character)
				.set_struct(L"HitLocation", L"Vector", bytes_of(vec(hit.point)))
				.set<bool>(L"IsDisabled", hit.disabled);
			break;
		}
		case WorldHit::Kind::obstacle:
		{
			if (!is_a(target, rock_class) && !is_a(target, coral_class))
			{
				return Replayed::not_loaded;
			}
			if (m_reflected.read_bool(target, L"IsDisolving").value_or(true))
			{
				return Replayed::broken;
			}
			// The overlap breaks it for this machine's own pawn, as the rider's broke it there
			UObject* pawn = access::first_player(target, L"GetPlayerPawn");
			frame = m_reflected.frame(target, obstacle_overlap);
			if (pawn == nullptr || frame == nullptr)
			{
				return Replayed::failed;
			}
			frame->set<UObject*>(L"OtherActor", pawn);
			break;
		}
		case WorldHit::Kind::animation:
			return replay_animation(hit);
		case WorldHit::Kind::bark:
			return replay_bark(hit);
	}
	if (const auto called = frame->invoke(target); !called)
	{
		core::log::warn(
			"world hits: {} of {} failed here: {}", to_string(hit.kind), to_string(hit.target), called.error());
		return Replayed::failed;
	}
	// Its capacity is story state, shared; without it here the overlap does nothing
	if (hit.kind == WorldHit::Kind::obstacle && !m_reflected.read_bool(target, L"IsDisolving").value_or(false))
	{
		return Replayed::failed;
	}
	return Replayed::done;
}

} // namespace e33::game
