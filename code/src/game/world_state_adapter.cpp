#include "world_state_adapter.hpp"

#include "ue_access.hpp"

#include <e33/ue/build_check.hpp>
#include <e33/ue/frame.hpp>
#include <e33/ue/layout.hpp>
#include <e33/ue/memory.hpp>

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <span>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

namespace e33::game
{

namespace
{

using access::is_a;
using access::warn_once;
using ue::UObject;
using Kind = WorldIndex::Kind;

constexpr std::wstring_view instance_class
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_GI_Custom.BP_jRPG_GI_Custom_C";
constexpr std::wstring_view platform_class = L"/Game/Gameplay/GameplayElement/Content/Base/"
											 L"BP_GPE_MovingAlongSplineObjectBase.BP_GPE_MovingAlongSplineObjectBase_C";
constexpr std::wstring_view interaction_system_class
	= L"/Game/Gameplay/Exploration/BP_InteractionSystem.BP_InteractionSystem_C";

// Each kind's writer and its reader
struct Saved
{
	std::wstring_view klass;
	std::wstring_view writer;
	std::wstring_view reader;
	Kind kind;
};

constexpr std::array saved{
	Saved{ L"/Game/jRPGTemplate/Blueprints/Other/World/"
		   L"BP_jRPG_InteractionObject_Base.BP_jRPG_InteractionObject_Base_C",
		L"SetObjectInteractionState", L"UpdateInteractionState", Kind::old_base },
	Saved{ L"/Game/Gameplay/Exploration/Interaction/"
		   L"BP_Interaction_SerializableComponent.BP_Interaction_SerializableComponent_C",
		L"SaveState", L"ReadState", Kind::interaction },
	Saved{ L"/Game/Gameplay/LevelSequence/"
		   L"BP_LevelSequenceExecutor_SerializableComponent.BP_LevelSequenceExecutor_SerializableComponent_C",
		L"SaveState", L"ReadState", Kind::level_sequence },
	Saved{ L"/Game/Gameplay/GameplayElement/System/Components/"
		   L"BP_GPE_SerializableComponent.BP_GPE_SerializableComponent_C",
		L"SaveState", L"ReadState", Kind::gpe },
	Saved{
		L"/Game/Gameplay/Destructibles/BP_Destructible_SerializableComponent.BP_Destructible_SerializableComponent_C",
		L"SaveState", L"ReadState", Kind::destructible },
	Saved{ L"/Game/Gameplay/GameplayElement/Controllers/BP_GPE_Controller_FlipFlop.BP_GPE_Controller_FlipFlop_C",
		L"SaveState", L"ReadState", Kind::flip_flop },
	Saved{ L"/Game/Gameplay/GameplayElement/Content/MovingPlatform/"
		   L"BP_MovingPlatform_SerializableComponent.BP_MovingPlatform_SerializableComponent_C",
		L"SaveState", L"ReadState", Kind::platform },
	// Its read is inline in its begin play, which a lamp's own begin play calls
	Saved{ L"/Game/Meshes/Destructibles/ParentClasses/BP_EnviroDestructible.BP_EnviroDestructible_C",
		L"SetInteractionState", L"ReceiveBeginPlay", Kind::enviro },
};

struct Shared
{
	std::wstring_view path;
	WorldCall call;
};

// The calls shared whole
constexpr std::array shared{
	Shared{ L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_GI_Custom.BP_jRPG_GI_Custom_C:ResetStateByRestPointUsed",
		WorldCall::rest },
	Shared{ L"/Game/jRPGTemplate/Blueprints/Components/"
			L"AC_jRPG_CharactersManager.AC_jRPG_CharactersManager_C:FullHealAllCharacters",
		WorldCall::heal_full },
	Shared{ L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_Controller_World.BP_jRPG_Controller_World_C:HealParty",
		WorldCall::heal_party },
};

// The rides, each with the functions that play the rider's start and end feedback on this machine's player, bound to
// the platform's OnMovementStart and OnMovementFinished; an override runs the base's own end inside it
struct Ride
{
	std::wstring_view klass;
	std::wstring_view start;
	std::wstring_view end;
	bool runs_base;
};

constexpr std::wstring_view ride_class = L"/Game/Gameplay/GameplayElement/Content/MovingPlatform/"
										 L"BP_GPE_InteractibleMovingPlatform.BP_GPE_InteractibleMovingPlatform_C";
constexpr std::array rides{
	Ride{ L"/Game/Gameplay/GameplayElement/Content/MovingPlatform/BP_GPE_Lift_Elevator.BP_GPE_Lift_Elevator_C",
		L"OnMovementBegin", L"OnMovementDone", true },
	Ride{ L"/Game/Gameplay/GameplayElement/Content/MovingPlatform/BP_GPE_Lift_Reacher.BP_GPE_Lift_Reacher_C",
		L"OnMovementBegin", L"OnMovementDone", true },
	Ride{ L"/Game/Gameplay/GameplayElement/Content/MovingPlatform/BP_GPE_MovingLocomotive.BP_GPE_MovingLocomotive_C",
		L"OnMovementBegin", L"OnMovementDone", true },
	Ride{ L"/Game/Gameplay/GameplayElement/Content/Jellyfish/BP_GPE_Jellyfish.BP_GPE_Jellyfish_C",
		L"OnPlatformMovementStart", L"OnPlatformMovementEnd", false },
};

// The one class whose own end play saves its state: it removes the rope's default activation
constexpr std::wstring_view rope_class = L"/Game/LevelTools/Rope/BP_GPE_Rope.BP_GPE_Rope_C";

// Its two subclasses override none of the functions hooked (active trigger zone)
constexpr std::wstring_view zone_class
	= L"/Game/LevelTools/MovementZone/BP_GameActionTriggerZone.BP_GameActionTriggerZone_C";

struct ZoneStart
{
	std::wstring_view start;
	std::wstring_view should;
	std::wstring_view playing;
};

constexpr std::array zone_starts{
	ZoneStart{ L"TryExecuteGameActionOnOverlap", L"ShouldExecuteGameActionOnOverlap", L"IsGameActionOnOverlapPlaying" },
	ZoneStart{ L"ExecuteGameActionOnInteract", L"ShouldExecuteGameActionOnInteract", L"IsGameActionOnInteractPlaying" },
};

// The one chest class and its subclasses
constexpr std::wstring_view chest_class = L"BP_Chest_Regular_C";
constexpr std::wstring_view chest_path = L"/Game/Gameplay/GPE/Chests/BP_Chest_Regular.BP_Chest_Regular_C";
// What a chest's opening does for its opener alone: the loot (its roll, the adds, the HUD's loot list, the voice
// line) and the controller's rumble
constexpr std::array<std::wstring_view, 2> opener_only{ L"AddItemsFromChestToInventory", L"PlayForceFeedback" };
constexpr std::wstring_view world_character_class = L"BP_jRPG_Character_World_C";
// A free aim button another player hit sets off its targets the way its hit does, which a load does at once: a paint
// cage's layer then falls with its sound
constexpr std::wstring_view free_aim_button_class = L"BP_FreeAimTarget_Button_C";
// The screens a heal reloads
constexpr std::wstring_view rest_menu_class = L"WBP_SavePointMenu_C";
constexpr std::wstring_view team_status_class = L"WBP_HUD_TeamStatus_C";
constexpr std::wstring_view team_page_class = L"WBP_GM_TeamOverview3D_Page_C";
// What a heal plays at the characters: the two Niagara systems the heal cartridge and the rest menu
// spawn at their player, with the parameters they set, and the UI sound each plays, read from their class's defaults
constexpr std::wstring_view heal_burst_path = L"/Game/FX/FX_Leo/Fx/FX_Test/FX_GradientParry.FX_GradientParry";
constexpr std::wstring_view heal_petals_path = L"/Game/FX/FX_Leo/Fx/FX_Test/FX_StanceChange.FX_StanceChange";
struct LinearColor
{
	float r = 0;
	float g = 0;
	float b = 0;
	float a = 0;
};
struct EffectParameter
{
	std::wstring_view name;
	std::variant<float, bool, std::int32_t, LinearColor> value;
};
constexpr std::array<EffectParameter, 9> heal_burst{ {
	{ L"Alpha", 0.25f },
	{ L"Size", 1.25f },
	{ L"RandomColor", false },
	{ L"Maximum_Color", LinearColor{ 0.789079f, 1.0f, 0.799292f, 1.0f } },
	{ L"Minimum_Color", LinearColor{ 0.381556f, 1.0f, 0.348958f, 1.0f } },
	{ L"Spawn Count", std::int32_t{ 50 } },
	{ L"Velocity", 1.5f },
	{ L"Glow", 250.0f },
	{ L"Light", true },
} };
constexpr std::array<EffectParameter, 7> heal_petals{ {
	{ L"GlobalSize", 0.85f },
	{ L"OnlyPetals", true },
	{ L"SecondaryColor", LinearColor{ 0.317238f, 1.0f, 0.28125f, 1.0f } },
	{ L"PetalCount", 1000.0f },
	{ L"Glow", 50.0f },
	{ L"PetalGlow", true },
	{ L"PetalSize", 0.2f },
} };
// The petals' Velocity: the cartridge's, the rest menu's
constexpr float heal_petals_velocity = 1.0f;
constexpr float rest_petals_velocity = 2.0f;
constexpr std::uint8_t pool_none = 0; // ENCPoolMethod::None
constexpr std::wstring_view elixir_count_path
	= L"/Game/UI/Widgets/InGame_Menu/Sub_Widget/WBP_HealingElixirCount.WBP_HealingElixirCount_C";
constexpr std::wstring_view rest_menu_path = L"/Game/UI/Widgets/HUD_Exploration/WBP_SavePointMenu.WBP_SavePointMenu_C";
constexpr std::wstring_view custom_library
	= L"/Game/jRPGTemplate/Blueprints/Basics/FL_jRPG_CustomFunctionLibrary.FL_jRPG_CustomFunctionLibrary_C";
constexpr std::wstring_view niagara_library = L"/Script/Niagara.NiagaraFunctionLibrary";
// A FDataTableRowHandle, at the start of the elixir count's FSoundEventDataTableRowHandle too
constexpr std::size_t row_handle_size = 0x10;
// A document and the reading cube, its one subclass that overrides its put away
constexpr std::wstring_view document_class = L"/Game/LevelTools/Journals/BP_DocumentActor.BP_DocumentActor_C";
constexpr std::wstring_view reading_cube_class = L"/Game/LevelTools/Journals/BP_ReadingCube.BP_ReadingCube_C";
// The cube's put away runs its game action after reading through it, with itself as the world context
constexpr std::wstring_view execute_wrapper_path = L"/Game/jRPGTemplate/Blueprints/Basics/"
												   L"FL_jRPG_CustomFunctionLibrary.FL_jRPG_CustomFunctionLibrary_C:"
												   L"ExecuteGameActionWrapper";
// Levers and swappable meshes: each interaction toggles them
constexpr std::wstring_view toggle_class = L"BP_InteractionObjectBase_C";
constexpr std::wstring_view activation_name = L"Co-op";
constexpr std::wstring_view move_parameters = L"S_GPE_MovingAlongSplineParameters";

// UnlockedSpawnPoints' value: LevelAssetName and SpawnPointTags
constexpr ue::TypeSpec spawn_points_value{ ue::TypeKind::structure, 0x18, false, L"S_LevelSpawnPointsData" };

std::uint64_t key_number(ue::FName name)
{
	return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(name.comparison_index)) << 32)
		   | static_cast<std::uint32_t>(name.number);
}

