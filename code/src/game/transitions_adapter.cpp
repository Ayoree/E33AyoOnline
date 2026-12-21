#include "transitions_adapter.hpp"

#include "ue_access.hpp"

#include <e33/ue/build_check.hpp>
#include <e33/ue/fname.hpp>
#include <e33/ue/frame.hpp>
#include <e33/ue/memory.hpp>
#include <e33/ue/objects.hpp>

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <format>
#include <span>
#include <utility>

namespace e33::game
{

namespace
{

using ue::UObject;

constexpr std::wstring_view custom_library
	= L"/Game/jRPGTemplate/Blueprints/Basics/FL_jRPG_CustomFunctionLibrary.FL_jRPG_CustomFunctionLibrary_C";
constexpr std::wstring_view game_flow_helpers
	= L"/Game/Gameplay/GameFlow/Library/BP_FL_GameFlowHelpers.BP_FL_GameFlowHelpers_C";
constexpr std::wstring_view main_quest_helper
	= L"/Game/Gameplay/Quests/Data/Main_GoldenPath/BP_FL_MainQuestHelper.BP_FL_MainQuestHelper_C";
constexpr std::wstring_view campfire_dialogue
	= L"/Game/Narrative/Camps/Dialogues/Props/BP_Dialogue_CampFire.BP_Dialogue_CampFire_C";
constexpr std::wstring_view sound_class = L"SoundBase";

// What the campfire's choice "Go to sleep." plays: its sound by the main path's act, and a black fade of type 1 with a
// 2.5 s fade in, held
constexpr std::wstring_view sleep_sound_folder = L"/Game/Audio/WAV/MUSIC/TitlesCards/";
constexpr std::array<std::wstring_view, 4> sleep_sounds{ L"Exp33_PoussieresDeSommeil_02_A",
	L"Exp33_PoussieresDeSommeil_02_B", L"Exp33_PoussieresDeSommeil_02_C", L"Exp33_PoussieresDeSommeil_02_D" };
constexpr std::uint8_t sleep_transition_type = 1;
constexpr double sleep_fade_in_s = 2.5;

std::wstring_view function_of(MapCall call)
{
	return call == MapCall::by_name ? L"ChangeMapByName" : L"ChangeMapByAssetName";
}

std::wstring_view level_parameter(MapCall call)
{
	return call == MapCall::by_name ? L"LevelDestination" : L"LevelAssetName";
}

bool is_name(const ue::reflection::Property& property)
{
	return ue::reflection::type_matches(property, ue::type_spec<ue::FName>());
}

// A gameplay tag is its TagName alone, so it reads and writes as an FName
bool is_tag(const ue::reflection::Property& property)
{
	if (property.class_name != L"StructProperty"
		|| property.element_size != static_cast<std::int32_t>(sizeof(ue::FName)))
	{
		return false;
	}
	const ue::reflection::Property name
		= ue::reflection::find_property(ue::reflection::struct_of(property), L"TagName");
	return is_name(name) && name.offset == 0;
}

std::string text_of(ue::FName name)
{
	return core::text::to_utf8(ue::names::to_string(name));
}

ue::FName name_at(const UObject* object, std::uint32_t offset)
{
	ue::FName name;
	std::memcpy(&name, reinterpret_cast<const std::byte*>(object) + offset, sizeof(name));
	return name;
}

void write_name(UObject* object, std::uint32_t offset, ue::FName name)
{
	std::memcpy(reinterpret_cast<std::byte*>(object) + offset, &name, sizeof(name));
}

} // namespace

TransitionsAdapter::TransitionsAdapter(GameAdapter& game, AvatarAdapter& avatars, const HostFlow& host)
	: m_game(game), m_avatars(avatars), m_host(host)
{}

std::optional<TransitionsAdapter::Asked> TransitionsAdapter::asked(const ue::Call& call, MapCall kind)
{
	const ue::FName* level = call.param<ue::FName>(level_parameter(kind));
	const ue::reflection::Property tag
		= ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(call.function()), L"SpawnPointTag");
	const void* tag_at = call.param_address(L"SpawnPointTag");
	if (level == nullptr || tag_at == nullptr || !is_tag(tag))
	{
		access::warn_once("transitions: a library map change's level or spawn point tag cannot be read");
		return std::nullopt;
	}
	ue::FName tag_name;
	std::memcpy(&tag_name, tag_at, sizeof(tag_name));
	return Asked{ text_of(*level), text_of(tag_name) };
}

std::uint64_t TransitionsAdapter::map()
{
	return m_avatars.map().value_or(0);
}

