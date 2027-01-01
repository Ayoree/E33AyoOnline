#include "avatar_adapter.hpp"

#include "ue_access.hpp"

#include <e33/ue/memory.hpp>
#include <e33/ue/spawn.hpp>

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <numbers>
#include <string>

namespace e33::game
{

using access::class_name;
using access::first_player;
using access::is_a;
using access::warn_once;
using ue::UObject;

namespace
{

constexpr std::wstring_view world_character_class = L"BP_jRPG_Character_World_C";
constexpr std::wstring_view esquie_class = L"BP_WorldMapCharacter_C";
constexpr std::wstring_view esquie_class_path = L"/Game/Gameplay/WorldMap/BP_WorldMapCharacter.BP_WorldMapCharacter_C";
constexpr std::wstring_view esquie_movement_table
	= L"/Game/Animations/ALS_UE5/Datatable/MovementModelTable_Esquie.MovementModelTable_Esquie";
constexpr std::wstring_view esquie_dismount_montage
	= L"/Game/Characters/NPCs/Esquie/animation/Locomotion/Esquie_Unmount_Montage.Esquie_Unmount_Montage";
// MovementModelTable_Esquie's rows by E_WorldMap_MovementMode, as ChangeMovementMode picks them
constexpr std::array<std::wstring_view, 3> esquie_movement_rows{ L"Normal", L"Boat", L"Fly" };
constexpr float esquie_wet = 5.0f; // the Sweat its owner's landing in the sea gives the mesh's materials
// EMovementMode
constexpr std::uint8_t move_none = 0;
constexpr std::uint8_t move_walking = 1;
constexpr std::wstring_view climbing_graph = L"ABP_Climbing_V2_C";
constexpr std::wstring_view rope_graph = L"ABP_Rope_C";
constexpr std::wstring_view world_characters_table
	= L"/Game/jRPGTemplate/Datatables/DT_jRPG_WorldCharacters.DT_jRPG_WorldCharacters";
constexpr std::wstring_view definitions_table
	= L"/Game/jRPGTemplate/Datatables/DT_jRPG_CharacterDefinitions.DT_jRPG_CharacterDefinitions";
constexpr std::wstring_view load_request_class
	= L"/Game/Gameplay/CompanionAI/Components/BP_LoadClassAssetRequest.BP_LoadClassAssetRequest_C";
constexpr std::wstring_view rope_actor_class
	= L"/Game/Gameplay/Exploration/ExplorationCapacities/GrappleHook/BP_GrappleHook_Rope.BP_GrappleHook_Rope_C";
constexpr std::wstring_view ai_controller_class = L"/Script/AIModule.AIController";
constexpr std::wstring_view data_table_library = L"/Script/Engine.DataTableFunctionLibrary";
constexpr std::wstring_view kismet_math = L"/Script/Engine.KismetMathLibrary";

// An actor's and its class's object indexes, which a crash dump's objects are matched against
std::string indexes(const UObject* actor)
{
	return std::format("actor #{}, class #{}", ue::objects::index_of(actor),
		ue::objects::index_of(reinterpret_cast<const UObject*>(ue::objects::class_of(actor))));
}

// Free aim: the names the shooter's Blueprints use. The world character's skin component builds the ring; the
// companion's inherits it.
constexpr std::wstring_view world_skin = L"BP_CharacterSkinComponent";
constexpr std::wstring_view avatar_skin = L"BP_CinematicCharacterSkinComponent";
// The hero skin of the companions, the camp's heroes and a cinematic's; no subclass
constexpr std::wstring_view hero_skin_class
	= L"/Game/Gameplay/CharacterCustomization/Blueprints/"
	  L"BP_CinematicCharacterSkinComponent.BP_CinematicCharacterSkinComponent_C";
// Hard references of BP_FreeAim_C, loaded wherever a world character is
constexpr std::wstring_view projectile_class
	= L"/Game/Gameplay/WorldSkills/BP_WorldSkill_Syph_Arrow.BP_WorldSkill_Syph_Arrow_C";
constexpr std::wstring_view shot_sound
	= L"/Game/Audio/MetaSound/SFX/MainCharacters/Common/FreeAim/SFX_CHAR_FreeAim_Shot.SFX_CHAR_FreeAim_Shot";
// The ring's and the beam's PowerMinColor: their colour over Conv_DoubleToLinearColor(10), alpha too
constexpr float power_min_divisor = 10;

constexpr double teleport_margin_cm = 300;
constexpr double look_ahead_cm = 500;
constexpr double head_cm = 70;

// ECollisionEnabled::NoCollision, ERootMotionMode::IgnoreRootMotion, EAutoPossessAI::Disabled,
// EMontagePlayReturnType::MontageLength
constexpr std::uint8_t collision_none = 0;
constexpr std::uint8_t ignore_root_motion = 1;
constexpr std::uint8_t possess_disabled = 0;
constexpr std::uint8_t montage_length = 0;
// ERelativeTransformSpace::RTS_World; ESpawnActorCollisionHandlingMethod::Undefined and
// ESpawnActorScaleMethod::OverrideRootScale, as SpawnProjectile spawns
constexpr std::uint8_t world_space = 0;
constexpr std::uint8_t spawn_collision_default = 0;
constexpr std::uint8_t spawn_scale_override = 0;

// The name tags
constexpr std::wstring_view widget_component_class = L"/Script/UMG.WidgetComponent";
constexpr std::wstring_view tag_text_class
	= L"/Game/UI/Widgets/CommonElements/ScalingText/WBP_WrappingText.WBP_WrappingText_C";
constexpr std::wstring_view tag_style = L"/Game/UI/Resources/Styles/Text/Body/Outline/CTS_B3_Outline.CTS_B3_Outline_C";
constexpr std::wstring_view widget_library = L"/Script/UMG.WidgetBlueprintLibrary";
constexpr std::wstring_view text_library = L"/Script/Engine.KismetTextLibrary";
constexpr double tag_above_cm = 30;
constexpr double tag_max_width = 600; // the class default, 0, leaves its size box no width
constexpr std::uint8_t justify_center = 1; // ETextJustify::Center
constexpr std::uint8_t widget_space_screen = 1; // EWidgetSpace::Screen
constexpr std::uint8_t slate_collapsed = 1; // ESlateVisibility
constexpr std::uint8_t slate_hit_test_invisible = 3;

std::uint64_t path_hash(const std::wstring& path)
{
	return name_hash(path);
}

template<typename T> std::span<const std::byte> bytes_of(const T& value)
{
	return std::as_bytes(std::span(&value, 1));
}

// "/Game/A/B.B_C", possibly as `Class'/Game/A/B.B_C'` or in quotes; empty for none.
std::wstring clean_path(std::wstring text)
{
	if (const auto open = text.find(L'\''); open != std::wstring::npos)
	{
		const auto close = text.rfind(L'\'');
		text = close > open ? text.substr(open + 1, close - open - 1) : std::wstring();
	}
	std::erase(text, L'"');
	return text == L"None" ? std::wstring() : text;
}

template<typename T> std::optional<T> struct_value(const std::expected<std::span<const std::byte>, std::string>& bytes)
{
	if (!bytes || bytes->size() != sizeof(T))
	{
		return std::nullopt;
	}
	T out;
	std::memcpy(&out, bytes->data(), sizeof(out));
	return out;
}

// No colour change: the ring keeps the colours its components were made with
void uncoloured(motion::AimSample& aim)
{
	aim.coloured = false;
	aim.colour = {};
	aim.rotation_rate = 0;
	aim.glow = 0;
}

bool same_colour(const motion::AimSample& a, const motion::AimSample& b)
{
	return a.coloured == b.coloured && a.colour == b.colour && a.rotation_rate == b.rotation_rate && a.glow == b.glow;
}

motion::Color power_min(const motion::Color& colour)
{
	return { colour.r / power_min_divisor, colour.g / power_min_divisor, colour.b / power_min_divisor,
		colour.a / power_min_divisor };
}

} // namespace

AvatarAdapter::AvatarAdapter(GameAdapter& game, Montages& montages) : m_game(game), m_montages(montages)
{}

AvatarAdapter::~AvatarAdapter() = default;

ue::Frame* AvatarAdapter::frame(const UObject* object, std::wstring_view function)
{
	return m_reflected.frame(object, function);
}

ue::Frame* AvatarAdapter::static_frame(std::wstring_view klass, std::wstring_view function)
{
	return m_reflected.static_frame(klass, function);
}

const ue::reflection::Property* AvatarAdapter::field(const UObject* object, std::wstring_view name)
{
	return m_reflected.field(object, name);
}

template<typename T> std::optional<T> AvatarAdapter::read(const UObject* object, std::wstring_view name)
{
	return m_reflected.read<T>(object, name);
}

template<typename T> bool AvatarAdapter::write(UObject* object, std::wstring_view name, const T& value)
{
	return m_reflected.write(object, name, value);
}

std::optional<bool> AvatarAdapter::read_bool(const UObject* object, std::wstring_view name)
{
	return m_reflected.read_bool(object, name);
}

bool AvatarAdapter::write_bool(UObject* object, std::wstring_view name, bool value)
{
	return m_reflected.write_bool(object, name, value);
}

UObject* AvatarAdapter::object_field(const UObject* object, std::wstring_view name)
{
	return m_reflected.object_field(object, name);
}

std::optional<ue::FName> AvatarAdapter::name(const std::wstring& text)
{
	return m_reflected.name(text);
}

UObject* AvatarAdapter::local_pawn()
{
	UObject* instance = m_game.game_instance();
	return instance != nullptr ? first_player(instance, L"GetPlayerPawn") : nullptr;
}

std::optional<AvatarAdapter::Vec> AvatarAdapter::location(UObject* actor)
{
	ue::Frame* get = frame(actor, L"K2_GetActorLocation");
	if (get == nullptr || !get->invoke(actor))
	{
		return std::nullopt;
	}
	const auto bytes = get->get_struct(L"ReturnValue", L"Vector");
	if (!bytes || bytes->size() != sizeof(Vec))
	{
		return std::nullopt;
	}
	Vec out;
	std::memcpy(&out, bytes->data(), sizeof(out));
	return out;
}

std::optional<std::uint64_t> AvatarAdapter::map_of(const UObject* pawn)
{
	const UObject* level = ue::objects::outer_of(pawn);
	if (level == nullptr)
	{
		return std::nullopt;
	}
	return path_hash(ue::objects::path_of(level));
}

std::optional<std::uint64_t> AvatarAdapter::map()
{
	UObject* pawn = local_pawn();
	return pawn != nullptr ? map_of(pawn) : std::nullopt;
}

void AvatarAdapter::set_active(bool active)
{
	m_active = active;
	if (!active)
	{
		m_pending.reset();
		m_last_location.reset();
	}
}

const AvatarAdapter::Tables* AvatarAdapter::tables()
{
	if (m_tables)
	{
		return &*m_tables;
	}
	UObject* world = ue::objects::find_object(world_characters_table);
	UObject* definitions = ue::objects::find_object(definitions_table);
	ue::Frame* rows = static_frame(data_table_library, L"GetDataTableRowNames");
	ue::Frame* column = static_frame(data_table_library, L"GetDataTableColumnAsString");
	if (world == nullptr || definitions == nullptr || rows == nullptr || column == nullptr)
	{
		warn_once("the character tables are not loaded");
		return nullptr;
	}
	const auto row_names = [&](UObject* table) -> std::vector<std::wstring>
	{
		rows->set<UObject*>(L"Table", table);
		std::vector<std::wstring> out;
		if (rows->invoke_static())
		{
			for (const ue::FName row : rows->get_names(L"OutRowNames").value_or(std::vector<ue::FName>{}))
			{
				out.push_back(ue::names::to_string(row));
			}
		}
		return out;
	};
	Tables tables;
	tables.world_rows = row_names(world);
	const std::vector<std::wstring> definition_rows = row_names(definitions);

	const auto* row_struct = reinterpret_cast<const ue::UStruct*>(object_field(definitions, L"RowStruct"));
	const ue::reflection::Property companion = ue::reflection::find_property_prefix(row_struct, L"AICompanionClass");
	const auto property_name = companion ? name(companion.name) : std::nullopt;
	if (!property_name)
	{
		warn_once("no AICompanionClass column in DT_jRPG_CharacterDefinitions");
		return nullptr;
	}
	column->set<UObject*>(L"DataTable", definitions).set<ue::FName>(L"PropertyName", *property_name);
	const std::vector<std::wstring> classes
		= column->invoke_static() ? column->get_strings(L"ReturnValue").value_or(std::vector<std::wstring>{})
								  : std::vector<std::wstring>{};
	for (std::size_t i = 0; i < definition_rows.size() && i < classes.size(); ++i)
	{
		if (std::wstring path = clean_path(classes[i]); !path.empty())
		{
			tables.companion_class.emplace(definition_rows[i], std::move(path));
		}
	}
	core::log::info(
		"avatars: {} world characters, {} avatar classes", tables.world_rows.size(), tables.companion_class.size());
	m_tables = std::move(tables);
	return &*m_tables;
}

std::optional<Characters> AvatarAdapter::characters()
{
	UObject* instance = m_game.game_instance();
	if (instance == nullptr || !access::bool_property(instance, L"SaveLoaded").value_or(false))
	{
		return std::nullopt;
	}
	const Tables* known = tables();
	ue::Frame* collection = frame(instance, L"GetCharacterNameCollection");
	if (known == nullptr || collection == nullptr)
	{
		return std::nullopt;
	}
	const auto walkable = [&](const std::wstring& character)
	{
		return std::ranges::contains(known->world_rows, character) && known->companion_class.contains(character);
	};
	collection->set<bool>(L"With Excluded Characters", false);
	if (const auto called = collection->invoke(instance); !called)
	{
		warn_once(called.error());
		return std::nullopt;
	}
	Characters out;
	for (const ue::FName entry : collection->get_names(L"Characters").value_or(std::vector<ue::FName>{}))
	{
		std::wstring character = ue::names::to_string(entry);
		if (walkable(character))
		{
			m_reflected.remember_name(character, entry);
			out.collection.push_back(core::text::to_utf8(character));
		}
	}

	// GI.CurrentParty: S_jRPG_PartySlot entries, the name a member of each
	const ue::reflection::Property* party = field(instance, L"CurrentParty");
	const ue::reflection::Property slot
		= party != nullptr ? ue::reflection::array_inner(*party) : ue::reflection::Property{};
	const ue::reflection::Property member
		= ue::reflection::find_property_prefix(ue::reflection::struct_of(slot), L"CharacterHardcodedName");
	if (member && member.class_name == L"NameProperty")
	{
		const auto& header
			= *reinterpret_cast<const ue::ArrayHeader*>(reinterpret_cast<const std::byte*>(instance) + party->offset);
		for (std::int32_t i = 0; i < header.num; ++i)
		{
			ue::FName entry;
			std::memcpy(&entry,
				static_cast<const std::byte*>(header.data) + static_cast<std::size_t>(i) * slot.element_size
					+ member.offset,
				sizeof(entry));
			const std::wstring character = ue::names::to_string(entry);
			if (walkable(character))
			{
				out.party.push_back(core::text::to_utf8(character));
			}
		}
	}
	return out;
}

std::optional<std::string> AvatarAdapter::current_character()
{
	const auto current = read<ue::FName>(m_game.game_instance(), L"CurrentCharacterWorld");
	if (!current)
	{
		return std::nullopt;
	}
	std::string text = core::text::to_utf8(ue::names::to_string(*current));
	return text.empty() || text == "None" ? std::nullopt : std::optional<std::string>(std::move(text));
}

std::optional<std::string> AvatarAdapter::camp_lead(UObject* character)
{
	if (character == nullptr || !is_a(character, world_character_class))
	{
		return std::nullopt;
	}
	// The camp's level, where the game's own pick of the walker is Frey, else Verso
	if (const auto level = m_game.level(character); !level || level->type != LevelType::camp)
	{
		return std::nullopt;
	}
	const auto lead = read<ue::FName>(character, L"ActiveCharacterAtPreload");
	std::string text = lead ? core::text::to_utf8(ue::names::to_string(*lead)) : std::string();
	return text == "None" ? std::string() : text;
}

std::optional<std::string> AvatarAdapter::camp_lead()
{
	return camp_lead(local_pawn());
}

bool AvatarAdapter::walks(const UObject* character)
{
	return character != nullptr && is_a(character, world_character_class) && !is_a(character, esquie_class);
}

void AvatarAdapter::preload(UObject* character, const std::string& name)
{
	if (const auto wanted = this->name(core::text::to_wide(name)))
	{
		write<ue::FName>(character, L"ActiveCharacterAtPreload", *wanted);
	}
}

void AvatarAdapter::walk_as(const std::string& character)
{
	m_pending = character;
}

void AvatarAdapter::tick()
{
	keep_out_of_play();
	// A pawn left out of play walks once it is back
	if (!m_pending || m_out_of_play.get() != nullptr)
	{
		return;
	}
	UObject* pawn = local_pawn();
	if (pawn == nullptr || !is_a(pawn, world_character_class) || is_a(pawn, esquie_class))
	{
		return;
	}
	ue::Frame* custom = frame(pawn, L"IsInCustomMovement");
	if (custom == nullptr || !custom->invoke(pawn) || custom->get<bool>(L"ReturnValue").value_or(true))
	{
		return;
	}
	const auto character = name(core::text::to_wide(*m_pending));
	ue::Frame* activate = frame(pawn, L"LoadAndActivateCharacter");
	if (!character || activate == nullptr)
	{
		return;
	}
	activate->set<ue::FName>(L"CharacterName", *character).set<bool>(L"HasSwitchCharacter", true);
	m_applying = true;
	const auto called = activate->invoke(pawn);
	m_applying = false;
	if (!called)
	{
		warn_once(called.error());
	}
	core::log::info("avatars: walking as {}", *m_pending);
	m_pending.reset();
}

motion::PresenceSample AvatarAdapter::presence()
{
	UObject* pawn = m_active ? local_pawn() : nullptr;
	const auto map = pawn != nullptr ? map_of(pawn) : std::nullopt;
	if (!map)
	{
		return {};
	}
	// A cinematic hides this player's pawn, so no other player shows here then, nor this one elsewhere; a watcher's
	// pawn, hidden all along, is told by its cinematic system, and so is a mounted Esquie, which the cinematic hides as
	// it hides a walker
	const bool hidden = read_bool(pawn, L"bHidden").value_or(false);
	if (is_a(pawn, esquie_class))
	{
		if (hidden && playing_cinematic())
		{
			return {};
		}
		return { *map, motion::Presence::riding };
	}
	// Not the controller's battle state: an engage's prelude and the battle's transition still show the pawn, which the
	// battle hides itself once its dependencies load
	if (!is_a(pawn, world_character_class) || (hidden && (pawn != m_out_of_play.get() || playing_cinematic())))
	{
		return {};
	}
	return { *map, motion::Presence::walking };
}

std::optional<motion::MotionSample> AvatarAdapter::motion()
{
	UObject* pawn = local_pawn();
	if (pawn == nullptr || !is_a(pawn, world_character_class))
	{
		return std::nullopt;
	}
	const auto where = location(pawn);
	ue::Frame* rotation = frame(pawn, L"K2_GetActorRotation");
	if (!where || rotation == nullptr || !rotation->invoke(pawn))
	{
		return std::nullopt;
	}
	const auto rotator = rotation->get_struct(L"ReturnValue", L"Rotator");
	if (!rotator || rotator->size() != sizeof(Vec))
	{
		return std::nullopt;
	}
	Vec turned;
	std::memcpy(&turned, rotator->data(), sizeof(turned));

	motion::MotionSample sample;
	sample.location = { static_cast<float>(where->x), static_cast<float>(where->y), static_cast<float>(where->z) };
	sample.rotation = { static_cast<float>(turned.x), static_cast<float>(turned.y), static_cast<float>(turned.z) };
	UObject* movement = object_field(pawn, L"CharacterMovement");
	const Vec velocity = read<Vec>(movement, L"Velocity").value_or(Vec{});
	const Vec acceleration = read<Vec>(movement, L"Acceleration").value_or(Vec{});
	sample.velocity
		= { static_cast<float>(velocity.x), static_cast<float>(velocity.y), static_cast<float>(velocity.z) };
	sample.acceleration = { static_cast<float>(acceleration.x), static_cast<float>(acceleration.y),
		static_cast<float>(acceleration.z) };
	sample.movement_mode = read<std::uint8_t>(movement, L"MovementMode").value_or(0);
	sample.custom_mode = read<std::uint8_t>(movement, L"CustomMovementMode").value_or(0);

	if (UObject* controller = object_field(pawn, L"Controller"))
	{
		ue::Frame* control = frame(controller, L"GetControlRotation");
		if (control != nullptr && control->invoke(controller))
		{
			if (const auto view = control->get_struct(L"ReturnValue", L"Rotator"); view && view->size() == sizeof(Vec))
			{
				Vec looking;
				std::memcpy(&looking, view->data(), sizeof(looking));
				sample.control_pitch = static_cast<float>(looking.x);
				sample.control_yaw = static_cast<float>(looking.y);
			}
		}
	}
	sample.gait = read<std::uint8_t>(pawn, L"Gait").value_or(0);
	sample.stance = read<std::uint8_t>(pawn, L"Stance").value_or(0);
	sample.rotation_mode = read<std::uint8_t>(pawn, L"RotationMode").value_or(0);
	sample.overlay = read<std::uint8_t>(pawn, L"OverlayState").value_or(0);
	sample.movement_state = read<std::uint8_t>(pawn, L"MovementState").value_or(0);
	sample.movement_action = read<std::uint8_t>(pawn, L"MovementAction").value_or(0);

	// A jump the velocity does not explain: a teleport, not to be interpolated across
	if (m_last_location)
	{
		const double moved
			= std::hypot(where->x - m_last_location->x, where->y - m_last_location->y, where->z - m_last_location->z);
		const double speed = std::hypot(velocity.x, velocity.y, velocity.z);
		if (moved > speed * 0.1 + teleport_margin_cm)
		{
			++m_teleports;
		}
	}
	m_last_location = where;
	sample.teleports = m_teleports;
	return sample;
}

bool AvatarAdapter::teleport(const motion::MotionSample& destination)
{
	UObject* pawn = local_pawn();
	if (!m_active || m_watching || m_pending || !is_a(pawn, world_character_class)
		|| read_bool(pawn, L"bHidden").value_or(true) || playing_cinematic() || m_game.game_paused()
		|| m_game.gameplay_paused() || m_game.menu_open() || m_game.ui_input() || m_game.busy() != Busy::none)
	{
		return false;
	}
	UObject* movement = object_field(pawn, L"CharacterMovement");
	if (!m_reflected.call_bool(movement, L"IsMovingOnGround").value_or(false)
		|| m_reflected.call_bool(pawn, L"IsInCustomMovement").value_or(true))
	{
		return false;
	}
	ue::Frame* move = frame(pawn, L"K2_TeleportTo");
	if (move == nullptr)
	{
		return false;
	}
	const auto& at = destination.location;
	const Vec position{ at.x, at.y, at.z };
	const Vec rotation{ destination.rotation.pitch, destination.rotation.yaw, destination.rotation.roll };
	move->set_struct(L"DestLocation", L"Vector", bytes_of(position))
		.set_struct(L"DestRotation", L"Rotator", bytes_of(rotation));
	if (!move->invoke(pawn) || !move->get<bool>(L"ReturnValue").value_or(false))
	{
		return false;
	}
	if (ue::Frame* stop = frame(movement, L"StopMovementImmediately"))
	{
		(void)stop->invoke(movement);
	}
	++m_teleports;
	m_last_location.reset();
	return true;
}

UObject* AvatarAdapter::linked(UObject* mesh, std::wstring_view graph)
{
	const ue::reflection::Property* instances = field(mesh, L"LinkedInstances");
	if (instances == nullptr)
	{
		return nullptr;
	}
	const auto& header
		= *reinterpret_cast<const ue::ArrayHeader*>(reinterpret_cast<const std::byte*>(mesh) + instances->offset);
	auto* const* entries = static_cast<UObject* const*>(header.data);
	for (std::int32_t i = 0; i < header.num; ++i)
	{
		UObject* instance = entries[i];
		if (instance != nullptr && !ue::objects::is_garbage(instance) && class_name(instance) == graph)
		{
			return instance;
		}
	}
	return nullptr;
}

std::optional<motion::PoseSample> AvatarAdapter::pose()
{
	UObject* pawn = local_pawn();
	UObject* mesh = object_field(pawn, L"Mesh");
	if (mesh == nullptr)
	{
		return std::nullopt;
	}
	motion::PoseSample sample;
	if (UObject* anim = object_field(mesh, L"AnimScriptInstance"))
	{
		// ALS's turns in place and transitions are montages made at run time; an avatar's own ALS plays them from
		// the rotations it is given
		const Montages::Playing playing = m_montages.playing(m_reflected, anim);
		sample.montage = playing.id;
		sample.montage_position = playing.position;
		sample.montage_rate = playing.rate;
		// The walker's ALS graph has these; Esquie's has neither
		if (!is_a(pawn, esquie_class))
		{
			sample.ik_alpha = read<float>(anim, L"IKAlpha").value_or(0);
			sample.exploration_attack = read_bool(anim, L"Is in Exploration Attack").value_or(false);
		}
	}
	if (UObject* climbing = linked(mesh, climbing_graph))
	{
		sample.climbing_state = read<std::uint8_t>(climbing, L"ClimbingState").value_or(0);
		sample.climbing_direction = read<std::uint8_t>(climbing, L"ClimbingDirection").value_or(0);
		sample.climbing_distance = static_cast<float>(read<double>(climbing, L"DistanceToNextHold").value_or(0));
		sample.climbing_time = static_cast<float>(read<double>(climbing, L"TimeToPerformAnimation").value_or(0));
	}
	if (UObject* rope = linked(mesh, rope_graph))
	{
		sample.rope_direction = read<std::uint8_t>(rope, L"RopeMovementDirection").value_or(0);
		sample.rope_step = read<std::uint8_t>(rope, L"RopeMovementStep").value_or(0);
	}
	UObject* grapple = object_field(pawn, L"BP_ExplorationCapacityComponent_GrappleHook");
	if (UObject* rope = object_field(grapple, L"GrappleHookRopeReference"))
	{
		const Vec at = read<Vec>(rope, L"GrappleLocation").value_or(Vec{});
		sample.grapple_rope = true;
		sample.grapple_location = { static_cast<float>(at.x), static_cast<float>(at.y), static_cast<float>(at.z) };
	}
	if (is_a(pawn, esquie_class))
	{
		const std::uint8_t mode = read<std::uint8_t>(pawn, L"CurrentMovementMode").value_or(0);
		sample.rider_mode = mode <= static_cast<std::uint8_t>(motion::RiderMode::fly)
								? static_cast<motion::RiderMode>(mode)
								: motion::RiderMode::normal;
		const double up = read<Vec>(pawn, L"LastFlyInputUnscaled").value_or(Vec{}).z;
		sample.fly_input = static_cast<std::int8_t>(up > 0 ? 1 : up < 0 ? -1 : 0);
	}
	return sample;
}

std::optional<motion::AimSample> AvatarAdapter::aim()
{
	if (const motion::AimSample* own = aim_of(local_pawn()))
	{
		return *own;
	}
	return std::nullopt;
}

UObject* AvatarAdapter::ring_material(const UObject* actor, std::wstring_view skin)
{
	return object_field(object_field(actor, skin), L"ArmRingMaterialInstance");
}

motion::AimSample* AvatarAdapter::own_aim(UObject* pawn)
{
	return pawn != nullptr && pawn == local_pawn() ? aim_of(pawn) : nullptr;
}

motion::AimSample* AvatarAdapter::aim_of(UObject* pawn)
{
	// Esquie is a world character by class, with no free aim: the walker, possessed again after the ride, keeps its aim
	if (pawn == nullptr || !is_a(pawn, world_character_class) || is_a(pawn, esquie_class))
	{
		return nullptr;
	}
	UObject* material = ring_material(pawn, world_skin);
	if (m_aim_pawn.get() != pawn)
	{
		// The count goes on, so another machine never takes an old shot for one of the new pawn's
		m_aim.ring = motion::Ring::off;
		uncoloured(m_aim);
		m_aim_pawn = ue::Weak::from(pawn);
		m_aim_ring = ue::Weak::from(material);
	}
	else if (material != m_aim_ring.get())
	{
		// A skin assignment made the ring anew at its own colours, and its feedback type, unchanged, calls no colour
		// change until the target's type changes
		uncoloured(m_aim);
		m_aim_ring = ue::Weak::from(material);
	}
	return &m_aim;
}

void AvatarAdapter::ring_activated(UObject* pawn, bool trail)
{
	if (motion::AimSample* own = own_aim(pawn))
	{
		own->ring = trail ? motion::Ring::trail : motion::Ring::on;
	}
}

void AvatarAdapter::ring_deactivated(UObject* pawn)
{
	if (motion::AimSample* own = own_aim(pawn))
	{
		own->ring = motion::Ring::off;
	}
}

void AvatarAdapter::ring_coloured(UObject* pawn, const motion::Color& colour, double rotation_rate, double glow)
{
	if (motion::AimSample* own = own_aim(pawn))
	{
		own->coloured = true;
		own->colour = colour;
		own->rotation_rate = static_cast<float>(rotation_rate);
		own->glow = static_cast<float>(glow);
	}
}

void AvatarAdapter::shooting(UObject* free_aim)
{
	motion::AimSample* own = own_aim(ue::objects::outer_of(free_aim));
	const ue::reflection::Property* data = own != nullptr ? field(free_aim, L"FreeAimTargetData") : nullptr;
	if (data == nullptr)
	{
		return;
	}
	// PerformShoot only reads them: SpawnProjectile's start, its rotation and the beam's length
	const auto* target = ue::reflection::struct_of(*data);
	const ue::reflection::Property has_hit = ue::reflection::find_property_prefix(target, L"HasHit_");
	const ue::reflection::Property location = ue::reflection::find_property_prefix(target, L"HitLocation_");
	const ue::reflection::Property direction = ue::reflection::find_property_prefix(target, L"HitDirection_");
	if (!has_hit || has_hit.class_name != L"BoolProperty" || location.element_size != sizeof(Vec)
		|| direction.element_size != sizeof(Vec))
	{
		warn_once("avatars: BP_FreeAim_C.FreeAimTargetData has no HasHit, HitLocation or HitDirection: shots are not "
				  "sent");
		return;
	}
	const std::byte* at = reinterpret_cast<const std::byte*>(free_aim) + data->offset;
	Vec where;
	Vec towards;
	std::memcpy(&where, at + location.offset, sizeof(where));
	std::memcpy(&towards, at + direction.offset, sizeof(towards));

	motion::Color colour;
	UObject* material = m_aim_ring.get();
	const auto glow = name(L"GlowColor");
	if (ue::Frame* get = frame(material, L"K2_GetVectorParameterValue"); get != nullptr && glow)
	{
		get->set<ue::FName>(L"ParameterName", *glow);
		if (get->invoke(material))
		{
			colour = struct_value<motion::Color>(get->get_struct(L"ReturnValue", L"LinearColor")).value_or(colour);
		}
	}
	++own->shots;
	own->hit = (std::to_integer<std::uint8_t>(at[has_hit.offset]) & has_hit.bool_mask) != 0;
	own->location = { static_cast<float>(where.x), static_cast<float>(where.y), static_cast<float>(where.z) };
	own->direction = { static_cast<float>(towards.x), static_cast<float>(towards.y), static_cast<float>(towards.z) };
	own->shot_colour = colour;
}

void AvatarAdapter::show(std::span<const ShownPlayer> players)
{
	for (auto it = m_avatars.begin(); it != m_avatars.end();)
	{
		const bool still = std::ranges::any_of(players,
			[&](const ShownPlayer& shown)
			{
				return shown.player == it->first;
			});
		if (still)
		{
			++it;
			continue;
		}
		destroy(it->second);
		it = m_avatars.erase(it);
	}
	if (players.empty())
	{
		return;
	}
	m_menu_open = false;
	if (UObject* world = m_game.world_controller())
	{
		ue::Frame* menu = frame(world, L"IsAnyMenuVisible");
		m_menu_open = menu != nullptr && menu->invoke(world) && menu->get<bool>(L"ReturnValue").value_or(false);
	}
	m_here = location(local_pawn());
	for (const ShownPlayer& shown : players)
	{
		Avatar& avatar = m_avatars[shown.player];
		if (avatar.character != shown.character)
		{
			destroy(avatar);
			avatar = Avatar{};
			avatar.character = shown.character;
		}
		avatar.shown = shown;
		avatar.riding = !shown.avatar;
		step(shown.player, avatar);
		set_hidden(avatar.riding ? avatar.esquie : avatar.walker, m_hidden == shown.player);
		drive_tags(shown.player, avatar);
	}
}

void AvatarAdapter::set_names(std::span<const net::PlayerView> players)
{
	m_names.clear();
	for (const net::PlayerView& player : players)
	{
		m_names.emplace(player.id, player.name);
	}
}

void AvatarAdapter::drive_tags(net::PlayerId player, Avatar& avatar)
{
	drive_tag(player, avatar.walker, !avatar.riding, avatar.shown.motion.location);
	drive_tag(player, avatar.esquie, avatar.riding, avatar.shown.motion.location);
}

void AvatarAdapter::drive_tag(net::PlayerId player, Body& body, bool driven, const motion::Vector& at)
{
	UObject* actor = body.actor.get();
	if (actor == nullptr || ue::objects::is_garbage(actor))
	{
		return;
	}
	if (!body.tag.valid() && (body.tag_failed || !make_tag(body, actor)))
	{
		return;
	}
	UObject* component = body.tag.get();
	UObject* text = body.tag_text.get();
	if (component == nullptr || text == nullptr)
	{
		return;
	}
	const bool body_shown = driven && !read_bool(actor, L"bHidden").value_or(true);
	const double distance = m_here ? std::hypot(at.x - m_here->x, at.y - m_here->y, at.z - m_here->z) / 100.0
								   : std::numeric_limits<double>::infinity();
	const auto name = m_names.find(player);
	const NameTagState calls = name_tag_calls(
		body.tag_shown, body_shown, m_menu_open, distance, name != m_names.end() ? &name->second : nullptr);

	// The text and the opacity first, so the frame it shows in has them
	if (calls.text)
	{
		ue::Frame* convert = static_frame(text_library, L"Conv_StringToText");
		ue::Frame* set = frame(text, L"Set Text");
		if (convert == nullptr || set == nullptr)
		{
			return;
		}
		convert->set_string(L"InString", core::text::to_wide(*calls.text));
		const auto converted = convert->invoke_static();
		const auto made = converted ? convert->get_text(L"ReturnValue") : std::unexpected(converted.error());
		if (!made)
		{
			warn_once("avatars: a name tag's text: " + made.error());
			return;
		}
		// Released after, so the cached frames keep no reference to the text
		convert->set_text(L"ReturnValue", {});
		set->set_text(L"InText", *made);
		const bool written = tag_call(set, text);
		set->set_text(L"InText", {});
		if (!written)
		{
			return;
		}
		body.tag_shown.text = calls.text;
	}
	if (calls.opacity)
	{
		ue::Frame* opacity = frame(text, L"SetRenderOpacity");
		if (opacity == nullptr || !tag_call(&opacity->set<float>(L"InOpacity", *calls.opacity), text))
		{
			return;
		}
		body.tag_shown.opacity = calls.opacity;
	}
	if (calls.visible)
	{
		// The widget's own visibility, which Slate takes at once; the component leaves the screen only in its tick
		ue::Frame* visibility = frame(text, L"SetVisibility");
		if (visibility == nullptr
			|| !tag_call(&visibility->set_raw(
							 L"InVisibility", bytes_of(*calls.visible ? slate_hit_test_invisible : slate_collapsed)),
				text))
		{
			return;
		}
		body.tag_shown.visible = calls.visible;
	}
}

bool AvatarAdapter::make_tag(Body& body, UObject* actor)
{
	// Tried once per body: what fails here fails again
	body.tag_failed = true;
	UObject* text_type = reinterpret_cast<UObject*>(m_reflected.load_class(std::wstring(tag_text_class)));
	UObject* style = reinterpret_cast<UObject*>(m_reflected.load_class(std::wstring(tag_style)));
	UObject* component_type = reinterpret_cast<UObject*>(ue::reflection::find_class(widget_component_class));
	UObject* capsule = object_field(actor, L"CapsuleComponent");
	ue::Frame* create = static_frame(widget_library, L"Create");
	ue::Frame* add = frame(actor, L"AddComponentByClass");
	ue::Frame* finish = frame(actor, L"FinishAddComponent");
	ue::Frame* half = frame(capsule, L"GetScaledCapsuleHalfHeight");
	if (text_type == nullptr || style == nullptr || component_type == nullptr || create == nullptr || add == nullptr
		|| finish == nullptr || half == nullptr || !half->invoke(capsule))
	{
		warn_once("avatars: a name tag's class or function is missing; no name tags");
		return false;
	}

	create->set<UObject*>(L"WorldContextObject", actor)
		.set<UObject*>(L"WidgetType", text_type)
		.set<UObject*>(L"OwningPlayer", m_game.player_controller());
	if (const auto created = create->invoke_static(); !created)
	{
		warn_once("avatars: a name tag's widget: " + created.error());
		return false;
	}
	UObject* text = create->get<UObject*>(L"ReturnValue").value_or(nullptr);
	ue::Frame* set_style = frame(text, L"SetStyle");
	ue::Frame* justify = frame(text, L"SetJustification");
	ue::Frame* width = frame(text, L"SetTextMaxDesiredWidth");
	ue::Frame* visibility = frame(text, L"SetVisibility");
	// Collapsed until the tick names and shows it: the class default is a visible "Lorem Ipsum"
	if (set_style == nullptr || justify == nullptr || width == nullptr || visibility == nullptr
		|| !tag_call(&set_style->set<UObject*>(L"TextStyle", style), text)
		|| !tag_call(&justify->set<std::uint8_t>(L"Justification", justify_center), text)
		|| !tag_call(&width->set<double>(L"TextMaxDesiredWidth", tag_max_width), text)
		|| !tag_call(&visibility->set_raw(L"InVisibility", bytes_of(slate_collapsed)), text))
	{
		return false;
	}

	// Deferred, so that it registers in screen space, with no world-space body ever made
	using Transform = std::array<double, 12>; // rotation (x, y, z, w), translation and scale, each padded to four
	const double above = half->get<float>(L"ReturnValue").value_or(0) + tag_above_cm;
	const Transform transform{ 0, 0, 0, 1, 0, 0, above, 0, 1, 1, 1, 0 };
	add->set<UObject*>(L"Class", component_type)
		.set<bool>(L"bManualAttachment", false)
		.set_struct(L"RelativeTransform", L"Transform", bytes_of(transform))
		.set<bool>(L"bDeferredFinish", true);
	if (!tag_call(add, actor))
	{
		return false;
	}
	UObject* component = add->get<UObject*>(L"ReturnValue").value_or(nullptr);
	ue::Frame* space = frame(component, L"SetWidgetSpace");
	ue::Frame* desired = frame(component, L"SetDrawAtDesiredSize");
	ue::Frame* pivot = frame(component, L"SetPivot");
	ue::Frame* widget = frame(component, L"SetWidget");
	if (space == nullptr || desired == nullptr || pivot == nullptr || widget == nullptr)
	{
		warn_once("avatars: a name tag's component cannot be set; no name tags");
		return false;
	}
	// The text's bottom centre on the point
	constexpr std::array<double, 2> bottom_centre{ 0.5, 1.0 };
	finish->set<UObject*>(L"Component", component)
		.set<bool>(L"bManualAttachment", false)
		.set_struct(L"RelativeTransform", L"Transform", bytes_of(transform));
	if (!tag_call(&space->set_raw(L"NewSpace", bytes_of(widget_space_screen)), component)
		|| !tag_call(&desired->set<bool>(L"bInDrawAtDesiredSize", true), component)
		|| !tag_call(&pivot->set_struct(L"InPivot", L"Vector2D", bytes_of(bottom_centre)), component)
		|| !tag_call(finish, actor) || !tag_call(&widget->set<UObject*>(L"Widget", text), component))
	{
		return false;
	}
	body.tag = ue::Weak::from(component);
	body.tag_text = ue::Weak::from(text);
	body.tag_shown = NameTagState{ std::nullopt, std::nullopt, false };
	body.tag_failed = false;
	return true;
}

bool AvatarAdapter::tag_call(ue::Frame* call, UObject* object)
{
	if (const auto called = call->invoke(object); !called)
	{
		warn_once("avatars: a name tag: " + called.error());
		return false;
	}
	return true;
}

void AvatarAdapter::hide(std::optional<net::PlayerId> player)
{
	m_hidden = player;
	for (auto& [id, avatar] : m_avatars)
	{
		set_hidden(avatar.riding ? avatar.esquie : avatar.walker, m_hidden == id);
		drive_tags(id, avatar);
	}
}

void AvatarAdapter::set_hidden(Body& body, bool hidden)
{
	UObject* actor = body.actor.get();
	if (actor == nullptr || (body.hidden.get() == actor) == hidden)
	{
		return;
	}
	if (ue::Frame* set = frame(actor, L"SetActorHiddenInGame"))
	{
		set->set<bool>(L"bNewHidden", hidden);
		(void)set->invoke(actor);
	}
	body.hidden = hidden ? ue::Weak::from(actor) : ue::Weak{};
}

void AvatarAdapter::set_watching(bool watching)
{
	m_watching = watching;
	keep_out_of_play();
}

void AvatarAdapter::watch_at(const motion::MotionSample& at)
{
	UObject* pawn = m_out_of_play.get();
	ue::Frame* place = frame(pawn, L"K2_SetActorLocationAndRotation");
	if (place == nullptr)
	{
		return;
	}
	const Vec location{ at.location.x, at.location.y, at.location.z };
	const Vec rotation{ at.rotation.pitch, at.rotation.yaw, at.rotation.roll };
	place->set_struct(L"NewLocation", L"Vector", bytes_of(location))
		.set_struct(L"NewRotation", L"Rotator", bytes_of(rotation))
		.set<bool>(L"bSweep", false)
		.set<bool>(L"bTeleport", true);
	(void)place->invoke(pawn);
}

void AvatarAdapter::keep_out_of_play()
{
	UObject* out = m_out_of_play.get();
	if (!m_watching && out == nullptr)
	{
		return;
	}
	UObject* pawn = local_pawn();
	// No pawn possessed (a battle's OnBattleDependenciesLoaded unpossesses the world character), another for a while
	// (a battle hero's free aim, Esquie) or a cinematic in cinematic mode leaves the world character as it is, both
	// ways: the game hands it back first
	if (pawn == nullptr || !is_a(pawn, world_character_class) || is_a(pawn, esquie_class) || playing_cinematic())
	{
		return;
	}
	if (m_watching && pawn == out && out_of_play(pawn))
	{
		return;
	}
	if (out != nullptr && (out != pawn || !m_watching))
	{
		set_in_play(out, true);
	}
	m_out_of_play = {};
	if (m_watching)
	{
		set_in_play(pawn, false);
		m_out_of_play = ue::Weak::from(pawn);
	}
}

bool AvatarAdapter::out_of_play(UObject* pawn)
{
	UObject* movement = object_field(pawn, L"CharacterMovement");
	return read_bool(pawn, L"bHidden").value_or(false)
		   && read<std::uint8_t>(movement, L"MovementMode").value_or(move_none) == move_none;
}

bool AvatarAdapter::playing_cinematic()
{
	UObject* system = object_field(m_game.world_controller(), L"BP_CinematicSystem");
	return read_bool(system, L"IsPlayingCinematic").value_or(false);
}

void AvatarAdapter::set_in_play(UObject* pawn, bool in_play)
{
	if (ue::Frame* hidden = frame(pawn, L"SetActorHiddenInGame"))
	{
		hidden->set<bool>(L"bNewHidden", !in_play);
		(void)hidden->invoke(pawn);
	}
	if (ue::Frame* collision = frame(pawn, L"SetActorEnableCollision"))
	{
		collision->set<bool>(L"bNewActorEnableCollision", in_play);
		(void)collision->invoke(pawn);
	}
	ue::Frame* movement = frame(pawn, L"GetMovementComponent");
	UObject* component = movement != nullptr && movement->invoke(pawn)
							 ? movement->get<UObject*>(L"ReturnValue").value_or(nullptr)
							 : nullptr;
	if (ue::Frame* tick = frame(component, L"SetComponentTickEnabled"))
	{
		tick->set<bool>(L"bEnabled", in_play);
		(void)tick->invoke(component);
	}
	// A game flow transition's gameplay pause holds the controlled pawn too, and its end turns the tick it stopped back
	// on: with no movement mode the pawn stays still all the same, rather than falling with no collision
	if (ue::Frame* mode = frame(component, L"SetMovementMode"))
	{
		const std::uint8_t movement_mode = in_play ? move_walking : move_none;
		mode->set_raw(L"NewMovementMode", bytes_of(movement_mode)).set<std::uint8_t>(L"NewCustomMode", 0);
		(void)mode->invoke(component);
	}
	core::log::info("avatars: this player's pawn {}", in_play ? "is back in play" : "is out of play: it watches");
}

void AvatarAdapter::step(net::PlayerId player, Avatar& avatar)
{
	if (avatar.riding)
	{
		ue::spawn::destroy(avatar.rope.get());
		avatar.rope = {};
		destroy(avatar.walker);
		avatar.ring.reset();
		ride(player, avatar);
		return;
	}
	if (avatar.esquie.actor.valid())
	{
		dismount(avatar);
	}
	UObject* actor = avatar.walker.actor.get();
	if (actor == nullptr || ue::objects::is_garbage(actor))
	{
		UObject* klass = avatar_class(avatar);
		if (klass == nullptr || !spawn(avatar, klass))
		{
			if (avatar.shown.shoot)
			{
				shot_missed("its avatar is not spawned yet");
			}
			return;
		}
		actor = avatar.walker.actor.get();
		core::log::info("avatars: player {} is shown as {} ({})", player, avatar.character, indexes(actor));
	}
	drive(avatar, actor);
	watch(player, "avatar", avatar.walker, actor);
}

UObject* AvatarAdapter::load_class(const std::wstring& path, ue::Rooted& klass, ue::Rooted& request, std::string& state)
{
	if (UObject* loaded = klass.get())
	{
		return loaded;
	}
	if (UObject* loading = request.get())
	{
		if (UObject* loaded = object_field(loading, L"LoadedClass"))
		{
			klass = ue::Rooted(loaded);
			request = {};
			return loaded;
		}
		state = "loading the class";
		return nullptr;
	}
	if (UObject* loaded = ue::objects::find_object(path))
	{
		klass = ue::Rooted(loaded);
		return loaded;
	}

	// The game's own loader, as the companion manager loads
	UObject* loader = reinterpret_cast<UObject*>(ue::reflection::find_class(load_request_class));
	auto started = loader != nullptr ? ue::spawn::object(loader, m_game.game_instance())
									 : std::expected<UObject*, std::string>(std::unexpected("no class loader"));
	const std::size_t dot = path.rfind(L'.');
	const auto package = dot != std::wstring::npos ? name(path.substr(0, dot)) : std::nullopt;
	const auto asset = dot != std::wstring::npos ? name(path.substr(dot + 1)) : std::nullopt;
	ue::Frame* start = started ? frame(*started, L"StartLoading") : nullptr;
	if (!started || !package || !asset || start == nullptr)
	{
		state = "cannot load the class";
		warn_once("avatars: cannot load " + core::text::to_utf8(path));
		return nullptr;
	}
	// TSoftClassPtr: a weak pointer, then the path (package, asset, sub-path)
	std::array<std::byte, 0x28> soft{};
	std::memcpy(soft.data() + 0x08, &*package, sizeof(ue::FName));
	std::memcpy(soft.data() + 0x10, &*asset, sizeof(ue::FName));
	if (!write(*started, L"AssetClass", soft) || !start->invoke(*started))
	{
		state = "cannot load the class";
		return nullptr;
	}
	request = ue::Rooted(*started);
	state = "loading the class";
	return nullptr;
}

UObject* AvatarAdapter::avatar_class(Avatar& avatar)
{
	if (UObject* klass = avatar.klass.get())
	{
		return klass;
	}
	const Tables* known = tables();
	if (known == nullptr)
	{
		avatar.state = "no character tables";
		return nullptr;
	}
	const auto path = known->companion_class.find(core::text::to_wide(avatar.character));
	if (path == known->companion_class.end())
	{
		avatar.state = "no avatar class for this character";
		return nullptr;
	}
	return load_class(path->second, avatar.klass, avatar.request, avatar.state);
}

bool AvatarAdapter::spawn(Avatar& avatar, UObject* klass)
{
	UObject* pawn = local_pawn();
	if (pawn == nullptr)
	{
		return false;
	}
	const motion::MotionSample& at = avatar.shown.motion;
	const ue::spawn::Placement placement{ at.location.x, at.location.y, at.location.z, at.rotation.yaw };
	auto actor = ue::spawn::begin(pawn, klass, placement);
	if (!actor)
	{
		avatar.state = "spawn failed: " + actor.error();
		warn_once("avatars: " + avatar.state);
		return false;
	}
	write<std::uint8_t>(*actor, L"AutoPossessAI", possess_disabled);
	if (const auto finished = ue::spawn::finish(*actor, placement); !finished)
	{
		avatar.state = "spawn failed: " + finished.error();
		warn_once("avatars: " + avatar.state);
		return false;
	}

	// Nothing here reacts to it: no collision, no overlaps, nothing simulates its movement
	for (const std::wstring_view part : { L"CapsuleComponent", L"Mesh", L"Face" })
	{
		no_collision(object_field(*actor, part));
	}
	UObject* movement = object_field(*actor, L"CharacterMovement");
	if (ue::Frame* tick = frame(movement, L"SetComponentTickEnabled"))
	{
		tick->set<bool>(L"bEnabled", false);
		(void)tick->invoke(movement);
	}
	no_root_motion(*actor);
	UObject* skin = object_field(*actor, L"BP_CinematicCharacterSkinComponent");
	if (ue::Frame* customize = frame(skin, L"ApplyCustomizationFromCharacterData"))
	{
		(void)customize->invoke(skin);
	}
	if (ue::Frame* active = frame(*actor, L"SetCompanionActive"))
	{
		active->set<bool>(L"IsActive", true);
		(void)active->invoke(*actor);
	}

	avatar.walker = Body{};
	avatar.walker.actor = ue::Weak::from(*actor);
	possess(avatar.walker, pawn, placement);
	avatar.state = "shown";
	m_montages.retry_missing();
	return true;
}

void AvatarAdapter::possess(Body& body, UObject* pawn, const ue::spawn::Placement& placement)
{
	UObject* controller_class = reinterpret_cast<UObject*>(ue::reflection::find_class(ai_controller_class));
	auto controller = controller_class != nullptr
						  ? ue::spawn::begin(pawn, controller_class, placement)
						  : std::expected<UObject*, std::string>(std::unexpected("no AIController"));
	if (!controller || !ue::spawn::finish(*controller, placement))
	{
		return;
	}
	if (ue::Frame* possess = frame(*controller, L"Possess"))
	{
		possess->set<UObject*>(L"InPawn", body.actor.get());
		(void)possess->invoke(*controller);
	}
	body.controller = ue::Weak::from(*controller);
}

void AvatarAdapter::drive_body(Body& body, const ShownPlayer& shown, UObject* actor)
{
	const motion::MotionSample& m = shown.motion;
	if (ue::Frame* place = frame(actor, L"SetActorLocationAndTargetRotation"))
	{
		const Vec location{ m.location.x, m.location.y, m.location.z };
		const Vec rotation{ m.rotation.pitch, m.rotation.yaw, m.rotation.roll };
		place->set_struct(L"NewLocation", L"Vector", bytes_of(location))
			.set_struct(L"NewRotation", L"Rotator", bytes_of(rotation));
		(void)place->invoke(actor);
	}
	UObject* movement = object_field(actor, L"CharacterMovement");
	write(movement, L"Velocity", Vec{ m.velocity.x, m.velocity.y, m.velocity.z });
	write(movement, L"Acceleration", Vec{ m.acceleration.x, m.acceleration.y, m.acceleration.z });
	const std::pair mode{ m.movement_mode, m.custom_mode };
	if (body.mode != mode)
	{
		if (ue::Frame* set = frame(movement, L"SetMovementMode"))
		{
			set->set_raw(L"NewMovementMode", bytes_of(m.movement_mode))
				.set<std::uint8_t>(L"NewCustomMode", m.custom_mode);
			(void)set->invoke(movement);
		}
		body.mode = mode;
	}

	// ALS: the state and its desired twin, so its own update keeps them
	const std::array<std::uint8_t, 6> als{ m.gait, m.stance, m.rotation_mode, m.overlay, m.movement_state,
		m.movement_action };
	struct Setter
	{
		std::wstring_view function;
		std::wstring_view parameter;
		std::wstring_view desired;
		std::wstring_view desired_parameter;
	};
	static constexpr std::array<Setter, 6> setters{ Setter{ L"SetGait", L"NewGait", L"SetDesiredGait", L"NewGait" },
		Setter{ L"SetStance", L"NewStance", L"SetDesiredStance", L"NewStance" },
		Setter{ L"SetRotationMode", L"NewRotationMode", L"SetDesiredRotationMode", L"NewRotMode" },
		Setter{ L"SetOverlayState", L"NewState", {}, {} }, Setter{ L"SetMovementState", L"NewState", {}, {} },
		Setter{ L"SetMovementAction", L"NewAction", {}, {} } };
	for (std::size_t i = 0; i < als.size(); ++i)
	{
		if (body.als_set && body.als[i] == als[i])
		{
			continue;
		}
		if (ue::Frame* set = frame(actor, setters[i].function))
		{
			set->set_raw(setters[i].parameter, bytes_of(als[i])).set<bool>(L"bForce", true);
			(void)set->invoke(actor);
		}
		if (!setters[i].desired.empty())
		{
			if (ue::Frame* set = frame(actor, setters[i].desired))
			{
				set->set_raw(setters[i].desired_parameter, bytes_of(als[i]));
				(void)set->invoke(actor);
			}
		}
	}
	body.als = als;
	body.als_set = true;

	if (UObject* controller = body.controller.get())
	{
		if (ue::Frame* control = frame(controller, L"SetControlRotation"))
		{
			const Vec rotation{ m.control_pitch, m.control_yaw, 0 };
			control->set_struct(L"NewRotation", L"Rotator", bytes_of(rotation));
			(void)control->invoke(controller);
		}
	}

	if (!shown.pose)
	{
		return;
	}
	if (UObject* anim = object_field(object_field(actor, L"Mesh"), L"AnimScriptInstance"))
	{
		const motion::PoseSample& pose = *shown.pose;
		body.montage.drive(m_montages, m_reflected, anim, { pose.montage, pose.montage_position, pose.montage_rate });
	}
}

void AvatarAdapter::drive(Avatar& avatar, UObject* actor)
{
	drive_body(avatar.walker, avatar.shown, actor);
	drive_aim(avatar, actor);
	if (!avatar.shown.pose)
	{
		return;
	}
	const motion::PoseSample& pose = *avatar.shown.pose;
	UObject* mesh = object_field(actor, L"Mesh");
	if (UObject* anim = object_field(mesh, L"AnimScriptInstance"))
	{
		write(anim, L"IKAlpha", pose.ik_alpha);
		write_bool(anim, L"Is in Exploration Attack", pose.exploration_attack);
	}
	// The climbing and rope graphs read their component only when the pawn has one; an avatar has none
	if (UObject* climbing = linked(mesh, climbing_graph))
	{
		write(climbing, L"ClimbingState", pose.climbing_state);
		write(climbing, L"ClimbingDirection", pose.climbing_direction);
		write(climbing, L"DistanceToNextHold", static_cast<double>(pose.climbing_distance));
		write(climbing, L"TimeToPerformAnimation", static_cast<double>(pose.climbing_time));
	}
	if (UObject* rope = linked(mesh, rope_graph))
	{
		write(rope, L"RopeMovementDirection", pose.rope_direction);
		write(rope, L"RopeMovementStep", pose.rope_step);
	}
	drive_rope(avatar, actor, pose);
}

void AvatarAdapter::drive_rope(Avatar& avatar, UObject* actor, const motion::PoseSample& pose)
{
	UObject* rope = avatar.rope.get();
	const Vec at{ pose.grapple_location.x, pose.grapple_location.y, pose.grapple_location.z };
	if (!pose.grapple_rope)
	{
		ue::spawn::destroy(rope);
		avatar.rope = {};
		return;
	}
	if (rope != nullptr)
	{
		write(rope, L"GrappleLocation", at);
		return;
	}
	UObject* klass = reinterpret_cast<UObject*>(ue::reflection::find_class(rope_actor_class));
	const auto hand = name(L"hand_r");
	if (klass == nullptr || !hand)
	{
		return;
	}
	const motion::MotionSample& m = avatar.shown.motion;
	const ue::spawn::Placement placement{ m.location.x, m.location.y, m.location.z, m.rotation.yaw };
	auto spawned = ue::spawn::begin(actor, klass, placement);
	if (!spawned)
	{
		return;
	}
	write(*spawned, L"GrappleLocation", at);
	if (ue::spawn::finish(*spawned, placement))
	{
		(void)ue::spawn::attach(*spawned, object_field(actor, L"Mesh"), *hand);
		avatar.rope = ue::Weak::from(*spawned);
	}
}

void AvatarAdapter::drive_aim(Avatar& avatar, UObject* actor)
{
	if (!avatar.shown.aim)
	{
		return;
	}
	const motion::AimSample& aim = *avatar.shown.aim;
	UObject* skin = object_field(actor, avatar_skin);
	UObject* material = object_field(skin, L"ArmRingMaterialInstance");
	// A customization makes the ring's components and material anew, at their own colours
	const bool made = !avatar.ring || avatar.ring->material.get() != material;
	const bool light = made || avatar.ring->aim.ring != aim.ring;
	const bool colour = aim.coloured && (made || !same_colour(avatar.ring->aim, aim));
	if (light || colour)
	{
		const std::vector<UObject*> rings = m_reflected.objects_field(skin, L"ArmRingComponents");
		if (light)
		{
			light_ring(rings, aim.ring);
		}
		if (colour)
		{
			colour_ring(rings, material, aim);
		}
		avatar.ring = RingShown{ ue::Weak::from(material), aim };
	}
	if (avatar.shown.shoot)
	{
		shoot(actor, aim);
	}
}

void AvatarAdapter::light_ring(const std::vector<UObject*>& rings, motion::Ring ring)
{
	const auto trail = name(L"Trail");
	for (std::size_t i = 0; i < rings.size(); ++i)
	{
		UObject* component = rings[i];
		if (ring == motion::Ring::off)
		{
			if (ue::Frame* off = frame(component, L"Deactivate"))
			{
				(void)off->invoke(component);
			}
		}
		else if (ue::Frame* on = frame(component, L"Activate"))
		{
			on->set<bool>(L"bReset", true);
			(void)on->invoke(component);
		}
		// FXArmRingDeactivate clears every component's trail; FXArmRingActivate sets the last one's after its delay
		ue::Frame* set = trail && (ring == motion::Ring::off || i + 1 == rings.size())
							 ? frame(component, L"SetBoolParameter")
							 : nullptr;
		if (set != nullptr)
		{
			set->set<ue::FName>(L"ParameterName", *trail).set<bool>(L"Param", ring == motion::Ring::trail);
			(void)set->invoke(component);
		}
	}
}

void AvatarAdapter::colour_ring(const std::vector<UObject*>& rings, UObject* material, const motion::AimSample& aim)
{
	// The values FXArmRingChangeColor's timeline ends on
	const std::array<std::pair<std::wstring_view, motion::Color>, 3> colours{ { { L"Color", aim.colour },
		{ L"PowerMaxColor", aim.colour }, { L"PowerMinColor", power_min(aim.colour) } } };
	const std::array<std::pair<std::wstring_view, float>, 2> floats{ { { L"Glow", aim.glow },
		{ L"RotationRate", aim.rotation_rate } } };
	for (UObject* component : rings)
	{
		if (ue::Frame* set = frame(component, L"SetColorParameter"))
		{
			for (const auto& [parameter, value] : colours)
			{
				if (const auto named = name(std::wstring(parameter)))
				{
					set->set<ue::FName>(L"ParameterName", *named).set_struct(L"Param", L"LinearColor", bytes_of(value));
					(void)set->invoke(component);
				}
			}
		}
		if (ue::Frame* set = frame(component, L"SetFloatParameter"))
		{
			for (const auto& [parameter, value] : floats)
			{
				if (const auto named = name(std::wstring(parameter)))
				{
					set->set<ue::FName>(L"ParameterName", *named).set<float>(L"Param", value);
					(void)set->invoke(component);
				}
			}
		}
	}
	const auto glow = name(L"GlowColor");
	if (ue::Frame* set = frame(material, L"SetVectorParameterValue"); set != nullptr && glow)
	{
		set->set<ue::FName>(L"ParameterName", *glow).set_struct(L"Value", L"LinearColor", bytes_of(aim.colour));
		(void)set->invoke(material);
	}
}

void AvatarAdapter::shot_missed(std::string_view cause)
{
	++m_shots_missed;
	warn_once("avatars: another player's shot is not shown here: " + std::string(cause));
}

void AvatarAdapter::shoot(UObject* actor, const motion::AimSample& aim)
{
	// The start as SpawnProjectile's: ProjectileSpawnLocation, on the hand's socket, as this machine's own world
	// character has it
	UObject* pawn = local_pawn();
	UObject* start_point = pawn != nullptr && is_a(pawn, world_character_class)
							   ? object_field(pawn, L"ProjectileSpawnLocation")
							   : nullptr;
	const auto socket = read<ue::FName>(start_point, L"AttachSocketName");
	const auto offset = read<Vec>(start_point, L"RelativeLocation");
	if (!socket || !offset)
	{
		shot_missed("no world character here to place it by");
		return;
	}
	UObject* klass = reinterpret_cast<UObject*>(ue::reflection::find_class(projectile_class));
	UObject* sound = ue::objects::find_object(shot_sound);
	if (klass == nullptr || sound == nullptr)
	{
		shot_missed("its projectile or its sound is not loaded");
		return;
	}
	UObject* mesh = object_field(actor, L"Mesh");
	ue::Frame* socket_at = frame(mesh, L"GetSocketTransform");
	ue::Frame* transform_location = static_frame(kismet_math, L"TransformLocation");
	ue::Frame* look_at = static_frame(kismet_math, L"FindLookAtRotation");
	ue::Frame* along = static_frame(kismet_math, L"Conv_VectorToRotator");
	ue::Frame* make_transform = static_frame(kismet_math, L"MakeTransform");
	ue::Frame* begin = static_frame(access::gameplay_statics, L"BeginDeferredActorSpawnFromClass");
	ue::Frame* finish = static_frame(access::gameplay_statics, L"FinishSpawningActor");
	ue::Frame* play = static_frame(access::gameplay_statics, L"PlaySoundAtLocation");
	if (socket_at == nullptr || transform_location == nullptr || look_at == nullptr || along == nullptr
		|| make_transform == nullptr || begin == nullptr || finish == nullptr || play == nullptr)
	{
		shot_missed("a function it needs is missing");
		return;
	}

	using Transform = std::array<double, 12>;
	socket_at->set<ue::FName>(L"InSocketName", *socket).set_raw(L"TransformSpace", bytes_of(world_space));
	const auto hand = socket_at->invoke(mesh)
						  ? struct_value<Transform>(socket_at->get_struct(L"ReturnValue", L"Transform"))
						  : std::nullopt;
	if (!hand)
	{
		shot_missed("the avatar's hand is not found");
		return;
	}
	transform_location->set_struct(L"T", L"Transform", bytes_of(*hand))
		.set_struct(L"Location", L"Vector", bytes_of(*offset));
	const auto start = transform_location->invoke_static()
						   ? struct_value<Vec>(transform_location->get_struct(L"ReturnValue", L"Vector"))
						   : std::nullopt;
	const Vec target{ aim.location.x, aim.location.y, aim.location.z };
	const Vec direction{ aim.direction.x, aim.direction.y, aim.direction.z };
	std::optional<Vec> rotation;
	if (start && aim.hit)
	{
		look_at->set_struct(L"Start", L"Vector", bytes_of(*start)).set_struct(L"Target", L"Vector", bytes_of(target));
		rotation = look_at->invoke_static() ? struct_value<Vec>(look_at->get_struct(L"ReturnValue", L"Rotator"))
											: std::nullopt;
	}
	else if (start)
	{
		along->set_struct(L"InVec", L"Vector", bytes_of(direction));
		rotation
			= along->invoke_static() ? struct_value<Vec>(along->get_struct(L"ReturnValue", L"Rotator")) : std::nullopt;
	}
	std::optional<Transform> transform;
	if (rotation)
	{
		make_transform->set_struct(L"Location", L"Vector", bytes_of(*start))
			.set_struct(L"Rotation", L"Rotator", bytes_of(*rotation))
			.set_struct(L"Scale", L"Vector", bytes_of(Vec{ 1, 1, 1 }));
		transform = make_transform->invoke_static()
						? struct_value<Transform>(make_transform->get_struct(L"ReturnValue", L"Transform"))
						: std::nullopt;
	}
	if (!transform)
	{
		shot_missed("its start or rotation could not be made");
		return;
	}

	begin->set<UObject*>(L"WorldContextObject", actor)
		.set<UObject*>(L"ActorClass", klass)
		.set_struct(L"SpawnTransform", L"Transform", bytes_of(*transform))
		.set_raw(L"CollisionHandlingOverride", bytes_of(spawn_collision_default))
		.set<UObject*>(L"Owner", nullptr)
		.set_raw(L"TransformScaleMethod", bytes_of(spawn_scale_override));
	UObject* arrow = begin->invoke_static() ? begin->get<UObject*>(L"ReturnValue").value_or(nullptr) : nullptr;
	if (arrow == nullptr)
	{
		shot_missed("its projectile did not spawn");
		return;
	}
	// A miss's location is the empty hit's zero, as on the shooter's machine
	write<double>(arrow, L"Length", std::hypot(target.x - start->x, target.y - start->y, target.z - start->z));
	finish->set<UObject*>(L"Actor", arrow)
		.set_struct(L"SpawnTransform", L"Transform", bytes_of(*transform))
		.set_raw(L"TransformScaleMethod", bytes_of(spawn_scale_override));
	(void)finish->invoke_static();
	UObject* beam = object_field(arrow, L"FX_Projectile");
	if (ue::Frame* set = frame(beam, L"SetColorParameter"))
	{
		for (const auto& [parameter, value] : { std::pair{ L"PowerMinColor", power_min(aim.shot_colour) },
				 std::pair{ L"PowerMaxColor", aim.shot_colour } })
		{
			if (const auto named = name(parameter))
			{
				set->set<ue::FName>(L"ParameterName", *named).set_struct(L"Param", L"LinearColor", bytes_of(value));
				(void)set->invoke(beam);
			}
		}
	}
	const Vec at = location(actor).value_or(*start);
	play->set<UObject*>(L"WorldContextObject", actor)
		.set<UObject*>(L"Sound", sound)
		.set_struct(L"Location", L"Vector", bytes_of(at))
		.set_struct(L"Rotation", L"Rotator", bytes_of(Vec{}))
		.set<float>(L"VolumeMultiplier", 1)
		.set<float>(L"PitchMultiplier", 1)
		.set<float>(L"StartTime", 0);
	(void)play->invoke_static();
	++m_shots_shown;
}

void AvatarAdapter::ride(net::PlayerId player, Avatar& avatar)
{
	UObject* actor = avatar.esquie.actor.get();
	if (avatar.dismounting || actor == nullptr || ue::objects::is_garbage(actor))
	{
		// Riding again before the dismount ended: a new Esquie, as the owner's game spawns one
		destroy_esquie(avatar);
		UObject* klass = load_class(std::wstring(esquie_class_path), m_esquie_class, m_esquie_request, avatar.state);
		if (klass == nullptr || !spawn_esquie(avatar, klass))
		{
			return;
		}
		actor = avatar.esquie.actor.get();
		core::log::info("avatars: player {} is shown riding Esquie ({})", player, indexes(actor));
	}
	drive_body(avatar.esquie, avatar.shown, actor);
	drive_esquie(avatar, actor);
	watch(player, "Esquie", avatar.esquie, actor);
}

bool AvatarAdapter::spawn_esquie(Avatar& avatar, UObject* klass)
{
	UObject* pawn = local_pawn();
	if (pawn == nullptr)
	{
		return false;
	}
	const motion::MotionSample& at = avatar.shown.motion;
	const ue::spawn::Placement placement{ at.location.x, at.location.y, at.location.z, at.rotation.yaw };
	auto actor = ue::spawn::begin(pawn, klass, placement);
	if (!actor)
	{
		avatar.state = "spawn failed: " + actor.error();
		warn_once("avatars: Esquie " + avatar.state);
		return false;
	}
	write<std::uint8_t>(*actor, L"AutoPossessAI", possess_disabled);
	// Known from its begin play on, which the skip hooks catch
	avatar.esquie.actor = ue::Weak::from(*actor);
	if (const auto finished = ue::spawn::finish(*actor, placement); !finished)
	{
		avatar.state = "spawn failed: " + finished.error();
		warn_once("avatars: Esquie " + avatar.state);
		destroy(avatar.esquie);
		return false;
	}

	// The game's own Esquie turns the walker's streaming source off as it takes over; this one would stream the world
	// around the other player
	UObject* source = object_field(*actor, L"WorldPartitionStreamingSource");
	if (ue::Frame* off = frame(source, L"DisableStreamingSource"))
	{
		(void)off->invoke(source);
	}
	// Nothing here reacts to it, and of its components only the skeletal meshes and the effects tick
	std::set<const UObject*> seen;
	for (const ue::reflection::Property& property :
		ue::reflection::properties_of_class(access::struct_of(*actor), L"ObjectProperty"))
	{
		UObject* component
			= *reinterpret_cast<UObject* const*>(reinterpret_cast<const std::byte*>(*actor) + property.offset);
		if (component == nullptr || ue::objects::is_garbage(component) || ue::objects::outer_of(component) != *actor
			|| !seen.insert(component).second || !is_a(component, L"ActorComponent"))
		{
			continue;
		}
		if (is_a(component, L"PrimitiveComponent"))
		{
			no_collision(component);
		}
		if (is_a(component, L"SkeletalMeshComponent") || is_a(component, L"NiagaraComponent"))
		{
			continue;
		}
		if (ue::Frame* tick = frame(component, L"SetComponentTickEnabled"))
		{
			tick->set<bool>(L"bEnabled", false);
			(void)tick->invoke(component);
		}
	}
	no_root_motion(*actor);
	possess(avatar.esquie, pawn, placement);
	// For ALS's own update; the skipped possession would have turned it on
	if (ue::Frame* tick = frame(*actor, L"SetActorTickEnabled"))
	{
		tick->set<bool>(L"bEnabled", true);
		(void)tick->invoke(*actor);
	}
	avatar.rider_mode.reset();
	avatar.look = {};
	avatar.dismounting = false;
	avatar.state = "riding";
	m_montages.retry_missing();
	return true;
}

void AvatarAdapter::drive_esquie(Avatar& avatar, UObject* actor)
{
	if (!avatar.shown.pose)
	{
		return;
	}
	const motion::PoseSample& pose = *avatar.shown.pose;
	if (avatar.rider_mode != pose.rider_mode)
	{
		set_rider_mode(actor, pose.rider_mode);
	}
	const RiderLook look
		= next_look(avatar.look, avatar.rider_mode, pose.rider_mode, avatar.shown.motion.movement_mode);
	avatar.rider_mode = pose.rider_mode;
	if (look.splash != avatar.look.splash)
	{
		UObject* splash = object_field(actor, L"FX_SplashWater");
		if (ue::Frame* set = frame(splash, look.splash ? L"Activate" : L"Deactivate"))
		{
			if (look.splash)
			{
				set->set<bool>(L"bReset", false);
			}
			(void)set->invoke(splash);
		}
	}
	if (look.wet != avatar.look.wet)
	{
		UObject* mesh = object_field(actor, L"Mesh");
		const auto sweat = name(L"Sweat");
		if (ue::Frame* set = frame(mesh, L"SetScalarParameterValueOnMaterials"); set != nullptr && sweat)
		{
			set->set<ue::FName>(L"ParameterName", *sweat).set<float>(L"ParameterValue", look.wet ? esquie_wet : 0.0f);
			(void)set->invoke(mesh);
		}
	}
	avatar.look = look;
	write(actor, L"LastFlyInputUnscaled", Vec{ 0, 0, static_cast<double>(pose.fly_input) });
	static constexpr std::array<std::string_view, 3> modes{ "riding: normal", "riding: boat", "riding: fly" };
	avatar.state = modes[static_cast<std::size_t>(pose.rider_mode)];
}

void AvatarAdapter::set_rider_mode(UObject* actor, motion::RiderMode mode)
{
	// What ChangeMovementMode sets, without its broadcast: its handler changes this machine's ambience
	const std::uint8_t now = static_cast<std::uint8_t>(mode);
	write<std::uint8_t>(actor, L"PreviousMovementMode", read<std::uint8_t>(actor, L"CurrentMovementMode").value_or(0));
	write<std::uint8_t>(actor, L"CurrentMovementMode", now);
	// The ALS speeds of the mode, which the graph's play rates divide by
	UObject* table = ue::objects::find_object(esquie_movement_table);
	const auto row = name(std::wstring(esquie_movement_rows[now]));
	ue::Frame* set = frame(actor, L"SetMovementModel");
	if (table == nullptr || !row || set == nullptr)
	{
		warn_once("avatars: no movement model for Esquie's modes");
		return;
	}
	// FDataTableRowHandle {UDataTable* DataTable; FName RowName}
	std::array<std::byte, sizeof(UObject*) + sizeof(ue::FName)> handle{};
	std::memcpy(handle.data(), &table, sizeof(UObject*));
	std::memcpy(handle.data() + sizeof(UObject*), &*row, sizeof(ue::FName));
	set->set_struct(L"Model", L"DataTableRowHandle", handle);
	(void)set->invoke(actor);
}

void AvatarAdapter::dismount(Avatar& avatar)
{
	UObject* actor = avatar.esquie.actor.get();
	UObject* anim = actor != nullptr ? object_field(object_field(actor, L"Mesh"), L"AnimScriptInstance") : nullptr;
	UObject* montage = ue::objects::find_object(esquie_dismount_montage);
	if (anim != nullptr && montage != nullptr && !avatar.dismounting)
	{
		// Left where it stands: what the owner's streams carry now is its walker
		avatar.dismounting = true;
		UObject* movement = object_field(actor, L"CharacterMovement");
		write(movement, L"Velocity", Vec{});
		write(movement, L"Acceleration", Vec{});
		if (ue::Frame* play = frame(anim, L"Montage_Play"))
		{
			play->set<UObject*>(L"MontageToPlay", montage)
				.set<float>(L"InPlayRate", 1.0f)
				.set_raw(L"ReturnValueType", bytes_of(montage_length))
				.set<float>(L"InTimeToStartMontageAt", 0.0f)
				.set<bool>(L"bStopAllMontages", true);
			(void)play->invoke(anim);
		}
	}
	ue::Frame* playing = anim != nullptr && montage != nullptr ? frame(anim, L"Montage_IsPlaying") : nullptr;
	if (playing != nullptr)
	{
		playing->set<UObject*>(L"Montage", montage);
		if (playing->invoke(anim) && playing->get<bool>(L"ReturnValue").value_or(false))
		{
			return;
		}
	}
	destroy_esquie(avatar);
}

void AvatarAdapter::no_collision(UObject* component)
{
	if (ue::Frame* collision = frame(component, L"SetCollisionEnabled"))
	{
		collision->set_raw(L"NewType", bytes_of(collision_none));
		(void)collision->invoke(component);
	}
	if (ue::Frame* overlaps = frame(component, L"SetGenerateOverlapEvents"))
	{
		overlaps->set<bool>(L"bInGenerateOverlapEvents", false);
		(void)overlaps->invoke(component);
	}
}

void AvatarAdapter::no_root_motion(UObject* actor)
{
	UObject* anim = object_field(object_field(actor, L"Mesh"), L"AnimScriptInstance");
	if (ue::Frame* root = frame(anim, L"SetRootMotionMode"))
	{
		root->set_raw(L"Value", bytes_of(ignore_root_motion));
		(void)root->invoke(anim);
	}
}

void AvatarAdapter::watch(net::PlayerId player, std::string_view what, Body& body, UObject* actor)
{
	UObject* mesh = object_field(actor, L"Mesh");
	const Liveness now{ m_reflected.call_bool(actor, L"IsActorTickEnabled").value_or(false),
		m_reflected.call_bool(mesh, L"IsComponentTickEnabled").value_or(false),
		read_bool(mesh, L"bPauseAnims").value_or(false), read_bool(mesh, L"bNoSkeletonUpdate").value_or(false) };
	if (body.liveness == now)
	{
		return;
	}
	body.liveness = now;
	core::log::debug("avatars: player {}'s {}: actor tick {}, mesh tick {}, animation {}, skeleton {}", player, what,
		now.ticks ? "on" : "off", now.mesh_ticks ? "on" : "off", now.anims_paused ? "paused" : "running",
		now.skeleton_frozen ? "frozen" : "updating");
}

void AvatarAdapter::destroy(Body& body)
{
	if (const UObject* actor = body.actor.get())
	{
		core::log::info("avatars: an avatar is destroyed ({})", indexes(actor));
	}
	// The controller first: its pawn is still known as this adapter's while it is unpossessed
	ue::spawn::destroy(body.controller.get());
	ue::spawn::destroy(body.actor.get());
	body = Body{};
}

void AvatarAdapter::destroy_esquie(Avatar& avatar)
{
	destroy(avatar.esquie);
	avatar.rider_mode.reset();
	avatar.look = {};
	avatar.dismounting = false;
}

void AvatarAdapter::destroy(Avatar& avatar)
{
	ue::spawn::destroy(avatar.rope.get());
	avatar.rope = {};
	destroy(avatar.walker);
	destroy_esquie(avatar);
}

bool AvatarAdapter::is_avatar(const UObject* actor) const
{
	return std::ranges::any_of(m_avatars,
		[&](const auto& entry)
		{
			return entry.second.walker.actor.get() == actor;
		});
}

UObject* AvatarAdapter::walker(net::PlayerId player) const
{
	const auto found = m_avatars.find(player);
	return found != m_avatars.end() ? found->second.walker.actor.get() : nullptr;
}

bool AvatarAdapter::skips(std::size_t which, const UObject* object)
{
	const bool puppet = std::ranges::any_of(m_avatars,
		[&](const auto& entry)
		{
			return entry.second.esquie.actor.get() == object;
		});
	if (puppet)
	{
		++m_skipped[which];
	}
	return puppet;
}

void AvatarAdapter::look_ahead(UObject* avatar)
{
	for (const auto& [player, entry] : m_avatars)
	{
		if (entry.walker.actor.get() != avatar)
		{
			continue;
		}
		const motion::MotionSample& m = entry.shown.motion;
		const double pitch = m.control_pitch * std::numbers::pi / 180.0;
		const double yaw = m.control_yaw * std::numbers::pi / 180.0;
		// FTransform: an identity rotation, the point, a unit scale
		const std::array<double, 12> transform{ 0, 0, 0, 1,
			m.location.x + look_ahead_cm * std::cos(pitch) * std::cos(yaw),
			m.location.y + look_ahead_cm * std::cos(pitch) * std::sin(yaw),
			m.location.z + head_cm + look_ahead_cm * std::sin(pitch), 0, 1, 1, 1, 0 };
		write(avatar, L"LookAtTransform", transform);
		return;
	}
}

void AvatarAdapter::look_changed(const std::string& character, bool loading)
{
	std::vector<UObject*> skins;
	for (const auto& [player, avatar] : m_avatars)
	{
		UObject* actor = avatar.walker.actor.get();
		if (actor != nullptr && same_character(avatar.character, character))
		{
			skins.push_back(object_field(actor, avatar_skin));
		}
	}
	if (m_active && !loading)
	{
		level_skins(character, skins);
	}
	for (UObject* skin : skins)
	{
		if (ue::Frame* customize = frame(skin, L"ApplyCustomizationFromCharacterData"))
		{
			(void)customize->invoke(skin);
		}
	}
}

void AvatarAdapter::level_skins(const std::string& character, std::vector<UObject*>& out)
{
	const ue::UClass* klass = ue::reflection::find_class(hero_skin_class);
	if (klass == nullptr)
	{
		return;
	}
	// Only collected here: a call may make objects while the array is walked
	ue::objects::for_each(
		[&](UObject* object, std::int32_t)
		{
			if (ue::objects::class_of(object) != klass || ue::objects::is_template(object)
				|| ue::objects::is_garbage(object) || is_avatar(ue::objects::outer_of(object)))
			{
				return;
			}
			const std::optional<ue::FName> name = read<ue::FName>(object, L"CharacterHardcodedName");
			if (name && same_character(core::text::to_utf8(ue::names::to_string(*name)), character))
			{
				out.push_back(object);
			}
		});
}

void AvatarAdapter::show_own_look(const std::string& character, std::span<const std::byte> customization)
{
	const std::optional<ue::FName> current = read<ue::FName>(m_game.game_instance(), L"CurrentCharacterWorld");
	UObject* pawn = local_pawn();
	// Riding, the pawn is Esquie, a world character too: the rider takes the look at its next setup
	if (!current || pawn == nullptr || !is_a(pawn, world_character_class) || is_a(pawn, esquie_class)
		|| !same_character(core::text::to_utf8(ue::names::to_string(*current)), character))
	{
		return;
	}
	if (ue::Frame* set = frame(pawn, L"SetCharacterCustomization"))
	{
		set->set_struct(L"CharacterCustomization", L"S_CharacterCustomization", customization)
			.set<ue::FName>(L"Character Name", *current);
		if (const auto called = set->invoke(pawn); !called)
		{
			warn_once("avatars: " + called.error());
		}
	}
}

void AvatarAdapter::update_alterations()
{
	for (const auto& [player, avatar] : m_avatars)
	{
		UObject* alterations = object_field(avatar.walker.actor.get(), L"BP_CharacterVisualAlterationsComponent");
		if (ue::Frame* update = frame(alterations, L"OnCharacterUpdateNeeded"))
		{
			if (const auto called = update->invoke(alterations); !called)
			{
				warn_once("avatars: " + called.error());
			}
		}
	}
}

void AvatarAdapter::set_companions(bool on)
{
	m_companions = on;
	if (on == m_companions_applied)
	{
		return;
	}
	// No pawn with a manager (a battle, a map change): tried again on the next call
	UObject* manager = object_field(local_pawn(), L"BP_AICompanion_CompanionManager");
	if (manager == nullptr)
	{
		return;
	}
	m_companions_applied = on;
	if (!on)
	{
		if (ue::Frame* unspawn = frame(manager, L"UnspawnAllCompanions"))
		{
			unspawn->set<bool>(L"Instant", false);
			(void)unspawn->invoke(manager);
		}
	}
	else if (ue::Frame* spawn_all = frame(manager, L"SpawnAllCompanions"))
	{
		(void)spawn_all->invoke(manager);
	}
	core::log::info("avatars: the game's companions are {}", on ? "back" : "off");
}

std::vector<UObject*> AvatarAdapter::shown_characters(bool own)
{
	std::vector<UObject*> out;
	const auto add = [&](UObject* actor)
	{
		// A watcher's own pawn and a watched talker's avatar are hidden
		if (actor != nullptr && !ue::objects::is_garbage(actor) && !read_bool(actor, L"bHidden").value_or(true))
		{
			out.push_back(actor);
		}
	};
	if (own)
	{
		add(local_pawn());
	}
	for (const auto& [player, avatar] : m_avatars)
	{
		add((avatar.riding ? avatar.esquie : avatar.walker).actor.get());
	}
	return out;
}

std::vector<AvatarAdapter::AvatarRow> AvatarAdapter::view() const
{
	std::vector<AvatarRow> out;
	for (const auto& [player, avatar] : m_avatars)
	{
		const Body& driven = avatar.riding ? avatar.esquie : avatar.walker;
		const bool aiming = !avatar.riding && avatar.ring && avatar.ring->aim.ring != motion::Ring::off;
		const std::string state = avatar.state + (avatar.dismounting ? ", Esquie dismounting" : "")
								  + (driven.hidden.valid() ? ", hidden in its dialogue" : "");
		out.push_back({ player, avatar.character, state, driven.montage.montage(), avatar.shown.motion.movement_mode,
			avatar.shown.motion.custom_mode, aiming });
	}
	return out;
}

} // namespace e33::game