ue::ArrayHeader array_at(const void* base, std::uint32_t offset)
{
	ue::ArrayHeader array;
	std::memcpy(&array, static_cast<const std::byte*>(base) + offset, sizeof(array));
	return array;
}

std::wstring hook_path(std::wstring_view klass, std::wstring_view function)
{
	return std::wstring(klass) + L":" + std::wstring(function);
}

bool alive(WorldIndex::Ref ref)
{
	return ue::Weak::unpack(ref).valid();
}

} // namespace

const ue::maps::Map& WorldStateAdapter::Containers::of(Container container) const noexcept
{
	switch (container)
	{
		case Container::transient_interacted:
			return transient_interacted;
		case Container::gpe_states:
			return gpe_states;
		case Container::moving_platforms:
			return moving_platforms;
		case Container::interacted:
			break;
	}
	return interacted;
}

WorldStateAdapter::WorldStateAdapter(GameAdapter& game) : m_game(game), m_index(alive), m_applied_moves(alive)
{}

std::optional<std::pair<Container, ue::FName>> WorldStateAdapter::key_of(WorldIndex::Kind kind, UObject* object)
{
	if (kind == WorldIndex::Kind::old_base || kind == WorldIndex::Kind::enviro)
	{
		const std::optional<ue::FName> id = m_reflected.read<ue::FName>(object, L"ObjectGlobalID");
		return id ? std::optional(std::pair{ Container::interacted, *id }) : std::nullopt;
	}
	// The flip-flop keeps its ID in a default serializable component; the others are serializable components
	UObject* serializable = kind == WorldIndex::Kind::flip_flop
								? m_reflected.object_field(object, L"BP_SerializableActorComponent_Default")
								: object;
	const std::optional<ue::FName> id = m_reflected.read<ue::FName>(serializable, L"GlobalObjectID");
	if (!id)
	{
		return std::nullopt;
	}
	switch (kind)
	{
		case WorldIndex::Kind::interaction:
		{
			const std::optional<bool> transient = m_reflected.read_bool(serializable, L"IsTransient");
			if (!transient)
			{
				return std::nullopt;
			}
			return std::pair{ *transient ? Container::transient_interacted : Container::interacted, *id };
		}
		case WorldIndex::Kind::level_sequence:
			return std::pair{ Container::interacted, *id };
		case WorldIndex::Kind::platform:
			return std::pair{ Container::moving_platforms, *id };
		case WorldIndex::Kind::gpe:
		case WorldIndex::Kind::destructible:
		case WorldIndex::Kind::flip_flop:
		case WorldIndex::Kind::old_base:
		case WorldIndex::Kind::enviro:
			break;
	}
	return std::pair{ Container::gpe_states, *id };
}