const TransitionsAdapter::Layout* TransitionsAdapter::layout(const UObject* instance)
{
	if (!m_layout && !m_layout_failed && instance != nullptr)
	{
		const ue::UStruct* klass = access::struct_of(instance);
		const ue::reflection::Property tag = ue::reflection::find_property(klass, L"ReturnSpawnPointTag");
		const ue::reflection::Property world_map = ue::reflection::find_property(klass, L"LastWorldMapTransform");
		const ue::reflection::Property after_camp
			= ue::reflection::find_property(klass, L"LevelDestinationNameAfterCamp");
		const ue::reflection::Property manor = ue::reflection::find_property(klass, L"PreviousManorDoorInfo");
		const ue::UStruct* door = ue::reflection::struct_of(manor);
		const ue::reflection::Property manor_level = ue::reflection::find_property_prefix(door, L"DoorLevelName");
		const ue::reflection::Property manor_tag = ue::reflection::find_property_prefix(door, L"SpawnPointTag");
		if (is_tag(tag) && world_map.class_name == L"StructProperty"
			&& world_map.element_size == static_cast<std::int32_t>(transform_size) && is_name(after_camp)
			&& is_name(manor_level) && is_tag(manor_tag))
		{
			m_layout = Layout{ tag.offset, world_map.offset, after_camp.offset, manor.offset + manor_level.offset,
				manor.offset + manor_tag.offset };
		}
		else
		{
			m_layout_failed = true;
			core::log::warn("transitions: the GameInstance's return points are not laid out as expected");
		}
	}
	return m_layout ? &*m_layout : nullptr;
}

std::optional<ReturnPoints> TransitionsAdapter::return_points()
{
	UObject* instance = m_game.game_instance();
	const Layout* at = layout(instance);
	if (at == nullptr)
	{
		return std::nullopt;
	}
	ReturnPoints points;
	points.tag = text_of(name_at(instance, at->tag));
	points.world_map = place_of(std::span<const std::byte, transform_size>(
		reinterpret_cast<const std::byte*>(instance) + at->world_map, transform_size));
	points.after_camp = text_of(name_at(instance, at->after_camp));
	points.manor_level = text_of(name_at(instance, at->manor_level));
	points.manor_tag = text_of(name_at(instance, at->manor_tag));
	return points;
}

TransitionWait TransitionsAdapter::wait()
{
	m_busy = m_game.busy();
	if (m_busy != Busy::none && m_busy != Busy::not_on_ground)
	{
		return TransitionWait::busy;
	}
	if (m_game.game_paused())
	{
		return TransitionWait::paused;
	}
	if (m_game.gameplay_paused())
	{
		return TransitionWait::gameplay_paused;
	}
	return m_host.settled() ? TransitionWait::none : TransitionWait::flow;
}

bool TransitionsAdapter::in_game(net::PlayerId player)
{
	return std::ranges::any_of(m_host.view().players,
		[&](const HostFlow::Player& entry)
		{
			return entry.id == player && in_host_game(entry.state);
		});
}

bool TransitionsAdapter::traveling()
{
	return m_host.traveling();
}

bool TransitionsAdapter::set_return_points(const ReturnPoints& points)
{
	UObject* instance = m_game.game_instance();
	const Layout* at = layout(instance);
	const auto tag = m_reflected.name(core::text::to_wide(points.tag));
	const auto after_camp = m_reflected.name(core::text::to_wide(points.after_camp));
	const auto manor_level = m_reflected.name(core::text::to_wide(points.manor_level));
	const auto manor_tag = m_reflected.name(core::text::to_wide(points.manor_tag));
	if (at == nullptr || !tag || !after_camp || !manor_level || !manor_tag)
	{
		return false;
	}
	write_name(instance, at->tag, *tag);
	write_place(
		std::span<std::byte, transform_size>(reinterpret_cast<std::byte*>(instance) + at->world_map, transform_size),
		points.world_map);
	write_name(instance, at->after_camp, *after_camp);
	write_name(instance, at->manor_level, *manor_level);
	write_name(instance, at->manor_tag, *manor_tag);
	return true;
}

void TransitionsAdapter::change_map(MapCall call, std::string_view level, std::string_view tag)
{
	UObject* instance = m_game.game_instance();
	ue::Frame* frame = m_reflected.static_frame(custom_library, function_of(call));
	const auto level_name = m_reflected.name(core::text::to_wide(level));
	const auto tag_name = m_reflected.name(core::text::to_wide(tag));
	if (instance == nullptr || frame == nullptr || !level_name || !tag_name)
	{
		core::log::warn("transitions: cannot call the map change to {}", level);
		return;
	}
	frame->set<ue::FName>(level_parameter(call), *level_name)
		.set_struct(L"SpawnPointTag", L"GameplayTag", std::as_bytes(std::span(&*tag_name, 1)))
		.set<UObject*>(L"__WorldContext", instance);
	if (const auto called = frame->invoke_static(); !called)
	{
		core::log::warn("transitions: the map change to {} failed: {}", level, called.error());
	}
}

