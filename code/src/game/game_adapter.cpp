#include "game_adapter.hpp"

#include "save_guard.hpp"
#include "ue_access.hpp"

#include <e33/ue/fname.hpp>
#include <e33/ue/frame.hpp>
#include <e33/ue/reflection.hpp>
#include <e33/ue/save_games.hpp>

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <atomic>
#include <cstring>
#include <set>

namespace e33::game
{

namespace
{

using namespace access;
using ue::UObject;

constexpr std::wstring_view game_instance_class = L"BP_jRPG_GI_Custom_C";
constexpr std::wstring_view world_controller_class = L"BP_jRPG_Controller_World_C";
constexpr std::wstring_view save_base_class = L"BP_SaveGameBase_C";
constexpr std::wstring_view custom_library
	= L"/Game/jRPGTemplate/Blueprints/Basics/FL_jRPG_CustomFunctionLibrary.FL_jRPG_CustomFunctionLibrary_C";

// Reflected calls fail if these buffer sizes differ from the game's parameter structs.
constexpr std::size_t game_menu_parameters_size = 0x18;
constexpr std::size_t load_request_size = 0x28;
constexpr std::size_t load_overrides_size = 0x80;
// FTransform with doubles: Rotation (FQuat), Translation and Scale3D (FVector), each padded to 32 bytes
constexpr std::size_t transform_rotation = 0x00;
constexpr std::size_t transform_translation = 0x20;
constexpr std::size_t transform_scale = 0x40;

std::atomic<bool> g_isolated = false;
std::atomic<std::uint64_t> g_kept_out = 0;

// A save object of the class the save manager writes.
std::expected<UObject*, std::string> new_save_object(UObject* save_manager)
{
	const auto klass = call_object(save_manager, L"GetSaveGameObjectClass", L"ReturnValue");
	if (!klass || *klass == nullptr)
	{
		return std::unexpected(klass ? std::string("no save object class") : klass.error());
	}
	auto create = ue::Frame::resolve(ue::reflection::find_class(gameplay_statics), L"CreateSaveGameObject");
	if (!create)
	{
		return std::unexpected(create.error());
	}
	create->set<UObject*>(L"SaveGameClass", *klass);
	if (const auto called = create->invoke_static(); !called)
	{
		return std::unexpected(called.error());
	}
	UObject* object = create->get<UObject*>(L"ReturnValue").value_or(nullptr);
	if (object == nullptr)
	{
		return std::unexpected("CreateSaveGameObject returned nothing");
	}
	return object;
}

// The raw bytes of a property, put back when this goes out of scope.
class RestoredField
{
public:
	RestoredField(UObject* object, std::wstring_view name)
	{
		if (object == nullptr)
		{
			return;
		}
		const ue::reflection::Property property = ue::reflection::find_property(struct_of(object), name);
		if (!property)
		{
			warn_once("no property " + core::text::to_utf8(name) + " to keep across a snapshot");
			return;
		}
		m_object = ue::Weak::from(object);
		m_offset = property.offset;
		const auto* at = reinterpret_cast<const std::byte*>(object) + property.offset;
		m_bytes.assign(at, at + property.element_size);
	}
	~RestoredField()
	{
		if (UObject* object = m_object.get())
		{
			std::memcpy(reinterpret_cast<std::byte*>(object) + m_offset, m_bytes.data(), m_bytes.size());
		}
	}
	RestoredField(const RestoredField&) = delete;
	RestoredField& operator=(const RestoredField&) = delete;

private:
	ue::Weak m_object;
	std::uint32_t m_offset = 0;
	std::vector<std::byte> m_bytes;
};

bool keep_out(std::wstring_view name, ue::save_games::Operation operation) noexcept
{
	if (!g_isolated.load(std::memory_order_acquire) || !save_guard::is_protected(name))
	{
		return false;
	}
	g_kept_out.fetch_add(1, std::memory_order_relaxed);
	try
	{
		core::log::debug("saves: kept {} of {} off the disk",
			operation == ue::save_games::Operation::write ? "a write" : "a delete", core::text::to_utf8(name));
	}
	catch (...)
	{}
	return true;
}

template<typename T> void put(std::vector<std::byte>& bytes, std::size_t offset, const T& value)
{
	std::memcpy(bytes.data() + offset, &value, sizeof(T));
}

} // namespace

Place place_of(std::span<const std::byte, transform_size> transform)
{
	Place place;
	std::memcpy(place.rotation.data(), transform.data() + transform_rotation, sizeof(place.rotation));
	std::memcpy(place.location.data(), transform.data() + transform_translation, sizeof(place.location));
	std::memcpy(place.scale.data(), transform.data() + transform_scale, sizeof(place.scale));
	return place;
}

void write_place(std::span<std::byte, transform_size> transform, const Place& place)
{
	std::memcpy(transform.data() + transform_rotation, place.rotation.data(), sizeof(place.rotation));
	std::memcpy(transform.data() + transform_translation, place.location.data(), sizeof(place.location));
	std::memcpy(transform.data() + transform_scale, place.scale.data(), sizeof(place.scale));
}

UObject* GameAdapter::game_instance()
{
	if (UObject* cached = m_game_instance.get())
	{
		return cached;
	}
	UObject* found = nullptr;
	ue::objects::for_each(
		[&](UObject* object, std::int32_t)
		{
			if (found == nullptr && !ue::objects::is_garbage(object) && class_name(object) == game_instance_class
				&& !ue::names::to_string(ue::objects::name_of(object)).starts_with(L"Default__"))
			{
				found = object;
			}
		});
	m_game_instance = ue::Weak::from(found);
	return found;
}

UObject* GameAdapter::save_manager()
{
	return m_reflected.object_field(game_instance(), L"SaveManager");
}

UObject* GameAdapter::player_controller()
{
	UObject* instance = game_instance();
	return instance != nullptr ? first_player(instance, L"GetPlayerController") : nullptr;
}

UObject* GameAdapter::world_controller()
{
	UObject* controller = player_controller();
	return is_a(controller, world_controller_class) ? controller : nullptr;
}

Busy GameAdapter::busy()
{
	UObject* instance = game_instance();
	if (instance == nullptr || !m_reflected.read_bool(instance, L"SaveLoaded").value_or(false))
	{
		return Busy::no_game;
	}
	UObject* controller = world_controller();
	if (controller == nullptr)
	{
		return Busy::no_game;
	}
	if (m_reflected.call_bool(controller, L"IsInBattle").value_or(false)
		|| m_reflected.call_bool(controller, L"IsInBattleBeginTransition").value_or(false))
	{
		return Busy::battle;
	}
	if (m_reflected.read_bool(instance, L"IsChangingMap").value_or(false))
	{
		return Busy::map_change;
	}
	if (m_reflected.call_bool(controller, L"IsAreaChangeInProgress", L"ReturnNode").value_or(false))
	{
		return Busy::area_change;
	}
	UObject* manager = save_manager();
	if (m_reflected.read_bool(manager, L"SaveIsInProgress").value_or(false)
		|| m_reflected.read_bool(manager, L"LoadIsInProgress").value_or(false))
	{
		return Busy::save_or_load;
	}
	if (m_reflected
			.call_bool(m_reflected.object_field(controller, L"BP_GameActionExecutorComponent"), L"ShouldBlockAutoSave")
			.value_or(false))
	{
		return Busy::game_action;
	}
	UObject* dialogue = m_reflected.object_field(controller, L"BP_DialogueSystemComponent");
	if (m_reflected.call_bool(dialogue, L"HasActiveDialogue").value_or(false)
		|| m_reflected.call_bool(dialogue, L"HasDialogueInQueue").value_or(false))
	{
		return Busy::dialogue;
	}
	// The game menu edits the party and the inventory; the Esc menu only pauses, as the snapshot does
	if (m_reflected.read_bool(controller, L"IsGameMenuVisible").value_or(false))
	{
		return Busy::menu;
	}
	UObject* character = first_player(instance, L"GetPlayerCharacter");
	if (!m_reflected.call_bool(m_reflected.object_field(character, L"CharacterMovement"), L"IsMovingOnGround")
			.value_or(true))
	{
		return Busy::not_on_ground;
	}
	return Busy::none;
}

bool GameAdapter::game_paused()
{
	ue::Frame* frame = m_reflected.static_frame(gameplay_statics, L"IsGamePaused");
	if (frame == nullptr)
	{
		return false;
	}
	frame->set<UObject*>(L"WorldContextObject", game_instance());
	if (const auto called = frame->invoke_static(); !called)
	{
		warn_once(called.error());
		return false;
	}
	return frame->get<bool>(L"ReturnValue").value_or(false);
}

float GameAdapter::time_dilation()
{
	UObject* controller = player_controller();
	UObject* world
		= controller != nullptr ? m_reflected.object_field(ue::objects::outer_of(controller), L"OwningWorld") : nullptr;
	ue::Frame* get = world != nullptr ? m_reflected.frame(world, L"K2_GetWorldSettings") : nullptr;
	if (get == nullptr)
	{
		return 1;
	}
	if (const auto called = get->invoke(world); !called)
	{
		warn_once(called.error());
		return 1;
	}
	UObject* settings = get->get<UObject*>(L"ReturnValue").value_or(nullptr);
	if (settings == nullptr)
	{
		return 1;
	}
	// AWorldSettings::GetEffectiveTimeDilation's product: GetGlobalTimeDilation gives the first alone, and a level
	// sequence's slow motion track writes the second
	float scale = 1;
	for (const std::wstring_view factor : { L"TimeDilation", L"CinematicTimeDilation", L"DemoPlayTimeDilation" })
	{
		scale *= m_reflected.read<float>(settings, factor).value_or(1);
	}
	return scale;
}

bool GameAdapter::gameplay_paused()
{
	return m_reflected.call_bool(world_controller(), L"IsGameplayPaused", L"IsPaused").value_or(false);
}

bool GameAdapter::menu_open()
{
	// Photo mode's own controller replaces the world controller as the player's
	if (m_reflected.object_field(game_instance(), L"PhotoModeController") != nullptr)
	{
		return true;
	}
	UObject* controller = world_controller();
	return m_reflected.read_bool(controller, L"IsGameMenuVisible").value_or(false)
		   || m_reflected.read_bool(controller, L"IsPauseMenuVisible").value_or(false)
		   || m_reflected.read_bool(controller, L"IsSavePointMenuVisible").value_or(false);
}

bool GameAdapter::ui_input()
{
	return m_reflected.read_bool(world_controller(), L"bShowMouseCursor").value_or(false);
}

void GameAdapter::pause_game(bool paused)
{
	ue::Frame* frame = m_reflected.static_frame(gameplay_statics, L"SetGamePaused");
	if (frame == nullptr)
	{
		return;
	}
	frame->set<UObject*>(L"WorldContextObject", game_instance()).set<bool>(L"bPaused", paused);
	m_own_pause_call = true;
	const auto called = frame->invoke_static();
	m_own_pause_call = false;
	if (!called)
	{
		core::log::warn("game: {} the game failed: {}", paused ? "pausing" : "resuming", called.error());
	}
}

// The engine's pause, the one the game's Esc menu uses: the whole world stops, the pawn included.
void GameAdapter::set_paused(bool paused)
{
	if (paused)
	{
		m_holding_pause = true;
		m_game_holds_pause = game_paused();
		if (!m_game_holds_pause)
		{
			pause_game(true);
		}
		return;
	}
	m_holding_pause = false;
	if (!m_game_holds_pause)
	{
		pause_game(false);
	}
	m_game_holds_pause = false;
}

void GameAdapter::game_paused_or_resumed()
{
	if (!m_holding_pause)
	{
		return;
	}
	m_game_holds_pause = game_paused();
	if (!m_game_holds_pause)
	{
		pause_game(true);
	}
}

bool GameAdapter::close_pause_menu()
{
	UObject* controller = world_controller();
	if (controller == nullptr || !bool_property(controller, L"IsPauseMenuVisible").value_or(false))
	{
		return false;
	}
	auto frame = frame_of(controller, L"MakePauseMenuVisible");
	if (!frame)
	{
		warn_once(frame.error());
		return false;
	}
	if (const auto called = frame->set<bool>(L"InIsVisible", false).invoke(controller); !called)
	{
		warn_once(called.error());
		return false;
	}
	core::log::info("game: closed the game's pause menu");
	return true;
}

bool GameAdapter::close_game_menu()
{
	UObject* controller = world_controller();
	if (controller == nullptr || !bool_property(controller, L"IsGameMenuVisible").value_or(false))
	{
		return false;
	}
	auto frame = frame_of(controller, L"MakeGameMenuVisible");
	if (!frame)
	{
		warn_once(frame.error());
		return false;
	}
	const std::vector<std::byte> parameters(game_menu_parameters_size, std::byte{ 0 });
	if (const auto called = frame->set<bool>(L"Visible", false)
			.set_struct(L"GameMenuParameters", L"S_GameMenuParameters", parameters)
			.invoke(controller);
		!called)
	{
		warn_once(called.error());
		return false;
	}
	// The call passes a gate shut while the menu's own open or close fade plays, so it may have done nothing yet
	if (!bool_property(controller, L"IsGameMenuVisible").value_or(false))
	{
		core::log::info("game: closed the game menu");
	}
	return true;
}

void GameAdapter::tutorials_changed()
{
	UObject* tutorials = m_reflected.object_field(world_controller(), L"BP_TutorialSystemComponent");
	if (tutorials == nullptr)
	{
		return;
	}
	// Its body is that broadcast alone
	auto frame = frame_of(tutorials, L"OnCVarAutoSkipTutorialsChanged");
	if (!frame)
	{
		warn_once(frame.error());
		return;
	}
	if (const auto called = frame->set<bool>(L"NewValue", false).invoke(tutorials); !called)
	{
		warn_once(called.error());
	}
}

std::optional<Level> GameAdapter::level(UObject* world_context)
{
	ue::Frame* get
		= world_context != nullptr ? m_reflected.static_frame(custom_library, L"GetCurrentLevelData") : nullptr;
	if (get == nullptr)
	{
		return std::nullopt;
	}
	if (!m_level_type || !m_level_name)
	{
		const UObject* function
			= ue::reflection::find_function(ue::reflection::find_class(custom_library), L"GetCurrentLevelData");
		for (const ue::reflection::Parameter& parameter : ue::reflection::function_parameters(function))
		{
			if (parameter.property.name == L"LevelData")
			{
				const ue::UStruct* entry = ue::reflection::struct_of(parameter.property);
				const ue::reflection::Property type = ue::reflection::find_property_prefix(entry, L"LevelType_");
				const ue::reflection::Property name = ue::reflection::find_property_prefix(entry, L"DisplayName_");
				if (type && type.element_size == 1 && name
					&& name.element_size == static_cast<std::int32_t>(sizeof(ue::TextHeader)))
				{
					m_level_type = type.offset;
					m_level_name = name.offset;
				}
			}
		}
		if (!m_level_type || !m_level_name)
		{
			warn_once("game: GetCurrentLevelData has no LevelData.LevelType or DisplayName");
			return std::nullopt;
		}
	}
	get->set<UObject*>(L"__WorldContext", world_context);
	if (const auto called = get->invoke_static(); !called)
	{
		warn_once(called.error());
		return std::nullopt;
	}
	const auto found = get->get<bool>(L"Found");
	const auto data = get->get_struct(L"LevelData", L"FLevelDataEntry");
	if (!found || !*found || !data || data->size() < *m_level_name + sizeof(ue::TextHeader)
		|| data->size() <= *m_level_type)
	{
		return std::nullopt;
	}
	const auto type = static_cast<std::uint8_t>((*data)[*m_level_type]);
	Level out;
	out.type = type <= static_cast<std::uint8_t>(LevelType::camp) ? static_cast<LevelType>(type) : LevelType::invalid;
	// The text lives in the frame's own copy of the row until its next call
	ue::TextHeader name;
	std::memcpy(&name, data->data() + *m_level_name, sizeof(name));
	out.name = name.data != nullptr ? m_reflected.text(name).value_or(std::string()) : std::string();
	return out;
}

void GameAdapter::resume_game()
{
	close_pause_menu();
	close_game_menu();
	if (UObject* controller = world_controller())
	{
		if (object_property(controller, L"PlatformPauseWidget") != nullptr)
		{
			auto frame = frame_of(controller, L"HandlePauseWidget");
			if (frame && frame->set<bool>(L"ShouldPause", false).invoke(controller))
			{
				core::log::info("game: closed the game's focus-loss pause");
			}
		}
	}
	if (game_paused())
	{
		pause_game(false);
		core::log::info("game: resumed the paused game");
	}
}

std::expected<std::vector<std::byte>, std::string> GameAdapter::snapshot()
{
	UObject* instance = game_instance();
	UObject* manager = save_manager();
	if (instance == nullptr || manager == nullptr)
	{
		return std::unexpected("the game instance or its save manager was not found");
	}
	// CreateSaveGameDataFromGameState writes these as a save would; a snapshot must change nothing
	const RestoredField spawn_point(instance, L"SpawnPointTag");
	const RestoredField transform(instance, L"LastSavedTransform");
	const RestoredField level(instance, L"LastSavedLevelName");
	const RestoredField date(instance, L"LastSaveDateTime");
	const RestoredField requested(manager, L"SpawnPointTagRequested");

	const auto data = call_object(manager, L"CreateSaveGameDataFromGameState", L"SaveGameData");
	if (!data || *data == nullptr)
	{
		return std::unexpected(data ? std::string("CreateSaveGameDataFromGameState returned nothing") : data.error());
	}
	const auto object = new_save_object(manager);
	if (!object)
	{
		return std::unexpected(object.error());
	}
	auto convert = frame_of(*object, L"ConvertFromSaveGameData");
	if (!convert)
	{
		return std::unexpected(convert.error());
	}
	convert->set<UObject*>(L"SaveGameData", *data);
	if (const auto called = convert->invoke(*object); !called)
	{
		return std::unexpected(called.error());
	}
	return ue::save_games::to_memory(*object);
}

std::optional<gvas::Header> GameAdapter::own_header()
{
	if (m_own_header)
	{
		return m_own_header;
	}
	const auto object = new_save_object(save_manager());
	if (!object)
	{
		warn_once("cannot learn this game's save format: " + object.error());
		return std::nullopt;
	}
	const auto bytes = ue::save_games::to_memory(*object);
	if (!bytes)
	{
		warn_once("cannot learn this game's save format: " + bytes.error());
		return std::nullopt;
	}
	auto file = gvas::read(*bytes);
	if (!file)
	{
		warn_once("cannot read this game's own save format: " + file.error());
		return std::nullopt;
	}
	m_own_header = std::move(file->header);
	return m_own_header;
}

void GameAdapter::set_isolation(bool on)
{
	g_isolated.store(on, std::memory_order_release);
}

std::optional<Destination> GameAdapter::destination()
{
	UObject* instance = game_instance();
	const ue::reflection::Property level
		= ue::reflection::find_property(struct_of(instance), L"LevelDestinationAssetName");
	const ue::reflection::Property spawn = ue::reflection::find_property(struct_of(instance), L"SpawnPointTag");
	if (instance == nullptr || level.class_name != L"NameProperty" || spawn.class_name != L"StructProperty")
	{
		warn_once("no map change destination on the GameInstance");
		return std::nullopt;
	}
	// FGameplayTag is its TagName
	ue::FName level_name;
	ue::FName spawn_name;
	std::memcpy(&level_name, reinterpret_cast<const std::byte*>(instance) + level.offset, sizeof(level_name));
	std::memcpy(&spawn_name, reinterpret_cast<const std::byte*>(instance) + spawn.offset, sizeof(spawn_name));
	Destination destination{ core::text::to_utf8(ue::names::to_string(level_name)),
		core::text::to_utf8(ue::names::to_string(spawn_name)),
		bool_property(instance, L"IsLoadingMapFromLoadGame").value_or(false) };
	if (destination.level.empty() || destination.level == "None")
	{
		return std::nullopt;
	}
	return destination;
}

std::optional<Place> GameAdapter::place()
{
	UObject* instance = game_instance();
	UObject* character = instance != nullptr ? first_player(instance, L"GetPlayerCharacter") : nullptr;
	ue::Frame* transform = character != nullptr ? m_reflected.frame(character, L"GetTransform") : nullptr;
	if (transform == nullptr || !transform->invoke(character))
	{
		return std::nullopt;
	}
	const auto bytes = transform->get_raw(L"ReturnValue");
	if (!bytes || bytes->size() != transform_size)
	{
		return std::nullopt;
	}
	return place_of(bytes->first<transform_size>());
}

std::optional<bool> GameAdapter::riding()
{
	return bool_property(game_instance(), L"IsMountInUse");
}

LoadResult GameAdapter::load(
	std::span<const std::byte> gvas, const std::optional<Destination>& travel, const Kept& kept)
{
	UObject* manager = save_manager();
	if (manager == nullptr)
	{
		core::log::warn("game: cannot load: no save manager");
		return LoadResult::failed;
	}
	resume_game();
	UObject* object = ue::save_games::from_memory(gvas);
	if (object == nullptr || !is_a(object, save_base_class))
	{
		core::log::warn("game: the engine did not accept the host's save");
		return LoadResult::rejected;
	}
	const auto data = call_object(object, L"ConvertToSaveGameData", L"ReturnValue");
	if (!data || *data == nullptr)
	{
		core::log::warn("game: cannot convert the host's save: {}", data ? std::string("nothing") : data.error());
		return LoadResult::rejected;
	}

	// A travel goes where the host goes, to the same spawn point
	std::optional<ue::FName> spawn_point;
	if (travel)
	{
		const auto level = name_of(core::text::to_wide(travel->level));
		spawn_point = name_of(core::text::to_wide(travel->spawn_point));
		const ue::reflection::Property map = ue::reflection::find_property(struct_of(*data), L"MapToLoad");
		if (!level || !spawn_point || map.class_name != L"NameProperty")
		{
			core::log::warn("game: cannot point the load at {}", travel->level);
			return LoadResult::failed;
		}
		std::memcpy(reinterpret_cast<std::byte*>(*data) + map.offset, &*level, sizeof(ue::FName));
	}
	// The load spawns the character at LastTransform
	if (const std::optional<Place>& place = kept.place)
	{
		const ue::reflection::Property last = ue::reflection::find_property(struct_of(*data), L"LastTransform");
		if (last.class_name != L"StructProperty" || last.element_size != static_cast<std::int32_t>(transform_size))
		{
			core::log::warn("game: cannot keep this player's place: the save data has no LastTransform");
		}
		else
		{
			write_place(
				std::span<std::byte, transform_size>(reinterpret_cast<std::byte*>(*data) + last.offset, transform_size),
				*place);
		}
	}
	// The load gives the GameInstance the save's riding, which its map change then keeps or clears by the destination
	if (kept.riding)
	{
		set_bool_property(*data, L"IsMountInUse", *kept.riding);
	}

	// S_LoadGameRequest {FString SlotName; SaveGameData; LoadLatentAction; bool DebugMode}
	std::vector<std::byte> request(load_request_size, std::byte{ 0 });
	put<UObject*>(request, 0x10, *data);
	// S_LoadGameOverrideParameters {FGameplayTag SpawnPointTag; FTransform SpawnTransform; double TimePlayed}: no
	// spawn point, an identity transform, and a negative time that keeps the save's own
	std::vector<std::byte> overrides(load_overrides_size, std::byte{ 0 });
	put<double>(overrides, 0x10 + 0x18, 1.0); // Rotation.W
	put<double>(overrides, 0x10 + 0x40, 1.0); // Scale3D
	put<double>(overrides, 0x10 + 0x48, 1.0);
	put<double>(overrides, 0x10 + 0x50, 1.0);
	put<double>(overrides, 0x70, -1.0);
	if (spawn_point)
	{
		put<ue::FName>(overrides, 0x0, *spawn_point);
	}

	auto frame = frame_of(manager, L"RequestLoadGame");
	if (!frame)
	{
		core::log::warn("game: {}", frame.error());
		return LoadResult::failed;
	}
	frame->set_struct(L"LoadGameRequest", L"S_LoadGameRequest", request)
		.set_struct(L"LoadGameOverrideParameters", L"S_LoadGameOverrideParameters", overrides);
	// What the game's own slot load does (PrepareToLoadSaveGame): the map change ahead is a load. Otherwise it ends
	// in ResetDataOnChangeMapIfNeeded, which takes it for a walk to another level and clears TransientBattledEnemies.
	// A travel is a load only when the host's map change is one: then both reset the same way.
	set_bool_property(game_instance(), L"IsLoadingMapFromLoadGame", !travel || travel->load);
	if (const auto called = frame->invoke(manager); !called)
	{
		core::log::warn("game: {}", called.error());
		return LoadResult::failed;
	}
	return LoadResult::ok;
}

void GameAdapter::go_to_title()
{
	UObject* instance = game_instance();
	if (instance == nullptr)
	{
		return;
	}
	resume_game();
	if (const auto called = call(instance, L"GoBackToMainMenu"); !called)
	{
		core::log::warn("game: cannot go to the title screen: {}", called.error());
	}
}

bool GameAdapter::settled_at_title()
{
	UObject* controller = player_controller();
	return controller != nullptr && !is_a(controller, world_controller_class)
		   && !m_reflected.read_bool(save_manager(), L"SaveIsInProgress").value_or(false);
}

void GameAdapter::reload_slot_list()
{
	if (const auto called = call(save_manager(), L"LoadSavesContainer"); !called)
	{
		core::log::warn("game: cannot reload the save slots: {}", called.error());
	}
}

std::uint64_t GameAdapter::kept_out() noexcept
{
	return g_kept_out.load(std::memory_order_relaxed);
}

void GameAdapter::install_filter() noexcept
{
	ue::save_games::set_filter(&keep_out);
}

} // namespace e33::game