void WorldStateAdapter::add_hooks(const AddHook& add, std::function<void()> held)
{
	for (const Saved& kind : saved)
	{
		add(
			hook_path(kind.klass, kind.writer),
			[this, kind = kind.kind](ue::Call& call)
			{
				if (!m_world->writer_started(written(kind, call.object())))
				{
					call.skip();
				}
			},
			[this](ue::Call&)
			{
				m_world->writer_ended();
			});
		add(hook_path(kind.klass, kind.reader), {},
			[this, kind = kind.kind](ue::Call& call)
			{
				loaded(kind, call.object());
			});
	}
	add(
		hook_path(rope_class, L"ReceiveEndPlay"),
		[this](ue::Call&)
		{
			m_world->unload_started();
		},
		[this](ue::Call&)
		{
			m_world->unload_ended();
		});
	add(hook_path(platform_class, L"MoveToDestination"),
		[this](ue::Call& call)
		{
			// move()'s own call alone is applied; any other move, nested in it or not, is this machine's game's own
			m_applied_moves.started(
				ue::Weak::from(call.object()).pack(), call.object() == std::exchange(m_moving, nullptr));
			// A load's move is instant, and only one that plays is sent at its start
			const bool* instant = call.param<bool>(L"Instant");
			if (instant == nullptr || *instant)
			{
				return;
			}
			const auto* parameters = static_cast<const std::byte*>(call.param_address(L"Parameters"));
			const MoveLayout* layout = move_layout(call.object());
			UObject* component = m_reflected.object_field(call.object(), L"BP_MovingPlatform_SerializableComponent");
			const auto entry = component != nullptr ? written(WorldIndex::Kind::platform, component) : std::nullopt;
			if (parameters == nullptr || layout == nullptr || !entry)
			{
				return;
			}
			std::uint8_t destination = 0;
			std::memcpy(&destination, parameters + layout->destination.offset, sizeof(destination));
			m_world->move_started(entry->second, destination, *instant);
		},
		{});
	for (const Ride& ride : rides)
	{
		add(hook_path(ride.klass, ride.start),
			[this](ue::Call& call)
			{
				m_applied_moves.begun(ue::Weak::from(call.object()).pack());
			},
			{});
		add(hook_path(ride.klass, ride.end),
			[this, base = ride.runs_base](ue::Call& call)
			{
				ride_ended(call, base);
			},
			{});
	}
	add(
		hook_path(instance_class, L"UnlockSpawnPointForCurrentLevel"),
		[this](ue::Call&)
		{
			m_spawn_counts = spawn_counts();
		},
		[this](ue::Call& call)
		{
			// A gameplay tag is its name alone (checked with the containers)
			const auto* tag = static_cast<const ue::FName*>(call.param_address(L"SpawnPointTag"));
			if (tag == nullptr)
			{
				return;
			}
			for (const auto& [level, count] : spawn_counts())
			{
				const auto before
					= std::ranges::find(m_spawn_counts, level, &std::pair<ue::FName, std::int32_t>::first);
				if (before == m_spawn_counts.end() || before->second < count)
				{
					m_world->spawn_point_added(text_of(level), text_of(*tag));
					return;
				}
			}
		});
	add(
		hook_path(instance_class, L"AddToUnlockedMapSections"),
		[this](ue::Call&)
		{
			m_sections = sections_count();
		},
		[this](ue::Call& call)
		{
			const std::uint8_t* section = call.param<std::uint8_t>(L"SectionGrayscale");
			if (section != nullptr && sections_count() > m_sections)
			{
				m_world->map_section_added(*section);
			}
		});
	for (const Shared& function : shared)
	{
		add(
			function.path,
			[this, called = function.call](ue::Call&)
			{
				m_world->call_started(called);
			},
			[this](ue::Call&)
			{
				m_world->call_ended();
			});
	}
	add(hook_path(interaction_system_class, L"OnInteract"),
		[this, held = std::move(held)](ue::Call& call)
		{
			UObject* chest = chest_of(call.object());
			const std::optional<ue::FName> id
				= chest != nullptr ? m_reflected.read<ue::FName>(chest, L"ObjectGlobalID") : std::nullopt;
			if (!id)
			{
				return;
			}
			switch (m_world->pressed(text_of(*id)))
			{
				case WorldState::Press::go:
					return;
				case WorldState::Press::held:
					held();
					break;
				case WorldState::Press::claimed:
					break;
			}
			call.skip();
		},
		{});
	for (const std::wstring_view function : opener_only)
	{
		add(hook_path(chest_path, function),
			[this](ue::Call& call)
			{
				if (call.object() == m_opening)
				{
					call.skip();
				}
			},
			{});
	}
	add(hook_path(document_class, L"OnInteractionRequested"),
		[this](ue::Call& call)
		{
			UObject* const* reader = call.param<UObject*>(L"InteractingWorldCharacter");
			const std::optional<ue::FName> id = reader != nullptr && *reader != nullptr
													? m_reflected.read<ue::FName>(call.object(), L"ObjectGlobalID")
													: std::nullopt;
			if (id)
			{
				m_world->reading_started(text_of(*id));
			}
		},
		{});
	for (const std::wstring_view klass : { document_class, reading_cube_class })
	{
		add(
			hook_path(klass, L"OnPutAwayDocument"),
			[this](ue::Call& call)
			{
				if (m_put_aways++ == 0 && m_world->read_elsewhere())
				{
					m_read_elsewhere = call.object();
					core::log::trace("world: another player read this document first: its journal item and game "
									 "action after reading are that player's");
				}
			},
			[this](ue::Call&)
			{
				if (m_put_aways != 0 && --m_put_aways == 0)
				{
					m_read_elsewhere = nullptr;
					m_world->reading_ended();
				}
			});
	}
	// The cube's put away adds its journal item and shows its loot only for a valid name
	add(hook_path(reading_cube_class, L"GetJournalItemHardcodedName"), {},
		[this](ue::Call& call)
		{
			if (m_read_elsewhere == nullptr || call.object() != m_read_elsewhere)
			{
				return;
			}
			if (auto* name = call.param<ue::FName>(L"Name"); name != nullptr)
			{
				*name = ue::FName{};
			}
		});
	// Every game action through the library passes here: the parameter is looked up only inside such a put away
	add(execute_wrapper_path,
		[this](ue::Call& call)
		{
			if (m_read_elsewhere == nullptr)
			{
				return;
			}
			UObject* const* context = call.param<UObject*>(L"__WorldContext");
			if (context != nullptr && *context == m_read_elsewhere)
			{
				call.skip();
			}
		},
		{});
	for (const ZoneStart& zone : zone_starts)
	{
		add(hook_path(zone_class, zone.start), {},
			[this, playing = zone.playing](ue::Call& call)
			{
				const std::optional<std::string> key = zone_key(call.object());
				if (key && m_reflected.read_bool(call.object(), playing).value_or(false))
				{
					m_world->zone_started(*key);
				}
			});
		add(hook_path(zone_class, zone.should), {},
			[this](ue::Call& call)
			{
				bool* result = call.param<bool>(L"Result");
				const std::optional<std::string> key
					= result != nullptr && *result ? zone_key(call.object()) : std::nullopt;
				if (key && m_world->zone_held(*key))
				{
					*result = false;
				}
			});
	}
	add(hook_path(zone_class, L"OnGameActionExecuted"), {},
		[this](ue::Call& call)
		{
			UObject* zone = call.object();
			if (!m_reflected.read_bool(zone, zone_starts[0].playing).value_or(true)
				&& !m_reflected.read_bool(zone, zone_starts[1].playing).value_or(true))
			{
				if (const std::optional<std::string> key = zone_key(zone))
				{
					m_world->zone_ended(*key);
				}
			}
		});
	add(hook_path(zone_class, L"ReceiveEndPlay"), {},
		[this](ue::Call& call)
		{
			if (const std::optional<std::string> key = zone_key(call.object()))
			{
				m_world->zone_ended(*key);
			}
		});
}