std::optional<TransitionsAdapter::HoldFlag> TransitionsAdapter::hold_flag(const UObject* system)
{
	if (!m_hold_flag && !m_hold_flag_failed)
	{
		const ue::reflection::Property state
			= ue::reflection::find_property(access::struct_of(system), L"TransitionState");
		const ue::reflection::Property hold
			= ue::reflection::find_property_prefix(ue::reflection::struct_of(state), L"IsHoldManually_");
		if (state.class_name == L"StructProperty" && hold.class_name == L"BoolProperty")
		{
			m_hold_flag = HoldFlag{ state.offset + hold.offset, hold.bool_mask };
		}
		else
		{
			m_hold_flag_failed = true;
			core::log::warn("transitions: the game flow transition's hold is not laid out as expected");
		}
	}
	return m_hold_flag;
}

bool TransitionsAdapter::is_sleep(const ue::Call& call)
{
	const auto caller = call.caller();
	return caller && caller->object != nullptr && access::is_a(caller->object, campfire_dialogue);
}

UObject* TransitionsAdapter::transition_system()
{
	// The transition system is a component of this world's game mode, so a load leaves nothing held
	UObject* instance = m_game.game_instance();
	ue::Frame* get = m_reflected.static_frame(game_flow_helpers, L"GetGameFlowTransitionSystem");
	if (instance == nullptr || get == nullptr)
	{
		access::warn_once("transitions: the game flow transition cannot be reached");
		return nullptr;
	}
	get->set<UObject*>(L"__WorldContext", instance);
	if (const auto called = get->invoke_static(); !called)
	{
		access::warn_once("transitions: the game flow transition system cannot be found");
		return nullptr;
	}
	return get->get<UObject*>(L"GameFlowTransitionSystem").value_or(nullptr);
}

bool TransitionsAdapter::held(const UObject* system)
{
	const auto flag = hold_flag(system);
	return flag && (reinterpret_cast<const std::uint8_t*>(system)[flag->offset] & flag->mask) != 0;
}

bool TransitionsAdapter::holding()
{
	const UObject* system = transition_system();
	return system != nullptr && held(system);
}

const std::vector<std::byte>* TransitionsAdapter::sleep_request()
{
	if (!m_sleep_request && !m_sleep_request_failed)
	{
		const ue::UClass* helpers = ue::reflection::find_class(game_flow_helpers);
		const UObject* function
			= helpers != nullptr ? ue::reflection::find_function(helpers, L"RequestGameFlowTransition") : nullptr;
		const ue::reflection::Property request
			= function != nullptr
				  ? ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(function), L"TransitionRequest")
				  : ue::reflection::Property{};
		const ue::UStruct* layout
			= request.class_name == L"StructProperty" ? ue::reflection::struct_of(request) : nullptr;
		const ue::reflection::Property type = layout != nullptr
												  ? ue::reflection::find_property_prefix(layout, L"TransitionType_")
												  : ue::reflection::Property{};
		const ue::reflection::Property fade_in = layout != nullptr
													 ? ue::reflection::find_property_prefix(layout, L"FadeInDuration_")
													 : ue::reflection::Property{};
		if (layout != nullptr && type.element_size == 1 && fade_in.class_name == L"DoubleProperty"
			&& request.element_size > 0 && type.offset < static_cast<std::uint32_t>(request.element_size)
			&& fade_in.offset + sizeof(double) <= static_cast<std::uint32_t>(request.element_size))
		{
			std::vector<std::byte> bytes(static_cast<std::size_t>(request.element_size));
			bytes[type.offset] = static_cast<std::byte>(sleep_transition_type);
			std::memcpy(bytes.data() + fade_in.offset, &sleep_fade_in_s, sizeof(sleep_fade_in_s));
			m_sleep_request = std::move(bytes);
		}
		else
		{
			m_sleep_request_failed = true;
			core::log::warn("transitions: the game flow transition's request is not laid out as expected");
		}
	}
	return m_sleep_request ? &*m_sleep_request : nullptr;
}