std::optional<std::string> WorldStateAdapter::zone_key(UObject* zone)
{
	UObject* serializable = m_reflected.object_field(zone, L"BP_Interaction_SerializableComponent");
	const std::optional<ue::FName> id
		= serializable != nullptr ? m_reflected.read<ue::FName>(serializable, L"GlobalObjectID") : std::nullopt;
	return id ? std::optional(text_of(*id)) : std::nullopt;
}

std::optional<std::pair<Container, ue::FName>> WorldStateAdapter::loaded(WorldIndex::Kind kind, UObject* object)
{
	const auto key = key_of(kind, object);
	if (key)
	{
		m_index.record(key->first, key_number(key->second), { kind, ue::Weak::from(object).pack() });
	}
	return key;
}

std::optional<std::pair<Container, std::string>> WorldStateAdapter::written(WorldIndex::Kind kind, UObject* object)
{
	const auto key = loaded(kind, object);
	if (!key)
	{
		return std::nullopt;
	}
	return std::pair{ key->first, text_of(key->second) };
}

void WorldStateAdapter::map_changed()
{
	m_index.prune();
	m_applied_moves.prune();
}

void WorldStateAdapter::ride_ended(ue::Call& end, bool base)
{
	UObject* platform = end.object();
	if (!m_applied_moves.ended(ue::Weak::from(platform).pack())
		|| m_reflected.read_bool(platform, L"IsPlayerLocked").value_or(true))
	{
		return;
	}
	// The end feedback undoes a start that never ran here; the base's end is the platform's own
	ue::Frame* own = base ? m_reflected.static_frame(ride_class, L"OnMovementDone") : nullptr;
	const bool* instant = end.param<bool>(L"Instant");
	if (base && (own == nullptr || instant == nullptr))
	{
		return;
	}
	end.skip();
	if (own != nullptr)
	{
		own->set<bool>(L"Instant", *instant);
		call(own, platform);
	}
}

UObject* WorldStateAdapter::chest_of(UObject* system)
{
	const ue::reflection::Property* active = m_reflected.field(system, L"ActiveInteraction");
	if (active == nullptr || active->class_name != L"InterfaceProperty")
	{
		return nullptr;
	}
	// A script interface holds its object first
	UObject* object = nullptr;
	std::memcpy(&object, reinterpret_cast<const std::byte*>(system) + active->offset, sizeof(object));
	return object != nullptr && !ue::objects::is_garbage(object) && is_a(object, chest_class) ? object : nullptr;
}

const WorldStateAdapter::Containers* WorldStateAdapter::containers()
{
	if (m_containers)
	{
		return &*m_containers;
	}
	const UObject* instance = m_game.game_instance();
	if (instance == nullptr)
	{
		return nullptr;
	}
	const ue::UStruct* klass = access::struct_of(instance);
	const auto map = [&](std::wstring_view name, const ue::TypeSpec& value) -> std::optional<ue::maps::Map>
	{
		const ue::reflection::Property property = ue::reflection::find_property(klass, name);
		if (!property)
		{
			warn_once("world: no " + core::text::to_utf8(name) + " on the GameInstance");
			return std::nullopt;
		}
		auto found = ue::maps::Map::of(property, value);
		if (!found)
		{
			warn_once("world: " + found.error());
			return std::nullopt;
		}
		return std::move(*found);
	};
	auto interacted = map(L"InteractedObjects", ue::type_spec<bool>());
	auto transient_interacted = map(L"TransientInteractedObjects", ue::type_spec<bool>());
	auto gpe_states = map(L"GPE_States", ue::type_spec<bool>());
	auto moving_platforms = map(L"MovingPlatformsStates", ue::type_spec<std::uint8_t>());
	auto spawn_points = map(L"UnlockedSpawnPoints", spawn_points_value);
	if (!interacted || !transient_interacted || !gpe_states || !moving_platforms || !spawn_points)
	{
		return nullptr;
	}
	const ue::UStruct* level = ue::reflection::struct_of(spawn_points->value());
	ue::reflection::Property level_name = ue::reflection::find_property_prefix(level, L"LevelAssetName");
	ue::reflection::Property tags = ue::reflection::find_property_prefix(level, L"SpawnPointTags");
	const ue::reflection::Property tag = ue::reflection::array_inner(tags);
	const ue::reflection::Property tag_name = ue::reflection::find_property(ue::reflection::struct_of(tag), L"TagName");
	ue::reflection::Property sections = ue::reflection::find_property(klass, L"UnlockedMapSections");
	// A gameplay tag is its name alone, so a level's tags are laid out as an array of names
	if (!ue::reflection::type_matches(level_name, ue::type_spec<ue::FName>()) || tags.class_name != L"ArrayProperty"
		|| tag.element_size != static_cast<std::int32_t>(sizeof(ue::FName))
		|| !ue::reflection::type_matches(tag_name, ue::type_spec<ue::FName>()) || tag_name.offset != 0
		|| sections.class_name != L"ArrayProperty"
		|| !ue::reflection::type_matches(ue::reflection::array_inner(sections), ue::type_spec<std::uint8_t>()))
	{
		warn_once("world: UnlockedSpawnPoints or UnlockedMapSections is not laid out as expected");
		return nullptr;
	}
	m_containers.emplace(Containers{ .interacted = std::move(*interacted),
		.transient_interacted = std::move(*transient_interacted),
		.gpe_states = std::move(*gpe_states),
		.moving_platforms = std::move(*moving_platforms),
		.spawn_points = std::move(*spawn_points),
		.level_name = std::move(level_name),
		.tags = std::move(tags),
		.sections = std::move(sections) });
	return &*m_containers;
}

const WorldStateAdapter::MoveLayout* WorldStateAdapter::move_layout(const UObject* platform)
{
	if (m_move)
	{
		return &*m_move;
	}
	const ue::reflection::Property* current = m_reflected.field(platform, L"CurrentParameters");
	if (current == nullptr)
	{
		return nullptr;
	}
	const ue::UStruct* type = ue::reflection::struct_of(*current);
	MoveLayout layout{ .parameters = *current,
		.spline = ue::reflection::find_property_prefix(type, L"Spline"),
		.destination = ue::reflection::find_property_prefix(type, L"Destination"),
		.duration = ue::reflection::find_property_prefix(type, L"Duration") };
	if (!ue::reflection::type_matches(layout.spline, ue::type_spec<UObject*>())
		|| !ue::reflection::type_matches(layout.destination, ue::type_spec<std::uint8_t>())
		|| !ue::reflection::type_matches(layout.duration, ue::type_spec<double>()))
	{
		warn_once("world: S_GPE_MovingAlongSplineParameters is not laid out as expected");
		return nullptr;
	}
	m_move.emplace(std::move(layout));
	return &*m_move;
}

std::optional<std::uint8_t> WorldStateAdapter::entry(Container container, std::string_view key)
{
	UObject* instance = m_game.game_instance();
	const Containers* maps = containers();
	const std::optional<ue::FName> id = maps != nullptr ? name(key) : std::nullopt;
	if (!id)
	{
		return std::nullopt;
	}
	const auto* value = static_cast<const std::uint8_t*>(maps->of(container).find(instance, *id));
	if (value == nullptr)
	{
		return std::nullopt;
	}
	// A bool in a map is a whole byte
	return container == Container::moving_platforms ? *value : static_cast<std::uint8_t>(*value != 0 ? 1 : 0);
}

WorldGame::Written WorldStateAdapter::write(
	Container container, std::string_view key, std::uint8_t value, bool on_object)
{
	UObject* instance = m_game.game_instance();
	const Containers* maps = containers();
	const std::optional<ue::FName> id = maps != nullptr ? name(key) : std::nullopt;
	if (!id)
	{
		return Written::failed;
	}
	const std::optional<WorldIndex::Object> object
		= on_object ? m_index.find(container, key_number(*id)) : std::nullopt;
	UObject* loaded = object ? ue::Weak::unpack(object->ref).get() : nullptr;
	if (loaded != nullptr && object->kind == WorldIndex::Kind::old_base && value != 0 && play_opening(loaded, key))
	{
		return Written::shown;
	}
	const bool flag = value != 0;
	const void* written = container == Container::moving_platforms ? static_cast<const void*>(&value) : &flag;
	if (!maps->of(container).add(instance, *id, written))
	{
		return Written::failed;
	}
	if (loaded == nullptr)
	{
		return Written::stored;
	}
	if (object->kind == WorldIndex::Kind::destructible && m_breaking && m_breaking(owner_of(loaded)))
	{
		core::log::trace("world: the destructible '{}' breaks here already: its break finishes it", key);
		return Written::stored;
	}
	if (!show(object->kind, loaded, value))
	{
		// The container has it: the object shows it when it loads again
		core::log::warn("world: the {} '{}' could not show its entry", to_string(object->kind), key);
		return Written::stored;
	}
	return Written::shown;
}

bool WorldStateAdapter::play_opening(UObject* chest, std::string_view key)
{
	if (!is_a(chest, chest_class))
	{
		return false;
	}
	// The opening only checks that a world character pressed: this machine's own stands in for the opener's
	UObject* character = access::first_player(chest, L"GetPlayerCharacter");
	ue::Frame* interaction = m_reflected.frame(chest, L"OnInteractionRequested");
	if (character == nullptr || !is_a(character, world_character_class) || interaction == nullptr)
	{
		core::log::trace("world: no world character here: the chest '{}' is shown as a load shows it", key);
		return false;
	}
	interaction->set<UObject*>(L"InteractingWorldCharacter", character).set<bool>(L"Instant", false);
	m_opening = chest;
	const bool called = call(interaction, chest);
	m_opening = nullptr;
	if (called && entry(Container::interacted, key) == 1)
	{
		return true;
	}
	core::log::warn("world: the chest '{}' did not open here: it is shown as a load shows it", key);
	return false;
}

bool WorldStateAdapter::show(WorldIndex::Kind kind, UObject* object, std::uint8_t value)
{
	switch (kind)
	{
		case WorldIndex::Kind::old_base:
			if (value != 0 && is_a(object, free_aim_button_class))
			{
				ue::Frame* trigger = m_reflected.frame(object, L"TriggerTargets");
				if (trigger == nullptr)
				{
					return false;
				}
				trigger->set<bool>(L"Instant", false);
				return call(trigger, object);
			}
			return call(m_reflected.frame(object, L"UpdateInteractionState"), object);
		case WorldIndex::Kind::interaction:
		{
			UObject* owner = owner_of(object);
			if (value == 0 && !untoggle(owner))
			{
				return false;
			}
			return state_loaded(owner, L"OnObjectInteractionStateLoaded", L"InteractionState", value != 0);
		}
		case WorldIndex::Kind::level_sequence:
			return state_loaded(owner_of(object), L"OnSequenceStateLoaded", L"State", value != 0);
		case WorldIndex::Kind::gpe:
			return activate(owner_of(object), value != 0);
		case WorldIndex::Kind::destructible:
		{
			// It reads its component's entry and breaks for true
			UObject* owner = owner_of(object);
			return call(m_reflected.frame(owner, L"ForceUpdateDamageableElementState"), owner);
		}
		case WorldIndex::Kind::flip_flop:
			return flip_flop(object, value != 0);
		case WorldIndex::Kind::platform:
			return move(owner_of(object), value);
		case WorldIndex::Kind::enviro:
		{
			// What its begin play runs after the read: a shot one that does not respawn stays shot
			const std::optional<bool> stays = m_reflected.read_bool(object, L"DoesntRespawnIfInteracted");
			if (!stays || !state_loaded(object, L"OnObjectInteractionStateLoaded", L"InteractionState", value != 0))
			{
				return false;
			}
			return value == 0 || !*stays || call(m_reflected.frame(object, L"InteractedStateAfterShot"), object);
		}
	}
	return false;
}