void TransitionsAdapter::play_sleep_sound()
{
	UObject* instance = m_game.game_instance();
	ue::Frame* status = m_reflected.static_frame(main_quest_helper, L"GetCurrentMainPathStatus");
	if (status == nullptr || !status->set<UObject*>(L"__WorldContext", instance).invoke_static())
	{
		access::warn_once("transitions: the main path's act cannot be read for the sleep's sound");
		return;
	}
	const std::uint8_t act = status->get<std::uint8_t>(L"CurrentAct").value_or(0xFF);
	if (act >= sleep_sounds.size())
	{
		// The campfire's own choice plays none past the fourth act
		return;
	}
	const std::wstring path = std::format(L"{}{}.{}", sleep_sound_folder, sleep_sounds[act], sleep_sounds[act]);
	UObject* sound = ue::objects::find_object(path);
	if (sound == nullptr)
	{
		const auto loaded = ue::build_check::load_blocking(
			std::wstring(sleep_sound_folder) + std::wstring(sleep_sounds[act]), sleep_sounds[act], false);
		if (!loaded)
		{
			core::log::warn("transitions: the sleep's sound could not be loaded: {}", loaded.error());
			return;
		}
		sound = *loaded;
	}
	ue::Frame* spawn = access::is_a(sound, sound_class)
						   ? m_reflected.static_frame(access::gameplay_statics, L"SpawnSound2D")
						   : nullptr;
	if (spawn == nullptr)
	{
		access::warn_once("transitions: the sleep's sound cannot be played");
		return;
	}
	// As the campfire plays it: on through the travel's load
	spawn->set<UObject*>(L"WorldContextObject", instance)
		.set<UObject*>(L"Sound", sound)
		.set<float>(L"VolumeMultiplier", 1.0f)
		.set<float>(L"PitchMultiplier", 1.0f)
		.set<float>(L"StartTime", 0.0f)
		.set<UObject*>(L"ConcurrencySettings", nullptr)
		.set<bool>(L"bPersistAcrossLevelTransition", true)
		.set<bool>(L"bAutoDestroy", true);
	if (const auto called = spawn->invoke_static(); !called)
	{
		access::warn_once("transitions: the sleep's sound: " + called.error());
	}
}

bool TransitionsAdapter::show_sleep()
{
	// A player in a battle, a dialogue, a menu or a cutscene, or in a fade of its own, is not faded
	const Busy busy = m_game.busy();
	if ((busy != Busy::none && busy != Busy::not_on_ground) || m_game.game_paused())
	{
		return false;
	}
	UObject* instance = m_game.game_instance();
	UObject* system = transition_system();
	const std::vector<std::byte>* request_bytes = sleep_request();
	ue::Frame* request = m_reflected.static_frame(game_flow_helpers, L"RequestGameFlowTransition");
	ue::Frame* hold = m_reflected.static_frame(game_flow_helpers, L"HoldGameFlowTransition");
	if (system == nullptr || request_bytes == nullptr || request == nullptr || hold == nullptr)
	{
		access::warn_once("transitions: another player's sleep cannot be shown");
		return false;
	}
	// The system starts no request while one is under way, and a hold would take that one
	if (m_reflected.call_bool(system, L"IsTransitionStateValid", L"ReturnValue").value_or(true))
	{
		return false;
	}
	play_sleep_sound();
	request->set_struct(L"TransitionRequest", L"S_GameFlowTransitionRequest", *request_bytes)
		.set<UObject*>(L"__WorldContext", instance);
	if (const auto called = request->invoke_static(); !called)
	{
		core::log::warn("transitions: another player's sleep's fade could not start: {}", called.error());
		return false;
	}
	hold->set<UObject*>(L"__WorldContext", instance);
	if (const auto called = hold->invoke_static(); !called)
	{
		core::log::warn("transitions: another player's sleep's fade could not be held: {}", called.error());
		return false;
	}
	return true;
}

void TransitionsAdapter::let_go()
{
	UObject* instance = m_game.game_instance();
	UObject* system = transition_system();
	if (system == nullptr || !held(system))
	{
		return;
	}
	ue::Frame* release = m_reflected.static_frame(game_flow_helpers, L"ReleaseGameFlowTransition");
	if (release == nullptr)
	{
		access::warn_once("transitions: the game flow transition cannot be let go");
		return;
	}
	// -1: no override of the transition's own fade out, as the GameInstance's ChangeMap releases it
	release->set<double>(L"OverrideFadeOutTransition", -1.0).set<UObject*>(L"__WorldContext", instance);
	if (const auto called = release->invoke_static(); !called)
	{
		core::log::warn("transitions: the held game flow transition could not be let go: {}", called.error());
		return;
	}
	core::log::info("transitions: no travel follows this map change; its held game flow transition is let go");
}

} // namespace e33::game