bool WorldStateAdapter::state_loaded(
	UObject* owner, std::wstring_view function, std::wstring_view parameter, bool value)
{
	if (owner == nullptr)
	{
		return false;
	}
	if (ue::reflection::find_function(ue::objects::class_of(owner), function) == nullptr)
	{
		return true;
	}
	ue::Frame* loaded = m_reflected.frame(owner, function);
	if (loaded == nullptr)
	{
		return false;
	}
	loaded->set<bool>(parameter, value);
	return call(loaded, owner);
}

bool WorldStateAdapter::untoggle(UObject* owner)
{
	if (!is_a(owner, toggle_class) || !m_reflected.read_bool(owner, L"HasActivatedGPEs").value_or(false))
	{
		return true;
	}
	ue::Frame* interaction = m_reflected.frame(owner, L"OnInteractionRequested");
	if (interaction == nullptr)
	{
		return false;
	}
	interaction->set<UObject*>(L"InteractingWorldCharacter", nullptr).set<bool>(L"Instant", true);
	return call(interaction, owner);
}

bool WorldStateAdapter::activate(UObject* owner, bool value)
{
	ue::Frame* get = m_reflected.frame(owner, L"GPE_GetActivationComponent");
	if (!call(get, owner))
	{
		return false;
	}
	UObject* component = get->get<UObject*>(L"ActivationComponent").value_or(nullptr);
	const std::optional<bool> active = m_reflected.call_bool(component, L"IsActivated");
	if (!active)
	{
		return false;
	}
	if (*active == value)
	{
		return true;
	}
	ue::Frame* change = m_reflected.frame(component, value ? L"AddActivation" : L"RemoveActivation");
	if (change == nullptr)
	{
		return false;
	}
	change->set<UObject*>(L"Activator", owner).set<bool>(L"Instant", true);
	if (value)
	{
		change->set_string(L"DebugName", activation_name);
	}
	return call(change, component);
}

bool WorldStateAdapter::flip_flop(UObject* controller, bool value)
{
	// Its read adds its activations for true but never removes them: for false, ProcessGPE removes each while the
	// flag still says it sends them, and the read then clears the flag
	if (!value && m_reflected.read_bool(controller, L"IsSendingActivation").value_or(false))
	{
		const ue::reflection::Property* targets = m_reflected.field(controller, L"GameplayElementsToActivate");
		const ue::reflection::Property actors
			= targets != nullptr ? ue::reflection::find_property(ue::reflection::struct_of(*targets), L"actorArray")
								 : ue::reflection::Property{};
		ue::Frame* process = m_reflected.frame(controller, L"ProcessGPE");
		if (actors.class_name != L"ArrayProperty" || process == nullptr)
		{
			warn_once("world: a flip-flop's targets cannot be read");
			return false;
		}
		for (UObject* target : objects_of(array_at(controller, targets->offset + actors.offset)))
		{
			process->set<UObject*>(L"GPEActor", target).set<bool>(L"Instant", true);
			if (!call(process, controller))
			{
				return false;
			}
		}
	}
	return call(m_reflected.frame(controller, L"ReadState"), controller);
}

bool WorldStateAdapter::move(UObject* platform, std::uint8_t destination)
{
	const MoveLayout* layout = platform != nullptr ? move_layout(platform) : nullptr;
	if (layout == nullptr)
	{
		return false;
	}
	std::uint8_t current = 0;
	std::memcpy(&current,
		reinterpret_cast<const std::byte*>(platform) + layout->parameters.offset + layout->destination.offset,
		sizeof(current));
	if (current == destination)
	{
		return true;
	}
	ue::Frame* spline_of = m_reflected.frame(platform, L"GetMovingSpline");
	const std::optional<double> duration = m_reflected.read<double>(platform, L"Duration");
	ue::Frame* to = m_reflected.frame(platform, L"MoveToDestination");
	if (!call(spline_of, platform) || !duration || to == nullptr)
	{
		return false;
	}
	// The move a call makes: from where it stands, over its own duration
	UObject* spline = spline_of->get<UObject*>(L"Spline").value_or(nullptr);
	std::vector<std::byte> parameters(static_cast<std::size_t>(layout->parameters.element_size));
	std::memcpy(parameters.data() + layout->spline.offset, &spline, sizeof(spline));
	std::memcpy(parameters.data() + layout->destination.offset, &destination, sizeof(destination));
	std::memcpy(parameters.data() + layout->duration.offset, &*duration, sizeof(*duration));
	to->set<bool>(L"Instant", false).set_struct(L"Parameters", move_parameters, parameters);
	m_moving = platform;
	const bool moved = call(to, platform);
	m_moving = nullptr;
	return moved;
}

WorldGame::Added WorldStateAdapter::add_spawn_point(std::string_view level, std::string_view tag)
{
	UObject* instance = m_game.game_instance();
	const Containers* maps = containers();
	const std::optional<ue::FName> level_name = maps != nullptr ? name(level) : std::nullopt;
	const std::optional<ue::FName> tag_name = level_name ? name(tag) : std::nullopt;
	if (!tag_name)
	{
		return Added::failed;
	}
	const ue::maps::Map& points = maps->spawn_points;
	std::vector<std::byte> value(static_cast<std::size_t>(points.value().element_size));
	std::vector<ue::FName> tags;
	if (const auto* found = static_cast<const std::byte*>(points.find(instance, *level_name)))
	{
		const ue::ArrayHeader array = array_at(found, maps->tags.offset);
		const auto* first = static_cast<const ue::FName*>(array.data);
		if (first != nullptr && array.num > 0)
		{
			tags.assign(first, first + array.num);
		}
		if (std::ranges::contains(tags, *tag_name))
		{
			return Added::present;
		}
		std::memcpy(value.data(), found, value.size());
	}
	tags.push_back(*tag_name);
	// The engine copies the value, its array into its own memory, and only reads ours
	const ue::ArrayHeader array{ tags.data(), static_cast<std::int32_t>(tags.size()),
		static_cast<std::int32_t>(tags.size()) };
	std::memcpy(value.data() + maps->level_name.offset, &*level_name, sizeof(*level_name));
	std::memcpy(value.data() + maps->tags.offset, &array, sizeof(array));
	return points.add(instance, *level_name, value.data()) ? Added::added : Added::failed;
}

std::vector<std::pair<ue::FName, std::int32_t>> WorldStateAdapter::spawn_counts()
{
	UObject* instance = m_game.game_instance();
	const Containers* maps = containers();
	std::vector<std::pair<ue::FName, std::int32_t>> counts;
	if (maps == nullptr)
	{
		return counts;
	}
	for (const auto& [level, value] : maps->spawn_points.pairs(instance))
	{
		counts.emplace_back(level, array_at(value, maps->tags.offset).num);
	}
	return counts;
}

std::int32_t WorldStateAdapter::sections_count()
{
	UObject* instance = m_game.game_instance();
	const Containers* maps = containers();
	return maps != nullptr ? array_at(instance, maps->sections.offset).num : 0;
}

WorldGame::Added WorldStateAdapter::add_map_section(std::uint8_t section)
{
	UObject* instance = m_game.game_instance();
	const Containers* maps = containers();
	if (maps == nullptr)
	{
		return Added::failed;
	}
	const auto unlocked = [&]
	{
		const ue::ArrayHeader array = array_at(instance, maps->sections.offset);
		return std::span(
			static_cast<const std::uint8_t*>(array.data), static_cast<std::size_t>(std::max(array.num, 0)));
	};
	if (std::ranges::contains(unlocked(), section))
	{
		return Added::present;
	}
	ue::Frame* add = m_reflected.frame(instance, L"AddToUnlockedMapSections");
	if (add == nullptr)
	{
		return Added::failed;
	}
	add->set<std::uint8_t>(L"SectionGrayscale", section);
	return call(add, instance) && std::ranges::contains(unlocked(), section) ? Added::added : Added::failed;
}

bool WorldStateAdapter::rest()
{
	UObject* instance = m_game.game_instance();
	return call(m_reflected.frame(instance, L"ResetStateByRestPointUsed"), instance);
}

bool WorldStateAdapter::controller()
{
	return m_game.world_controller() != nullptr;
}

bool WorldStateAdapter::heal(HealKind kind, HealShow show)
{
	UObject* controller = m_game.world_controller();
	const HealScreens screens = heal_screens();
	bool healed = false;
	if (kind == HealKind::party)
	{
		healed = call(m_reflected.frame(controller, L"HealParty"), controller);
	}
	else
	{
		UObject* characters = m_reflected.object_field(controller, L"AC_jRPG_CharactersManager");
		healed = call(m_reflected.frame(characters, L"FullHealAllCharacters"), characters);
	}
	if (healed)
	{
		const bool sounded = show_heal(kind, screens);
		if (show != HealShow::none)
		{
			play_heal(show, true, !sounded);
		}
	}
	return healed;
}

void WorldStateAdapter::healed_here(HealShow show)
{
	play_heal(show, false, false);
}

void WorldStateAdapter::play_heal(HealShow show, bool own, bool sound)
{
	UObject* burst = asset(heal_burst_path);
	UObject* petals = asset(heal_petals_path);
	ue::Frame* spawn = m_reflected.static_frame(niagara_library, L"SpawnSystemAtLocation");
	const std::vector<UObject*> characters = m_characters ? m_characters(own) : std::vector<UObject*>{};
	const auto set = [&](UObject* component, const EffectParameter& parameter)
	{
		const std::optional<ue::FName> named = m_reflected.name(std::wstring(parameter.name));
		if (!named)
		{
			return;
		}
		std::visit(
			[&]<typename T>(const T& value)
			{
				std::wstring_view function = L"SetFloatParameter";
				if constexpr (std::is_same_v<T, bool>)
				{
					function = L"SetBoolParameter";
				}
				else if constexpr (std::is_same_v<T, std::int32_t>)
				{
					function = L"SetIntParameter";
				}
				else if constexpr (std::is_same_v<T, LinearColor>)
				{
					function = L"SetColorParameter";
				}
				ue::Frame* frame = m_reflected.frame(component, function);
				if (frame == nullptr)
				{
					return;
				}
				frame->set<ue::FName>(L"ParameterName", *named);
				if constexpr (std::is_same_v<T, LinearColor>)
				{
					frame->set_struct(L"Param", L"LinearColor", std::as_bytes(std::span(&value, 1)));
				}
				else
				{
					frame->set<T>(L"Param", value);
				}
				(void)call(frame, component);
			},
			parameter.value);
	};
	for (UObject* character : characters)
	{
		ue::Frame* where = m_reflected.frame(character, L"K2_GetActorLocation");
		if (spawn == nullptr || burst == nullptr || petals == nullptr || !call(where, character))
		{
			continue;
		}
		const auto location = where->get_struct(L"ReturnValue", L"Vector");
		if (!location)
		{
			continue;
		}
		for (UObject* system : { burst, petals })
		{
			constexpr std::array<double, 3> no_rotation{ 0, 0, 0 };
			constexpr std::array<double, 3> unit_scale{ 1, 1, 1 };
			spawn->set<UObject*>(L"WorldContextObject", character)
				.set<UObject*>(L"SystemTemplate", system)
				.set_struct(L"Location", L"Vector", *location)
				.set_struct(L"Rotation", L"Rotator", std::as_bytes(std::span(no_rotation)))
				.set_struct(L"Scale", L"Vector", std::as_bytes(std::span(unit_scale)))
				.set<bool>(L"bAutoDestroy", true)
				.set<bool>(L"bAutoActivate", true)
				.set_raw(L"PoolingMethod", std::as_bytes(std::span(&pool_none, 1)))
				.set<bool>(L"bPreCullCheck", true);
			UObject* component
				= spawn->invoke_static() ? spawn->get<UObject*>(L"ReturnValue").value_or(nullptr) : nullptr;
			if (component == nullptr)
			{
				continue;
			}
			if (system == burst)
			{
				for (const EffectParameter& parameter : heal_burst)
				{
					set(component, parameter);
				}
				continue;
			}
			for (const EffectParameter& parameter : heal_petals)
			{
				set(component, parameter);
			}
			set(component, { L"Velocity", show == HealShow::rest ? rest_petals_velocity : heal_petals_velocity });
		}
	}

	UObject* context = m_game.world_controller();
	const bool rest = show == HealShow::rest;
	const ue::UClass* klass = sound && context != nullptr
								  ? m_reflected.load_class(std::wstring(rest ? rest_menu_path : elixir_count_path))
								  : nullptr;
	UObject* defaults = nullptr;
	if (klass != nullptr)
	{
		std::memcpy(&defaults, reinterpret_cast<const std::byte*>(klass) + ue::layout::uclass::class_default_object,
			sizeof(defaults));
	}
	const ue::reflection::Property* handle
		= defaults != nullptr ? m_reflected.field(defaults, rest ? L"SDRestSound" : L"SD_OnHeal") : nullptr;
	ue::Frame* play = handle != nullptr && handle->element_size >= static_cast<std::int32_t>(row_handle_size)
						  ? m_reflected.static_frame(custom_library, L"PlaySoundEventRowHandle_UI")
						  : nullptr;
	if (play != nullptr)
	{
		play->set_raw(L"DataTableRowHandle",
				std::span(reinterpret_cast<const std::byte*>(defaults) + handle->offset, row_handle_size))
			.set<UObject*>(L"__WorldContext", context);
		(void)play->invoke_static();
	}
}

UObject* WorldStateAdapter::asset(std::wstring_view path)
{
	if (UObject* found = ue::objects::find_object(path))
	{
		return found;
	}
	const auto dot = path.find(L'.');
	const auto loaded = ue::build_check::load_blocking(path.substr(0, dot), path.substr(dot + 1), false);
	if (!loaded)
	{
		warn_once(std::format("world: cannot load {}: {}", core::text::to_utf8(path), loaded.error()));
		return nullptr;
	}
	return *loaded;
}

WorldStateAdapter::HealScreens WorldStateAdapter::heal_screens()
{
	const std::optional<ue::FName> menu_class = m_reflected.name(std::wstring(rest_menu_class));
	const std::optional<ue::FName> status_class = m_reflected.name(std::wstring(team_status_class));
	const std::optional<ue::FName> page_class = m_reflected.name(std::wstring(team_page_class));
	if (!menu_class || !status_class || !page_class)
	{
		return {};
	}
	std::vector<UObject*> menus;
	HealScreens found;
	ue::objects::for_each(
		[&](UObject* object, std::int32_t)
		{
			const ue::FName klass
				= ue::objects::name_of(reinterpret_cast<const UObject*>(ue::objects::class_of(object)));
			std::vector<UObject*>* into = nullptr;
			if (klass == *menu_class)
			{
				into = &menus;
			}
			else if (klass == *status_class)
			{
				into = &found.team_statuses;
			}
			else if (klass == *page_class)
			{
				into = &found.team_pages;
			}
			if (into != nullptr && !ue::objects::is_template(object) && !ue::objects::is_garbage(object))
			{
				into->push_back(object);
			}
		});
	const auto menu = std::ranges::find_if(menus,
		[&](UObject* object)
		{
			return m_reflected.call_bool(object, L"IsInViewport").value_or(false);
		});
	found.rest_menu = menu != menus.end() ? *menu : nullptr;
	// A team status shown has its cartridge active, one hidden has it inactive (its OnShow and OnHide)
	std::erase_if(found.team_statuses,
		[&](UObject* status)
		{
			return !m_reflected.call_bool(m_reflected.object_field(status, L"OverlayHealCartridge"), L"IsActivated")
						.value_or(false);
		});
	std::erase_if(found.team_pages,
		[&](UObject* page)
		{
			return !m_reflected.call_bool(page, L"IsActivated").value_or(false);
		});
	return found;
}

bool WorldStateAdapter::show_heal(HealKind kind, const HealScreens& screens)
{
	const auto run = [&](UObject* object, std::wstring_view function)
	{
		return call(m_reflected.frame(object, function), object);
	};
	// A party heal's cartridge: its count's burst, its reload and its sound
	bool sounded = false;
	const auto cartridge = [&](UObject* owner, std::wstring_view field)
	{
		if (kind == HealKind::party)
		{
			sounded |= run(m_reflected.object_field(m_reflected.object_field(owner, field), L"HealingElixirCount"),
				L"TriggerHeal");
		}
	};
	for (UObject* status : screens.team_statuses)
	{
		cartridge(status, L"OverlayHealCartridge");
		run(status, L"LoadCharactersStates");
	}
	if (screens.rest_menu != nullptr)
	{
		run(m_reflected.object_field(screens.rest_menu, L"ConsumablesOverview"), L"LoadState");
	}
	for (UObject* page : screens.team_pages)
	{
		cartridge(page, L"OverviewHealCartridge");
		run(page, L"LoadState");
	}
	if (!screens.team_pages.empty())
	{
		run(m_reflected.object_field(m_game.world_controller(), L"GameMenuSceneActor"),
			L"UpdateCharactersVisualAlterations");
	}
	return sounded;
}

bool WorldStateAdapter::open(std::string_view chest)
{
	UObject* system = interaction_system();
	UObject* active = chest_of(system);
	const std::optional<ue::FName> id
		= active != nullptr ? m_reflected.read<ue::FName>(active, L"ObjectGlobalID") : std::nullopt;
	const std::optional<ue::FName> wanted = id ? name(chest) : std::nullopt;
	if (!wanted || *id != *wanted)
	{
		return false;
	}
	// The player's press, which the press hook lets through for this chest
	return call(m_reflected.frame(system, L"OnInteract"), system);
}

UObject* WorldStateAdapter::owner_of(UObject* component)
{
	ue::Frame* owner = m_reflected.frame(component, L"GetOwner");
	UObject* found = call(owner, component) ? owner->get<UObject*>(L"ReturnValue").value_or(nullptr) : nullptr;
	return found != nullptr && !ue::objects::is_garbage(found) ? found : nullptr;
}

UObject* WorldStateAdapter::interaction_system()
{
	return m_reflected.object_field(m_game.world_controller(), L"BP_InteractionSystem");
}

bool WorldStateAdapter::call(ue::Frame* frame, UObject* object)
{
	if (frame == nullptr || object == nullptr)
	{
		return false;
	}
	if (const auto called = frame->invoke(object); !called)
	{
		warn_once("world: " + called.error());
		return false;
	}
	return true;
}

std::optional<ue::FName> WorldStateAdapter::name(std::string_view text)
{
	return m_reflected.name(core::text::to_wide(text));
}

std::string WorldStateAdapter::text_of(ue::FName name)
{
	const std::wstring text = ue::names::to_string(name);
	m_reflected.remember_name(text, name);
	return core::text::to_utf8(text);
}

} // namespace e33::game
