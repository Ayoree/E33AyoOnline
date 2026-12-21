#include "synthetic_ue.hpp"

#include <e33/ue/fname.hpp>
#include <e33/ue/frame.hpp>
#include <e33/ue/layout.hpp>
#include <e33/ue/maps.hpp>
#include <e33/ue/memory.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>
#include <e33/ue/values.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace e33;
using e33::tests::SyntheticUe;

namespace
{

namespace script_map = ue::layout::script_map;

template<typename T> T read(const void* base, std::size_t offset)
{
	T value;
	std::memcpy(&value, static_cast<const std::byte*>(base) + offset, sizeof(T));
	return value;
}

template<typename T> void write(void* base, std::size_t offset, const T& value)
{
	std::memcpy(static_cast<std::byte*>(base) + offset, &value, sizeof(T));
}

template<typename T> std::span<const std::byte> bytes(const T& value)
{
	return std::as_bytes(std::span(&value, 1));
}

namespace soft = ue::layout::soft_object_ptr;

// The engine copies a pair by its properties: a soft reference's sub path becomes a string of the map's own
bool is_soft(const std::byte* field)
{
	const auto* klass = read<const std::byte*>(field, ue::layout::ffield::class_private);
	return ue::names::equal(read<ue::FName>(klass, ue::layout::ffield_class::name), L"SoftObjectProperty");
}

void copy_owned(const std::byte* field, std::byte* value)
{
	if (!is_soft(field))
	{
		return;
	}
	const auto header = read<ue::ArrayHeader>(value, soft::sub_path);
	if (header.data == nullptr)
	{
		return;
	}
	const std::size_t size = static_cast<std::size_t>(header.num) * sizeof(wchar_t);
	void* copy = ue::memory::alloc(size);
	std::memcpy(copy, header.data, size);
	write(value, soft::sub_path, ue::ArrayHeader{ copy, header.num, header.num });
}

void destroy_owned(const std::byte* field, std::byte* value)
{
	if (is_soft(field))
	{
		ue::memory::free(read<void*>(value, soft::sub_path));
	}
}

// The engine's GenericMap_Add as the codec meets it: a key already there takes the new value; a new pair goes into
// slots on the engine heap grown by one, its allocation bit inline up to 128 slots and in a buffer of its own past
// them, and the hash is a buffer of its own from the second pair on
void __fastcall engine_add(const void* map_pointer, const void* property, const void* key, const void* value)
{
	auto* map = static_cast<std::byte*>(const_cast<void*>(map_pointer));
	const auto* key_field = read<const std::byte*>(property, ue::layout::fmap_property::key);
	const auto* value_field = read<const std::byte*>(property, ue::layout::fmap_property::value);
	const auto key_size = static_cast<std::size_t>(read<std::int32_t>(key_field, ue::layout::fproperty::element_size));
	const auto value_size
		= static_cast<std::size_t>(read<std::int32_t>(value_field, ue::layout::fproperty::element_size));
	const auto value_offset
		= static_cast<std::size_t>(read<std::int32_t>(property, ue::layout::fmap_property::value_offset));
	const auto stride = static_cast<std::size_t>(read<std::int32_t>(property, ue::layout::fmap_property::element_size));
	auto* slots = read<std::byte*>(map, script_map::data);
	const auto count = read<std::int32_t>(map, script_map::data_num);
	const auto used = static_cast<std::size_t>(count);
	for (std::size_t i = 0; i < used; ++i)
	{
		std::byte* slot = slots + i * stride;
		if (std::memcmp(slot, key, key_size) == 0)
		{
			destroy_owned(value_field, slot + value_offset);
			std::memcpy(slot + value_offset, value, value_size);
			copy_owned(value_field, slot + value_offset);
			return;
		}
	}
	auto* grown = static_cast<std::byte*>(ue::memory::alloc((used + 1) * stride));
	std::memset(grown, 0, (used + 1) * stride);
	if (used > 0)
	{
		std::memcpy(grown, slots, used * stride);
	}
	ue::memory::free(slots);
	std::memcpy(grown + used * stride, key, key_size);
	std::memcpy(grown + used * stride + value_offset, value, value_size);
	copy_owned(key_field, grown + used * stride);
	copy_owned(value_field, grown + used * stride + value_offset);
	write(map, script_map::data, grown);
	write(map, script_map::data_num, count + 1);
	write(map, script_map::num_bits, count + 1);
	auto* bits = read<std::byte*>(map, script_map::bits_secondary);
	if (count + 1 > 128 && bits == nullptr)
	{
		constexpr std::size_t words = ue::values::max_elements / 8;
		bits = static_cast<std::byte*>(ue::memory::alloc(words));
		std::memset(bits, 0, words);
		std::memcpy(bits, map + script_map::bits_inline, 16);
		write(map, script_map::bits_secondary, bits);
	}
	std::byte* bit_words = bits != nullptr ? bits : map + script_map::bits_inline;
	const std::size_t word = used / 32 * 4;
	write(bit_words, word, read<std::uint32_t>(bit_words, word) | (1u << (used % 32)));
	if (count + 1 >= 2)
	{
		ue::memory::free(read<void*>(map, script_map::hash_secondary));
		write(map, script_map::hash_secondary, ue::memory::alloc((used + 1) * 4));
	}
}

// The engine heap and map code for one test case, counting what is still allocated
struct Engine
{
	static inline int live = 0;
	static void* __fastcall allocate(std::size_t size, std::uint32_t)
	{
		++live;
		return std::malloc(size);
	}
	static void __fastcall release(void* pointer)
	{
		--live;
		std::free(pointer);
	}
	Engine()
	{
		live = 0;
		ue::memory::init(reinterpret_cast<void*>(&allocate), reinterpret_cast<void*>(&release));
		ue::maps::detail::set_add(&engine_add);
	}
	~Engine()
	{
		ue::maps::detail::set_add(nullptr);
		ue::memory::init(nullptr, nullptr);
	}
	Engine(const Engine&) = delete;
	Engine& operator=(const Engine&) = delete;
};

struct World
{
	SyntheticUe ue;
	ue::UObject* package = nullptr;
	ue::UClass* klass = nullptr;
	ue::UObject* function = nullptr;

	World()
	{
		e33::ue::names::init(ue.pool());
		e33::ue::objects::init(ue.array());
		package = ue.package(L"/Game/Test");
		klass = ue.make_class(L"AC_jRPG_CharactersManager_C", package);
	}

	ue::UObject* structure(std::wstring_view name)
	{
		return reinterpret_cast<ue::UObject*>(ue.make_class(name, package));
	}

	// The top-level properties are the parameters of one function: a call's frame holds them
	void parameters(std::uint16_t size)
	{
		function = ue.make_function(klass, L"AddNewCharacterToCollection", 0, size);
	}

	[[nodiscard]] ue::reflection::Property parameter(std::wstring_view name) const
	{
		return ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(function), name);
	}

	// Conv_StringToName as FName parses its text: a trailing "_<number>" with no leading zero is the instance number,
	// one more than it reads ("Lune_2" is Lune, number 3)
	std::optional<ue::FName> name_of(std::wstring_view text)
	{
		const std::size_t underscore = text.rfind(L'_');
		if (underscore != std::wstring_view::npos && underscore + 1 < text.size() && text[underscore + 1] != L'0'
			&& std::ranges::all_of(text.substr(underscore + 1),
				[](wchar_t c)
				{
					return c >= L'0' && c <= L'9';
				}))
		{
			return ue.name(text.substr(0, underscore), std::stoi(std::wstring(text.substr(underscore + 1))) + 1);
		}
		return ue.name(text);
	}

	[[nodiscard]] ue::values::NameOf names()
	{
		return [this](std::wstring_view text)
		{
			return name_of(text);
		};
	}
};

ue::reflection::Property member(const ue::UObject* structure, std::wstring_view name)
{
	return ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(structure), name);
}

// An array of names on the engine heap, as the game keeps one
void put_names(void* container, const ue::reflection::Property& array, std::span<const ue::FName> names)
{
	auto* data = static_cast<ue::FName*>(ue::memory::alloc(names.size() * sizeof(ue::FName)));
	std::ranges::copy(names, data);
	const auto count = static_cast<std::int32_t>(names.size());
	write(container, array.offset, ue::ArrayHeader{ data, count, count });
}

std::vector<ue::FName> names_in(const void* container, const ue::reflection::Property& array)
{
	const auto header = read<ue::ArrayHeader>(container, array.offset);
	const auto* data = static_cast<const ue::FName*>(header.data);
	return { data, data + header.num };
}

ue::maps::Map map_of(const ue::reflection::Property& property)
{
	auto map = ue::maps::Map::declared(property);
	REQUIRE(map);
	return *map;
}

// A soft reference as the engine keeps one, its sub path a string on the engine heap
void put_soft(void* at, ue::FName package, ue::FName asset, std::wstring_view sub_path = {})
{
	write(at, soft::package, package);
	write(at, soft::asset, asset);
	write(at, soft::sub_path, ue::String(sub_path).release());
}

[[nodiscard]] const void* sub_path_data(const void* at)
{
	return read<ue::ArrayHeader>(at, soft::sub_path).data;
}

// A text as the codec writes one: its length, then its bytes
std::vector<std::byte> text_bytes(std::string_view text)
{
	std::vector<std::byte> out(4 + text.size());
	write(out.data(), 0, static_cast<std::uint32_t>(text.size()));
	std::memcpy(out.data() + 4, text.data(), text.size());
	return out;
}

// Match the S_TriggerCinematicVariables layout but omit GUID suffixes from field names.
struct Cinematic
{
	ue::UClass* sound_base = nullptr;
	ue::UClass* ambience_asset = nullptr;
	ue::UObject* variables = nullptr;
	ue::UObject* settings = nullptr;
	ue::UObject* post = nullptr;
	ue::UObject* trigger = nullptr;
	ue::UObject* music = nullptr;
	ue::UObject* ambience = nullptr;
	ue::UObject* texture = nullptr;
	ue::UObject* action = nullptr;
	ue::reflection::Property property;

	explicit Cinematic(World& world)
	{
		auto& ue = world.ue;
		ue::UClass* media_source = ue.make_class(L"MediaSource", world.package);
		ue::UClass* media_player = ue.make_class(L"MediaPlayer", world.package);
		ue::UClass* image = ue.make_class(L"Image", world.package);
		sound_base = ue.make_class(L"SoundBase", world.package);
		ambience_asset = ue.make_class(L"BP_DataAsset_Ambience_C", world.package);
		ue::UClass* game_action = ue.make_class(L"GameAction", world.package);
		const auto object = [](ue::UClass* klass)
		{
			return reinterpret_cast<ue::UObject*>(klass);
		};

		ue::UObject* loop = world.structure(L"MovieSceneSequenceLoopCount");
		ue.add_property(loop, L"Value", L"IntProperty", 0, 4);
		ue::UObject* tick = world.structure(L"MovieSceneSequenceTickInterval");
		ue.add_property(tick, L"TickIntervalSeconds", L"FloatProperty", 0, 4);
		ue.add_property(tick, L"EvaluationBudgetMicroseconds", L"FloatProperty", 4, 4);
		ue.add_property(tick, L"bTickWhenPaused", L"BoolProperty", 8, 1, 0, 0xFF);
		ue.add_property(tick, L"bAllowRounding", L"BoolProperty", 9, 1, 0, 0xFF);
		settings = world.structure(L"MovieSceneSequencePlaybackSettings");
		ue.add_property(settings, L"bAutoPlay", L"BoolProperty", 0, 1, 0, 0x01);
		ue.add_property(settings, L"LoopCount", L"StructProperty", 4, 4, 0, 0, loop);
		ue.add_property(settings, L"TickInterval", L"StructProperty", 8, 0xC, 0, 0, tick);
		ue.add_property(settings, L"PlayRate", L"FloatProperty", 0x14, 4);
		ue.add_property(settings, L"StartTime", L"FloatProperty", 0x18, 4);
		ue.add_property(settings, L"bRandomStartTime", L"BoolProperty", 0x1C, 1, 0, 0x01);
		ue.add_property(settings, L"bDisableMovementInput", L"BoolProperty", 0x1C, 1, 0, 0x02);
		ue.add_property(settings, L"bDisableLookAtInput", L"BoolProperty", 0x1C, 1, 0, 0x04);
		ue.add_property(settings, L"bHidePlayer", L"BoolProperty", 0x1C, 1, 0, 0x08);
		ue.add_property(settings, L"bHideHud", L"BoolProperty", 0x1C, 1, 0, 0x10);
		ue.add_property(settings, L"bDisableCameraCuts", L"BoolProperty", 0x1C, 1, 0, 0x20);
		ue.add_property(settings, L"FinishCompletionStateOverride", L"EnumProperty", 0x20, 1);
		ue.add_property(settings, L"bPauseAtEnd", L"BoolProperty", 0x24, 1, 0, 0x01);
		ue.add_property(settings, L"bInheritTickIntervalFromOwner", L"BoolProperty", 0x24, 1, 0, 0x02);
		ue.add_property(settings, L"bDynamicWeighting", L"BoolProperty", 0x24, 1, 0, 0x04);
		ue::UObject* sound = world.structure(L"FSoundEvent");
		ue.add_property(sound, L"SoundBase", L"ObjectProperty", 0, 8, 0, 0, object(sound_base));
		ue::UObject* ambience_parameters = world.structure(L"S_RangedAmbienceParameters");
		ue.add_property(ambience_parameters, L"AmbienceAtStart", L"ObjectProperty", 0, 8, 0, 0, object(ambience_asset));
		ue.add_property(ambience_parameters, L"AmbienceAtEnd", L"ObjectProperty", 8, 8, 0, 0, object(ambience_asset));
		ue::UObject* pre = world.structure(L"S_PreCinematicParameters");
		ue.add_property(pre, L"UseCameraBlendBeforeCine", L"BoolProperty", 0, 1, 0, 0xFF);
		ue::UObject* look = world.structure(L"S_CharacterCustomizationItemData");
		ue.add_property(look, L"CharacterSkin", L"NameProperty", 0, 8);
		ue.add_property(look, L"CharacterFace", L"NameProperty", 8, 8);
		ue::UObject* flow = world.structure(L"S_GameFlowTransitionRequest");
		ue.add_property(flow, L"TransitionType", L"ByteProperty", 0, 1);
		ue.add_property(flow, L"FadeInDuration", L"DoubleProperty", 8, 8);
		ue::UObject* wrapper = world.structure(L"GameAction_Wrapper");
		ue.add_property(wrapper, L"GameActionReference", L"ObjectProperty", 0, 8, 0, 0, object(game_action));
		ue.add_property(wrapper, L"GameActionInline", L"ObjectProperty", 8, 8, 0, 0, object(game_action));
		post = world.structure(L"S_PostCinematicParameters");
		ue.add_property(post, L"BPCineExitPoint", L"SoftObjectProperty", 0, 0x28);
		ue.add_property(post, L"OverriddenCharacterForTransition", L"NameProperty", 0x28, 8);
		ue.add_property(post, L"CharacterCustomizationForTransition", L"StructProperty", 0x30, 0x10, 0, 0, look);
		ue.add_property(post, L"GameFlowTransitionRequest", L"StructProperty", 0x40, 0x10, 0, 0, flow);
		ue.add_property(post, L"GameActionToExecute", L"StructProperty", 0x50, 0x10, 0, 0, wrapper);

		variables = world.structure(L"S_TriggerCinematicVariables");
		ue.add_property(variables, L"Cinematic_LevelSequence_SequenceToPlay", L"SoftObjectProperty", 0, 0x28);
		ue.add_property(variables, L"Cinematic_LevelSequence_ID", L"NameProperty", 0x28, 8);
		ue.add_property(
			variables, L"Cinematic_LevelSequence_PlayerSettings", L"StructProperty", 0x30, 0x28, 0, 0, settings);
		ue.add_property(variables, L"Cinematic_DisableEnableInput", L"BoolProperty", 0x58, 1, 0, 0xFF);
		ue.add_property(variables, L"Cinematic_IsMediaPlayerCinematic", L"BoolProperty", 0x59, 1, 0, 0xFF);
		ue.add_property(variables, L"CanBePaused", L"BoolProperty", 0x5A, 1, 0, 0xFF);
		ue.add_property(variables, L"CanPhotoModeBeOpened", L"BoolProperty", 0x5B, 1, 0, 0xFF);
		ue.add_property(variables, L"ApplyFrameRateLimit", L"BoolProperty", 0x5C, 1, 0, 0xFF);
		ue.add_property(
			variables, L"Cinematic_Media_MediaSource", L"ObjectProperty", 0x60, 8, 0, 0, object(media_source));
		ue.add_property(
			variables, L"Cinematic_Media_MediaVideo", L"ObjectProperty", 0x68, 8, 0, 0, object(media_player));
		ue.add_property(variables, L"Cinematic_Media_MediaTexture", L"ObjectProperty", 0x70, 8, 0, 0, object(image));
		ue.add_property(variables, L"PostCinematic_DelayPostCinematicBeforeGameAction", L"DoubleProperty", 0x78, 8);
		ue.add_property(variables, L"PostCinematic_MusicToPlay", L"StructProperty", 0x80, 8, 0, 0, sound);
		ue.add_property(variables, L"AmbienceParameters", L"StructProperty", 0x88, 0x10, 0, 0, ambience_parameters);
		ue.add_map_property(variables, L"SpawnableActors", 0x98, ue.make_property(L"NameProperty", 0, 8),
			ue.make_property(L"SoftObjectProperty", 8, 0x28), 8, 0x38);
		ue.add_property(variables, L"StopExplorationSoundOnStart", L"BoolProperty", 0xE8, 1, 0, 0xFF);
		ue.add_property(variables, L"RestoreExplorationSoundOnEnd", L"BoolProperty", 0xE9, 1, 0, 0xFF);
		ue.add_property(variables, L"AllowRepeat", L"BoolProperty", 0xEA, 1, 0, 0xFF);
		ue.add_property(variables, L"PreCinematicParameters", L"StructProperty", 0xEB, 1, 0, 0, pre);
		ue.add_property(variables, L"PostCinematicParameters", L"StructProperty", 0xF0, 0x60, 0, 0, post);

		// void TriggerCinematic(const S_TriggerCinematicVariables& TriggerCinematicVariableStruct,
		// USF_BlueprintLatentAction* LatentAction)
		ue::UClass* system = ue.make_class(L"BP_CinematicSystem_C", world.package);
		trigger = ue.make_function(system, L"TriggerCinematic", 0, 0x158);
		ue.add_property(trigger, L"TriggerCinematicVariableStruct", L"StructProperty", 0, 0x150, ue::layout::cpf_parm,
			0, variables);
		ue.add_property(trigger, L"LatentAction", L"ObjectProperty", 0x150, 8, ue::layout::cpf_parm);
		property = ue::reflection::find_property(
			reinterpret_cast<const ue::UStruct*>(trigger), L"TriggerCinematicVariableStruct");

		music = ue.instance(sound_base, L"MUS_Prologue", ue.package(L"/Game/Audio/Music/MUS_Prologue"));
		ambience = ue.instance(ambience_asset, L"DA_Ambience_Lumiere", ue.package(L"/Game/Audio/DA_Ambience_Lumiere"));
		// Instanced objects: each one's outer is the object that holds it, not a package
		texture = ue.instance(image, L"Image_0", music);
		action = ue.instance(game_action, L"GameAction_Inline_0", music);
	}

	[[nodiscard]] ue::reflection::Property at(std::wstring_view name) const
	{
		return member(variables, name);
	}

	// A cinematic of the Lumiere prologue with two of the level's actors and a spawned one, and an exit point
	void fill(World& world, std::byte* value) const
	{
		auto& ue = world.ue;
		put_soft(value, world.name_of(L"/Game/Cinematics/Act00/CS_Prologue_Gommage_2").value(),
			world.name_of(L"CS_Prologue_Gommage_2").value());
		write(value, 0x28, ue.name(L"CIN_Prologue_Gommage"));
		write(value, 0x30 + 0x14, 1.0f);
		write(value, 0x30 + 0x1C, std::uint8_t{ 0x08 | 0x20 });
		write(value, 0x30 + 0x20, std::uint8_t{ 2 });
		write(value, 0x58, std::uint8_t{ 1 });
		write(value, 0x5A, std::uint8_t{ 1 });
		write(value, 0x70, texture);
		write(value, 0x78, 0.5);
		write(value, 0x80, music);
		write(value, 0x88, ambience);
		const auto actors = map_of(at(L"SpawnableActors"));
		const auto actor =
			[&](std::wstring_view name, std::wstring_view package, std::wstring_view asset, std::wstring_view sub_path)
		{
			std::array<std::byte, 0x28> soft_value{};
			put_soft(soft_value.data(), ue.name(package), ue.name(asset), sub_path);
			REQUIRE(actors.add(value, ue.name(name), soft_value.data()));
			ue::memory::free(read<void*>(soft_value.data(), soft::sub_path));
		};
		actor(L"Gustave", L"/Game/Levels/Lumiere/Lumiere_Main", L"Lumiere_Main",
			L"PersistentLevel.BP_Cine_Gustave_C_UAID_00155D0A8F3B1A6301_1201");
		actor(L"Lune", L"/Game/Levels/Lumiere/Lumiere_Main", L"Lumiere_Main",
			L"PersistentLevel.BP_Cine_Lune_C_UAID_00155D0A8F3B1A6301_1202");
		actor(L"Esquie", L"/Game/Characters/Esquie/BP_Esquie_Cine", L"BP_Esquie_Cine_C", {});
		write(value, 0xEB, std::uint8_t{ 1 });
		put_soft(value + 0xF0, ue.name(L"/Game/Levels/Lumiere/Lumiere_Main"), ue.name(L"Lumiere_Main"),
			L"PersistentLevel.BP_Cine_ExitPoint_C_UAID_00155D0A8F3B1A6301_1203");
		write(value, 0xF0 + 0x28, ue.name(L"Maelle"));
		write(value, 0xF0 + 0x30, ue.name(L"Skin_Maelle_Default"));
		write(value, 0xF0 + 0x40, std::uint8_t{ 1 });
		write(value, 0xF0 + 0x48, 0.75);
		write(value, 0xF0 + 0x58, action);
	}
};

// Reproduce the field offsets and three nested structs of S_jRPG_CharacterSaveState.
struct State
{
	ue::UObject* progression = nullptr;
	ue::UObject* slot = nullptr;
	ue::UObject* look = nullptr;
	ue::UObject* state = nullptr;
	ue::reflection::Property property;

	explicit State(World& world)
	{
		auto& ue = world.ue;
		progression = world.structure(L"FPassiveEffectProgression");
		ue.add_property(progression, L"PassiveEffectName", L"NameProperty", 0, 8);
		ue.add_property(progression, L"IsLearnt", L"BoolProperty", 8, 1, 0, 0xFF);
		ue.add_property(progression, L"LearntSteps", L"IntProperty", 0xC, 4);
		slot = world.structure(L"FEquipmentSlot");
		ue.add_property(slot, L"ItemType", L"ByteProperty", 0, 1);
		ue.add_property(slot, L"SlotIndex", L"IntProperty", 4, 4);
		look = world.structure(L"S_CharacterCustomizationItemData");
		ue.add_property(look, L"CharacterSkin", L"NameProperty", 0, 8);
		ue.add_property(look, L"CharacterFace", L"NameProperty", 8, 8);

		state = world.structure(L"S_jRPG_CharacterSaveState");
		ue.add_property(state, L"CharacterHardcodedName", L"NameProperty", 0, 8);
		ue.add_property(state, L"CurrentLevel", L"IntProperty", 8, 4);
		ue.add_property(state, L"CurrentExperience", L"IntProperty", 0xC, 4);
		ue.add_property(state, L"AvailableActionPoints", L"IntProperty", 0x10, 4);
		ue.add_property(state, L"CurrentHP", L"DoubleProperty", 0x18, 8);
		ue.add_property(state, L"CurrentMP", L"DoubleProperty", 0x20, 8);
		ue.add_map_property(state, L"CharacterActions", 0x28, ue.make_property(L"NameProperty", 0, 8),
			ue.make_property(L"IntProperty", 8, 4), 8, 0x14);
		ue.add_array_property(state, L"CharacterActionsOrder", 0x78, ue.make_property(L"NameProperty", 0, 8));
		ue.add_map_property(state, L"PassiveEffectProgressions", 0x88, ue.make_property(L"NameProperty", 0, 8),
			ue.make_property(L"StructProperty", 8, 0x10, progression), 8, 0x20);
		ue.add_array_property(state, L"EquippedPassiveEffects", 0xD8, ue.make_property(L"NameProperty", 0, 8));
		ue.add_map_property(state, L"EquippedItemsPerSlot", 0xE8, ue.make_property(L"StructProperty", 0, 8, slot),
			ue.make_property(L"NameProperty", 8, 8), 8, 0x18);
		ue.add_map_property(state, L"AssignedAttributePoints", 0x138, ue.make_property(L"EnumProperty", 0, 1),
			ue.make_property(L"IntProperty", 4, 4), 4, 0x10);
		ue.add_array_property(state, L"UnlockedSkills", 0x188, ue.make_property(L"NameProperty", 0, 8));
		ue.add_array_property(state, L"EquippedSkills", 0x198, ue.make_property(L"NameProperty", 0, 8));
		ue.add_property(state, L"CharacterCustomization", L"StructProperty", 0x1A8, 0x10, 0, 0, look);
		ue.add_property(state, L"IsExcluded", L"BoolProperty", 0x1B8, 1, 0, 0xFF);
		ue.add_property(state, L"LuminaFromConsumables", L"IntProperty", 0x1BC, 4);

		world.parameters(0x1C0);
		ue.add_property(
			world.function, L"CharacterSaveState", L"StructProperty", 0, 0x1C0, ue::layout::cpf_parm, 0, state);
		property = world.parameter(L"CharacterSaveState");
	}

	[[nodiscard]] ue::reflection::Property at(std::wstring_view name) const
	{
		return member(state, name);
	}

	// Monoco's state, as a ReplaceCharacter or a row of DT_jRPG_CharacterSaveStates gives one
	void fill(World& world, std::byte* value) const
	{
		auto& ue = world.ue;
		write(value, 0, ue.name(L"Monoco"));
		write(value, 8, std::int32_t{ 32 });
		write(value, 0xC, std::int32_t{ 15200 });
		write(value, 0x10, std::int32_t{ 3 });
		write(value, 0x18, 1234.5);
		write(value, 0x20, 2.0);
		const auto actions = map_of(at(L"CharacterActions"));
		const std::int32_t one = 1;
		const std::int32_t two = 2;
		REQUIRE(actions.add(value, ue.name(L"Attack"), &one));
		REQUIRE(actions.add(value, ue.name(L"Skill"), &two));
		const std::array order{ ue.name(L"Attack"), ue.name(L"Skill"), ue.name(L"Item") };
		put_names(value, at(L"CharacterActionsOrder"), order);
		const auto progressions = map_of(at(L"PassiveEffectProgressions"));
		std::array<std::byte, 0x10> learnt{};
		write(learnt.data(), 0, ue.name(L"CriticalBurn"));
		write(learnt.data(), 8, std::uint8_t{ 1 });
		write(learnt.data(), 0xC, std::int32_t{ 4 });
		REQUIRE(progressions.add(value, ue.name(L"CriticalBurn"), learnt.data()));
		const std::array luminas{ ue.name(L"AutoShell"), ue.name(L"CriticalBurn") };
		put_names(value, at(L"EquippedPassiveEffects"), luminas);
		const auto equipped = map_of(at(L"EquippedItemsPerSlot"));
		std::array<std::byte, 8> weapon_slot{};
		write(weapon_slot.data(), 0, std::uint8_t{ 2 });
		write(weapon_slot.data(), 4, std::int32_t{ 0 });
		const ue::FName weapon = ue.name(L"Monoco_Weapon", 4);
		REQUIRE(equipped.add(value, weapon_slot, &weapon));
		const auto attributes = map_of(at(L"AssignedAttributePoints"));
		const std::int32_t vitality = 12;
		REQUIRE(attributes.add(value, bytes(std::uint8_t{ 1 }), &vitality));
		const std::array skills{ ue.name(L"BrulerAnchorSmash"), ue.name(L"ChalierRelentlessSword") };
		put_names(value, at(L"UnlockedSkills"), skills);
		put_names(value, at(L"EquippedSkills"), std::span(skills).last(1));
		write(value, 0x1A8, ue.name(L"Skin_Monoco_Default"));
		write(value, 0x1B0, ue.name(L"Face_Monoco_Default"));
		write(value, 0x1B8, std::uint8_t{ 1 });
		write(value, 0x1BC, std::int32_t{ 7 });
	}
};

} // namespace

TEST_CASE("A save state's value is encoded and built again on the engine heap, then freed", "[ue][values]")
{
	World world;
	const Engine engine;
	const State types(world);
	std::vector<std::byte> source(0x1C0);
	types.fill(world, source.data());

	const auto encoded = ue::values::encode(types.property, source.data());
	REQUIRE(encoded);
	std::vector<std::byte> built(0x1C0);
	const auto decoded = ue::values::decode(types.property, *encoded, built.data(), world.names());
	REQUIRE(decoded);

	CHECK(read<ue::FName>(built.data(), 0) == world.ue.name(L"Monoco"));
	CHECK(read<std::int32_t>(built.data(), 0xC) == 15200);
	CHECK(read<double>(built.data(), 0x18) == 1234.5);
	CHECK(names_in(built.data(), types.at(L"UnlockedSkills"))
		  == std::vector{ world.ue.name(L"BrulerAnchorSmash"), world.ue.name(L"ChalierRelentlessSword") });
	CHECK(read<ue::ArrayHeader>(built.data(), 0x188).data != read<ue::ArrayHeader>(source.data(), 0x188).data);
	const auto equipped = map_of(types.at(L"EquippedItemsPerSlot")).pairs(built.data());
	CHECK(equipped.empty()); // its keys are structs, not names
	const auto slots = map_of(types.at(L"EquippedItemsPerSlot")).entries(built.data());
	REQUIRE(slots.size() == 1);
	CHECK(read<std::uint8_t>(slots[0].first.data(), 0) == 2);
	// The instance number survives the text
	CHECK(read<ue::FName>(slots[0].second, 0) == world.ue.name(L"Monoco_Weapon", 4));
	const auto learnt
		= map_of(types.at(L"PassiveEffectProgressions")).find(built.data(), world.ue.name(L"CriticalBurn"));
	REQUIRE(learnt != nullptr);
	CHECK(read<std::int32_t>(learnt, 0xC) == 4);
	CHECK(read<std::uint8_t>(built.data(), 0x1B8) == 1);
	CHECK(read<ue::FName>(built.data(), 0x1B0) == world.ue.name(L"Face_Monoco_Default"));
	// Built again, it encodes to the same bytes: every member and pair came through
	const auto again = ue::values::encode(types.property, built.data());
	REQUIRE(again);
	CHECK(*again == *encoded);

	ue::values::free(types.property, source.data());
	ue::values::free(types.property, built.data());
	CHECK(Engine::live == 0);
	CHECK(std::ranges::all_of(built,
		[](std::byte b)
		{
			return b == std::byte{ 0 };
		}));
}

TEST_CASE("Every kind the codec takes round trips: bits of a byte, sizes, arrays of structs with arrays, long maps",
	"[ue][values]")
{
	World world;
	const Engine engine;
	auto& ue = world.ue;
	ue::UObject* tagged = world.structure(L"S_Tagged");
	ue.add_array_property(tagged, L"Tags", 0, ue.make_property(L"NameProperty", 0, 8));
	ue.add_property(tagged, L"Count", L"IntProperty", 0x10, 4);
	ue::UObject* extras = world.structure(L"S_Extras");
	ue.add_property(extras, L"First", L"BoolProperty", 0, 1, 0, 0x01);
	ue.add_property(extras, L"Third", L"BoolProperty", 0, 1, 0, 0x04);
	ue.add_property(extras, L"Small", L"ByteProperty", 1, 1);
	ue.add_property(extras, L"Wide", L"EnumProperty", 2, 2);
	ue.add_property(extras, L"Scale", L"FloatProperty", 4, 4);
	ue.add_property(extras, L"Big", L"Int64Property", 8, 8);
	ue.add_array_property(extras, L"Tagged", 0x10, ue.make_property(L"StructProperty", 0, 0x18, tagged));
	ue.add_property(extras, L"Numbered", L"NameProperty", 0x20, 8);
	ue.add_map_property(extras, L"Many", 0x28, ue.make_property(L"NameProperty", 0, 8),
		ue.make_property(L"IntProperty", 8, 4), 8, 0x14);
	ue.add_array_property(extras, L"Flags", 0x78, ue.make_property(L"BoolProperty", 0, 1));
	world.parameters(0x88);
	ue.add_property(world.function, L"Extras", L"StructProperty", 0, 0x88, ue::layout::cpf_parm, 0, extras);
	const ue::reflection::Property property = world.parameter(L"Extras");

	std::vector<std::byte> source(0x88);
	write(source.data(), 0, std::uint8_t{ 0x04 | 0x80 }); // the byte's other bits are another member's
	write(source.data(), 1, std::uint8_t{ 200 });
	write(source.data(), 2, std::uint16_t{ 0x1234 });
	write(source.data(), 4, 0.25f);
	write(source.data(), 8, std::int64_t{ -5'000'000'000 });
	auto* elements = static_cast<std::byte*>(ue::memory::alloc(2 * 0x18));
	std::memset(elements, 0, 2 * 0x18);
	const ue::reflection::Property tags = member(tagged, L"Tags");
	put_names(elements, tags, std::array{ ue.name(L"Lune"), ue.name(L"Maelle") });
	write(elements, 0x10, std::int32_t{ 2 });
	write(elements + 0x18, 0x10, std::int32_t{ 9 });
	write(source.data(), 0x10, ue::ArrayHeader{ elements, 2, 2 });
	write(source.data(), 0x20, ue.name(L"Lune", 3));
	const auto many = map_of(member(extras, L"Many"));
	for (std::int32_t i = 0; i < 130; ++i)
	{
		REQUIRE(many.add(source.data(), ue.name(L"Point", i + 1), &i));
	}
	auto* flags = static_cast<std::uint8_t*>(ue::memory::alloc(2));
	flags[0] = 0;
	flags[1] = 1;
	write(source.data(), 0x78, ue::ArrayHeader{ flags, 2, 2 });

	const auto encoded = ue::values::encode(property, source.data());
	REQUIRE(encoded);
	std::vector<std::byte> built(0x88);
	REQUIRE(ue::values::decode(property, *encoded, built.data(), world.names()));
	CHECK(read<std::uint8_t>(built.data(), 0) == 0x04);
	CHECK(read<std::uint16_t>(built.data(), 2) == 0x1234);
	CHECK(read<float>(built.data(), 4) == 0.25f);
	CHECK(read<std::int64_t>(built.data(), 8) == -5'000'000'000);
	const auto tagged_header = read<ue::ArrayHeader>(built.data(), 0x10);
	REQUIRE(tagged_header.num == 2);
	CHECK(names_in(tagged_header.data, tags) == std::vector{ ue.name(L"Lune"), ue.name(L"Maelle") });
	CHECK(read<ue::ArrayHeader>(static_cast<std::byte*>(tagged_header.data) + 0x18, 0).num == 0);
	CHECK(read<std::int32_t>(static_cast<std::byte*>(tagged_header.data) + 0x18, 0x10) == 9);
	CHECK(read<ue::FName>(built.data(), 0x20) == ue.name(L"Lune", 3));
	CHECK(many.count(built.data()) == 130);
	REQUIRE(many.find(built.data(), ue.name(L"Point", 130)) != nullptr);
	CHECK(read<std::int32_t>(many.find(built.data(), ue.name(L"Point", 130)), 0) == 129);
	CHECK(read<void*>(built.data(), 0x28 + script_map::bits_secondary) != nullptr);
	const auto built_flags = read<ue::ArrayHeader>(built.data(), 0x78);
	REQUIRE(built_flags.num == 2);
	CHECK(static_cast<const std::uint8_t*>(built_flags.data)[1] == 1);
	const auto again = ue::values::encode(property, built.data());
	REQUIRE(again);
	CHECK(*again == *encoded);

	ue::values::free(property, source.data());
	ue::values::free(property, built.data());
	CHECK(Engine::live == 0);

	// None (an empty equipment slot) goes as no text and comes back with no name made
	const ue::reflection::Property numbered = member(extras, L"Numbered");
	const ue::FName none{};
	const auto empty = ue::values::encode(numbered, &none);
	REQUIRE(empty);
	CHECK(*empty == std::vector<std::byte>(4));
	ue::FName back{};
	REQUIRE(ue::values::decode(numbered, *empty, &back,
		[](std::wstring_view)
		{
			return std::optional<ue::FName>();
		}));
	CHECK(back == ue::FName{});
}

TEST_CASE("A kind the codec does not take is refused with its name, before anything is sent", "[ue][values]")
{
	World world;
	const Engine engine;
	auto& ue = world.ue;
	ue::UObject* owner = world.structure(L"S_Owned");
	ue.add_property(owner, L"Level", L"IntProperty", 0, 4);
	ue.add_property(owner, L"Owner", L"WeakObjectProperty", 8, 8);
	ue::UObject* text = world.structure(L"S_Text");
	ue.add_property(text, L"Text", L"StrProperty", 0, 0x10);
	ue::UObject* set = world.structure(L"S_Set");
	ue.add_property(set, L"Tags", L"SetProperty", 0, 0x50);
	ue::UObject* fixed = world.structure(L"S_Fixed");
	ue.add_property(fixed, L"Slots", L"IntProperty", 0, 4);
	world.parameters(0x50);
	ue.add_property(world.function, L"Owned", L"StructProperty", 0, 0x10, ue::layout::cpf_parm, 0, owner);
	ue.add_property(world.function, L"Text", L"StructProperty", 0, 0x10, ue::layout::cpf_parm, 0, text);
	ue.add_property(world.function, L"Set", L"StructProperty", 0, 0x50, ue::layout::cpf_parm, 0, set);
	ue.add_property(world.function, L"Fixed", L"StructProperty", 0, 0x8, ue::layout::cpf_parm, 0, fixed);
	// Slots is an int32[2]
	write<std::int32_t>(member(fixed, L"Slots").field, ue::layout::fproperty::array_dim, 2);

	const std::vector<std::byte> zeroes(0x50);
	const std::vector<std::byte> four_bytes(4);
	const auto refused = [&](std::wstring_view name, std::string_view what)
	{
		const auto encoded = ue::values::encode(world.parameter(name), zeroes.data());
		REQUIRE_FALSE(encoded);
		CHECK(encoded.error().find(what) != std::string::npos);
		std::vector<std::byte> out(0x50);
		const auto decoded = ue::values::decode(world.parameter(name), four_bytes, out.data(), world.names());
		REQUIRE_FALSE(decoded);
		CHECK(decoded.error().find(what) != std::string::npos);
	};
	refused(L"Owned", "Owner: WeakObjectProperty (8 bytes) is not taken");
	refused(L"Text", "Text: StrProperty");
	refused(L"Set", "Tags: SetProperty");
	refused(L"Fixed", "Slots: a fixed array is not taken");
	CHECK(Engine::live == 0);
}

TEST_CASE("A value nested more than eight levels down, or a container over 4096 elements, is refused", "[ue][values]")
{
	World world;
	const Engine engine;
	auto& ue = world.ue;
	// Level n holds level n + 1 at its start; the last holds an int32
	std::vector<ue::UObject*> levels;
	for (int i = 0; i < 9; ++i)
	{
		levels.push_back(world.structure(L"S_Level" + std::to_wstring(i)));
	}
	for (std::size_t i = 0; i + 1 < levels.size(); ++i)
	{
		ue.add_property(levels[i], L"Inner", L"StructProperty", 0, 4, 0, 0, levels[i + 1]);
	}
	ue.add_property(levels.back(), L"Value", L"IntProperty", 0, 4);
	ue::UObject* names = world.structure(L"S_Names");
	ue.add_array_property(names, L"Names", 0, ue.make_property(L"NameProperty", 0, 8));
	world.parameters(0x10);
	// Eight structs, the int32 eight levels below the top; nine, nine levels below
	ue.add_property(world.function, L"Eight", L"StructProperty", 0, 4, ue::layout::cpf_parm, 0, levels[1]);
	ue.add_property(world.function, L"Nine", L"StructProperty", 0, 4, ue::layout::cpf_parm, 0, levels[0]);
	ue.add_property(world.function, L"Names", L"StructProperty", 0, 0x10, ue::layout::cpf_parm, 0, names);

	const std::int32_t value = 42;
	const auto eight = ue::values::encode(world.parameter(L"Eight"), &value);
	REQUIRE(eight);
	std::int32_t built = 0;
	REQUIRE(ue::values::decode(world.parameter(L"Eight"), *eight, &built, world.names()));
	CHECK(built == 42);
	const auto nine = ue::values::encode(world.parameter(L"Nine"), &value);
	REQUIRE_FALSE(nine);
	CHECK(nine.error().find("deeper than 8 levels") != std::string::npos);
	CHECK_FALSE(ue::values::decode(world.parameter(L"Nine"), *eight, &built, world.names()));

	std::vector<ue::FName> many(4097);
	const ue::ArrayHeader header{ many.data(), 4097, 4097 };
	const auto over = ue::values::encode(world.parameter(L"Names"), &header);
	REQUIRE_FALSE(over);
	CHECK(over.error().find("a count of 4097 is over 4096") != std::string::npos);
	const std::uint32_t count = 4097;
	const auto count_bytes = bytes(count);
	const std::vector<std::byte> claim(count_bytes.begin(), count_bytes.end());
	ue::ArrayHeader out{};
	const auto decoded = ue::values::decode(world.parameter(L"Names"), claim, &out, world.names());
	REQUIRE_FALSE(decoded);
	CHECK(decoded.error().find("a count of 4097 is over 4096") != std::string::npos);
	CHECK(Engine::live == 0);
}

TEST_CASE("Bytes that do not decode free what was built and leave the value zeroed", "[ue][values]")
{
	World world;
	const Engine engine;
	auto& ue = world.ue;
	ue::UObject* small = world.structure(L"S_Small");
	ue.add_array_property(small, L"Names", 0, ue.make_property(L"NameProperty", 0, 8));
	ue.add_map_property(small, L"Counts", 0x10, ue.make_property(L"NameProperty", 0, 8),
		ue.make_property(L"IntProperty", 8, 4), 8, 0x14);
	ue.add_property(small, L"Done", L"BoolProperty", 0x60, 1, 0, 0xFF);
	world.parameters(0x68);
	ue.add_property(world.function, L"Small", L"StructProperty", 0, 0x68, ue::layout::cpf_parm, 0, small);
	const ue::reflection::Property property = world.parameter(L"Small");

	std::vector<std::byte> source(0x68);
	put_names(source.data(), member(small, L"Names"), std::array{ ue.name(L"Gustave"), ue.name(L"Unknown") });
	const std::int32_t one = 1;
	const std::int32_t two = 2;
	REQUIRE(map_of(member(small, L"Counts")).add(source.data(), ue.name(L"A"), &one));
	REQUIRE(map_of(member(small, L"Counts")).add(source.data(), ue.name(L"B"), &two));
	write(source.data(), 0x60, std::uint8_t{ 1 });
	const auto encoded = ue::values::encode(property, source.data());
	REQUIRE(encoded);
	ue::values::free(property, source.data());
	CHECK(Engine::live == 0);

	const auto fails = [&](std::span<const std::byte> bytes, std::string_view what, const ue::values::NameOf& names)
	{
		std::vector<std::byte> out(0x68);
		const auto decoded = ue::values::decode(property, bytes, out.data(), names);
		REQUIRE_FALSE(decoded);
		CHECK(decoded.error().find(what) != std::string::npos);
		CHECK(Engine::live == 0);
		CHECK(std::ranges::all_of(out,
			[](std::byte b)
			{
				return b == std::byte{ 0 };
			}));
	};
	fails(std::span(*encoded).first(encoded->size() - 1), "the bytes end early", world.names());
	std::vector<std::byte> longer = *encoded;
	longer.push_back(std::byte{ 0 });
	fails(longer, "1 byte(s) left over", world.names());
	std::vector<std::byte> two_bool = *encoded;
	two_bool.back() = std::byte{ 2 };
	fails(two_bool, "Done: a bool of 2", world.names());
	// The array is in place before its name that fails
	fails(*encoded, "Names: no name for \"Unknown\"",
		[&](std::wstring_view text)
		{
			return text == L"Unknown" ? std::nullopt : world.name_of(text);
		});
	// Without the engine's map function the pairs cannot go in
	ue::maps::detail::set_add(nullptr);
	fails(*encoded, "Counts: the engine's map function is missing", world.names());
}

TEST_CASE("A frame's decoded parameter is the frame's to free, set again or not", "[ue][values][frame]")
{
	World world;
	const Engine engine;
	const State types(world);
	std::vector<std::byte> source(0x1C0);
	types.fill(world, source.data());
	const auto encoded = ue::values::encode(types.property, source.data());
	REQUIRE(encoded);
	ue::values::free(types.property, source.data());
	REQUIRE(Engine::live == 0);
	int one_value = 0;
	{
		auto frame = ue::Frame::resolve(world.function);
		REQUIRE(frame);
		frame->set_decoded(L"CharacterSaveState", *encoded, world.names());
		const auto state = frame->get_struct(L"CharacterSaveState", L"S_jRPG_CharacterSaveState");
		REQUIRE(state);
		CHECK(read<ue::FName>(state->data(), 0) == world.ue.name(L"Monoco"));
		CHECK(names_in(state->data(), types.at(L"EquippedSkills"))
			  == std::vector{ world.ue.name(L"ChalierRelentlessSword") });
		one_value = Engine::live;
		CHECK(one_value > 0);
		// Set again: the first value is freed
		frame->set_decoded(L"CharacterSaveState", *encoded, world.names());
		CHECK(Engine::live == one_value);
		// Moved, the new frame frees it once
		auto moved = std::move(*frame);
		CHECK(Engine::live == one_value);

		// Bytes that do not decode fail the call with the reason
		moved.set_decoded(L"CharacterSaveState", std::span(*encoded).first(8), world.names());
		CHECK(Engine::live == 0);
		const auto called = moved.invoke(nullptr);
		REQUIRE_FALSE(called);
		CHECK(called.error().find("CharacterSaveState: ") != std::string::npos);
	}
	CHECK(Engine::live == 0);

	// An array parameter has its own setter
	ue::UObject* set_party = world.ue.make_function(world.klass, L"SetBattleParty", 0, 0x10);
	world.ue.add_array_property(
		set_party, L"Names", 0, world.ue.make_property(L"NameProperty", 0, 8), ue::layout::cpf_parm);
	auto frame = ue::Frame::resolve(set_party);
	REQUIRE(frame);
	frame->set_decoded(L"Names", std::array<std::byte, 4>{}, world.names());
	const auto called = frame->invoke(nullptr);
	REQUIRE_FALSE(called);
	CHECK(called.error().find("is a string or an array") != std::string::npos);
}

TEST_CASE(
	"A frame's map parameter is built through the engine's map code and freed with the frame", "[ue][maps][frame]")
{
	World world;
	const Engine engine;
	auto& ue = world.ue;
	// void LoadAssignedAttributePoints(TMap<ECharacterAttribute, int32> InputPin), behind an int32 to refuse, so the
	// map is built at its offset in the frame
	ue::UClass* character = ue.make_class(L"BP_CharacterData_C", world.package);
	ue::UObject* load = ue.make_function(character, L"LoadAssignedAttributePoints", 0, 0x58);
	ue.add_property(load, L"Level", L"IntProperty", 0, 4, ue::layout::cpf_parm);
	ue.add_map_property(load, L"InputPin", 8, ue.make_property(L"EnumProperty", 0, 1),
		ue.make_property(L"IntProperty", 4, 4), 4, 0x10, 0, ue::layout::cpf_parm);
	const auto input_pin = ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(load), L"InputPin");
	const auto attributes = ue::maps::Map::of(input_pin, ue::maps::byte_enum_key, ue::type_spec<std::int32_t>());
	REQUIRE(attributes);
	const std::array<std::uint8_t, 2> keys{ 1, 4 };
	const std::array<std::int32_t, 2> points{ 12, 3 };
	const auto set = [&](ue::Frame& frame, std::size_t pairs, const ue::TypeSpec& value = ue::type_spec<std::int32_t>())
	{
		frame.set_map(L"InputPin", ue::maps::byte_enum_key, value, std::as_bytes(std::span(keys).first(pairs)),
			std::as_bytes(std::span(points).first(pairs)));
	};
	const auto fails = [](ue::Frame& frame, std::string_view reason)
	{
		const auto called = frame.invoke(nullptr);
		REQUIRE_FALSE(called);
		CHECK(called.error().find(reason) != std::string::npos);
	};
	{
		auto frame = ue::Frame::resolve(load);
		REQUIRE(frame);
		// The map's container, the frame's parameters: Level is first
		const auto parameters = [&]
		{
			return frame->get_raw(L"Level")->data();
		};
		set(*frame, 2);
		CHECK(attributes->count(parameters()) == 2);
		REQUIRE(attributes->find(parameters(), bytes(std::uint8_t{ 4 })) != nullptr);
		CHECK(read<std::int32_t>(attributes->find(parameters(), bytes(std::uint8_t{ 4 })), 0) == 3);
		CHECK(Engine::live == 2);

		// Set again: the first map's slots and hash are freed
		set(*frame, 1);
		CHECK(attributes->count(parameters()) == 1);
		CHECK(read<std::int32_t>(attributes->find(parameters(), bytes(std::uint8_t{ 1 })), 0) == 12);
		CHECK(Engine::live == 1);
		// Moved, the new frame frees it once
		auto moved = std::move(*frame);
		CHECK(Engine::live == 1);

		// Refused before anything is built, the map set before kept: the call fails with the reason
		moved.set_map(L"InputPin", ue::maps::byte_enum_key, ue::type_spec<std::int32_t>(),
			std::as_bytes(std::span(keys)), std::as_bytes(std::span(points).first(1)));
		fails(moved, "InputPin: the keys and values do not pair");
		set(moved, 2, ue::type_spec<float>());
		fails(moved, "InputPin: the value is of another type");
		set(moved, 2, ue::TypeSpec{ ue::TypeKind::structure, 4, false, L"FEquipmentSlot" });
		fails(moved, "InputPin: a map of structs is not supported");
		moved.set_map(L"Level", ue::maps::byte_enum_key, ue::type_spec<std::int32_t>(), std::as_bytes(std::span(keys)),
			std::as_bytes(std::span(points)));
		fails(moved, "Level is not a map");
		CHECK(Engine::live == 1);

		// Without the engine's map function no pair goes in, and the map before is freed
		ue::maps::detail::set_add(nullptr);
		set(moved, 2);
		fails(moved, "InputPin: the engine's map function is missing");
		CHECK(Engine::live == 0);
		ue::maps::detail::set_add(&engine_add);
		set(moved, 2);
		CHECK(Engine::live == 2);
	}
	CHECK(Engine::live == 0);
}

TEST_CASE(
	"Soft references go by their paths and come back with sub paths of their own; none goes as no text", "[ue][values]")
{
	World world;
	const Engine engine;
	auto& ue = world.ue;
	ue::UObject* paths = world.structure(L"S_Paths");
	ue.add_property(paths, L"Sequence", L"SoftObjectProperty", 0, 0x28);
	ue.add_property(paths, L"ExitPoint", L"SoftObjectProperty", 0x28, 0x28);
	ue.add_property(paths, L"Unset", L"SoftObjectProperty", 0x50, 0x28);
	world.parameters(0x78);
	ue.add_property(world.function, L"Paths", L"StructProperty", 0, 0x78, ue::layout::cpf_parm, 0, paths);
	const ue::reflection::Property property = world.parameter(L"Paths");

	std::vector<std::byte> source(0x78);
	// A weak pointer the engine resolved once: not carried
	write(source.data(), soft::weak, std::uint64_t{ 0x0000000300000007 });
	put_soft(source.data(), world.name_of(L"/Game/Cinematics/Act00/CS_Prologue_2").value(),
		world.name_of(L"CS_Prologue_2").value());
	put_soft(source.data() + 0x28, ue.name(L"/Game/Levels/Lumiere/Lumiere_Main"), ue.name(L"Lumiere_Main"),
		L"PersistentLevel.BP_Cine_ExitPoint_C_UAID_00155D0A8F3B1A6301_1203");
	CHECK(ue::values::soft_text(source.data()) == "/Game/Cinematics/Act00/CS_Prologue_2.CS_Prologue_2");
	CHECK(
		ue::values::soft_text(source.data() + 0x28)
		== "/Game/Levels/Lumiere/Lumiere_Main.Lumiere_Main:PersistentLevel.BP_Cine_ExitPoint_C_UAID_00155D0A8F3B1A6301_"
		   "1203");
	CHECK(ue::values::soft_text(source.data() + 0x50).empty());

	const auto encoded = ue::values::encode(property, source.data());
	REQUIRE(encoded);
	std::vector<std::byte> built(0x78);
	REQUIRE(ue::values::decode(property, *encoded, built.data(), world.names()));
	CHECK(read<std::uint64_t>(built.data(), soft::weak) == 0);
	// The instance numbers survive the text
	CHECK(read<ue::FName>(built.data(), soft::package) == world.name_of(L"/Game/Cinematics/Act00/CS_Prologue_2"));
	CHECK(read<ue::FName>(built.data(), soft::asset) == ue.name(L"CS_Prologue", 3));
	CHECK(sub_path_data(built.data()) == nullptr);
	CHECK(read<ue::FName>(built.data(), 0x28 + soft::asset) == ue.name(L"Lumiere_Main"));
	CHECK(ue::read_string(read<ue::ArrayHeader>(built.data(), 0x28 + soft::sub_path))
		  == L"PersistentLevel.BP_Cine_ExitPoint_C_UAID_00155D0A8F3B1A6301_1203");
	CHECK(sub_path_data(built.data() + 0x28) != sub_path_data(source.data() + 0x28));
	CHECK(std::ranges::all_of(std::span(built).subspan(0x50),
		[](std::byte b)
		{
			return b == std::byte{ 0 };
		}));
	const auto again = ue::values::encode(property, built.data());
	REQUIRE(again);
	CHECK(*again == *encoded);

	// From its text alone, as a copy's lighting scenario comes
	const ue::reflection::Property one = member(paths, L"Unset");
	const std::string exit_point = ue::values::soft_text(source.data() + 0x28);
	const auto from_text = ue::values::encode_soft(exit_point);
	REQUIRE(from_text);
	CHECK(*from_text == ue::values::encode(one, source.data() + 0x28).value());
	std::array<std::byte, 0x28> resolved{};
	REQUIRE(ue::values::decode(one, *from_text, resolved.data(), world.names()));
	CHECK(ue::values::soft_text(resolved.data()) == exit_point);
	ue::values::free(one, resolved.data());
	CHECK(ue::values::encode_soft({}).value() == ue::values::encode(one, source.data() + 0x50).value());
	const auto too_long = ue::values::encode_soft(std::string(1025, 'a'));
	REQUIRE_FALSE(too_long);
	CHECK(too_long.error() == "a path of 1025 bytes is over 1024");

	ue::values::free(property, source.data());
	ue::values::free(property, built.data());
	CHECK(Engine::live == 0);

	const auto fails = [&](std::string_view text, std::string_view what, const ue::values::NameOf& names)
	{
		std::array<std::byte, 0x28> out{};
		const auto decoded = ue::values::decode(one, text_bytes(text), out.data(), names);
		REQUIRE_FALSE(decoded);
		CHECK(decoded.error().find(what) != std::string::npos);
		CHECK(Engine::live == 0);
		CHECK(std::ranges::all_of(out,
			[](std::byte b)
			{
				return b == std::byte{ 0 };
			}));
	};
	fails(".Lumiere_Main", "no package in \".Lumiere_Main\"", world.names());
	fails(":PersistentLevel.BP_Cine_Lune_C", "no package in", world.names());
	// The package's name is in place before the asset's fails
	fails("/Game/Levels/Lumiere/Lumiere_Main.Unknown:PersistentLevel.BP_Cine_Lune_C", "no name for \"Unknown\"",
		[&](std::wstring_view text)
		{
			return text == L"Unknown" ? std::nullopt : world.name_of(text);
		});
	fails(std::string(1025, 'a'), "a path of 1025 bytes is over 1024", world.names());
}

TEST_CASE(
	"An asset reference goes by its path and comes back found, else loaded, of the property's class", "[ue][values]")
{
	World world;
	const Engine engine;
	auto& ue = world.ue;
	ue::UClass* sound_base = ue.make_class(L"SoundBase", world.package);
	ue::UClass* meta_sound = ue.make_class(L"MetaSoundSource", world.package, sound_base);
	ue::UClass* media_player = ue.make_class(L"MediaPlayer", world.package);
	ue::UObject* music_package = ue.package(L"/Game/Audio/Music/MUS_Prologue");
	ue::UObject* music = ue.instance(meta_sound, L"MUS_Prologue", music_package);
	ue::UObject* player = ue.instance(media_player, L"MP_Cinematic", ue.package(L"/Game/Movies/MP_Cinematic"));
	ue::UObject* instanced = ue.instance(meta_sound, L"SoundInstance_0", player);
	ue::UObject* sound = world.structure(L"FSoundEvent");
	ue.add_property(sound, L"SoundBase", L"ObjectProperty", 0, 8, 0, 0, reinterpret_cast<ue::UObject*>(sound_base));
	world.parameters(8);
	ue.add_property(world.function, L"Sound", L"StructProperty", 0, 8, ue::layout::cpf_parm, 0, sound);
	const ue::reflection::Property property = world.parameter(L"Sound");

	// Found by its path; a subclass of the property's class is one
	const auto encoded = ue::values::encode(property, &music);
	REQUIRE(encoded);
	CHECK(*encoded == text_bytes("/Game/Audio/Music/MUS_Prologue.MUS_Prologue"));
	ue::UObject* built = nullptr;
	REQUIRE(ue::values::decode(property, *encoded, &built, world.names()));
	CHECK(built == music);

	ue::UObject* none = nullptr;
	const auto empty = ue::values::encode(property, &none);
	REQUIRE(empty);
	CHECK(*empty == text_bytes(""));
	built = nullptr;
	REQUIRE(ue::values::decode(property, *empty, &built, world.names()));
	CHECK(built == nullptr);

	// Not here: loaded through the caller's loader, which is given the package and the asset
	ue::UObject* loaded = ue.instance(meta_sound, L"MUS_Lumiere", ue.package(L"/Game/Audio/Music/MUS_Lumiere"));
	ue.set_name(loaded, ue.name(L"MUS_Lumiere_NotYetLoaded"));
	std::wstring asked;
	const ue::values::LoadAsset load
		= [&](std::wstring_view package, std::wstring_view asset) -> std::expected<ue::UObject*, std::string>
	{
		asked = std::wstring(package) + L"|" + std::wstring(asset);
		return loaded;
	};
	const auto lumiere = text_bytes("/Game/Audio/Music/MUS_Lumiere.MUS_Lumiere");
	REQUIRE(ue::values::decode(property, lumiere, &built, world.names(), load));
	CHECK(asked == L"/Game/Audio/Music/MUS_Lumiere|MUS_Lumiere");
	CHECK(built == loaded);

	const auto fails = [&](std::span<const std::byte> bytes, std::string_view what, const ue::values::LoadAsset& with)
	{
		ue::UObject* out = nullptr;
		const auto decoded = ue::values::decode(property, bytes, &out, world.names(), with);
		REQUIRE_FALSE(decoded);
		CHECK(decoded.error().find(what) != std::string::npos);
		CHECK(out == nullptr);
	};
	fails(lumiere, "MUS_Lumiere is not found", {});
	fails(lumiere, "MUS_Lumiere is not found",
		[](std::wstring_view, std::wstring_view) -> std::expected<ue::UObject*, std::string>
		{
			return nullptr;
		});
	fails(lumiere, "MUS_Lumiere.MUS_Lumiere: no such package",
		[](std::wstring_view, std::wstring_view) -> std::expected<ue::UObject*, std::string>
		{
			return std::unexpected(std::string("no such package"));
		});
	fails(text_bytes("/Game/Movies/MP_Cinematic.MP_Cinematic"), "MP_Cinematic is not a SoundBase", {});
	for (const std::string_view path : { "/Game/Movies/MP_Cinematic", "/Game/Movies/MP_Cinematic.", ".MP_Cinematic",
			 "/Game/Movies/MP_Cinematic.MP_Cinematic.SoundInstance_0", "/Game/A.B:C" })
	{
		fails(text_bytes(path), "is not an asset's path", {});
	}
	// An instanced object, a placed actor or a component is not an asset: refused before anything is sent
	const auto refused = ue::values::encode(property, &instanced);
	REQUIRE_FALSE(refused);
	CHECK(
		refused.error() == "Sound: SoundBase: /Game/Movies/MP_Cinematic.MP_Cinematic.SoundInstance_0 is not an asset");
	CHECK(Engine::live == 0);
}

TEST_CASE("Properties left out by name are neither written nor read, at any depth and of any kind", "[ue][values]")
{
	World world;
	const Engine engine;
	const Cinematic types(world);
	std::vector<std::byte> source(0x150);
	types.fill(world, source.data());
	const std::array<std::wstring_view, 2> left_out{ L"Cinematic_Media_MediaTexture", L"GameActionToExecute" };

	// Without them the instanced objects are refused
	const auto refused = ue::values::encode(types.property, source.data());
	REQUIRE_FALSE(refused);
	CHECK(refused.error().find("Cinematic_Media_MediaTexture: ") != std::string::npos);
	CHECK(refused.error().find("Image_0 is not an asset") != std::string::npos);

	const auto encoded = ue::values::encode(types.property, source.data(), left_out);
	REQUIRE(encoded);
	// Whatever they hold, the bytes are the same
	write(source.data(), 0x70, std::uintptr_t{ 0 });
	write(source.data(), 0xF0 + 0x50, std::uintptr_t{ 0x1234 });
	const auto changed = ue::values::encode(types.property, source.data(), left_out);
	REQUIRE(changed);
	CHECK(*changed == *encoded);
	// A machine that left out other properties reads other bytes
	std::vector<std::byte> built(0x150);
	CHECK_FALSE(ue::values::decode(types.property, *encoded, built.data(), world.names()));
	CHECK(Engine::live == 5); // the source's: its map's slots and hash, two actors' sub paths and the exit point's
	REQUIRE(ue::values::decode(types.property, *encoded, built.data(), world.names(), {}, left_out));
	CHECK(read<ue::UObject*>(built.data(), 0x70) == nullptr);
	CHECK(read<std::uintptr_t>(built.data(), 0xF0 + 0x50) == 0);
	CHECK(read<std::uintptr_t>(built.data(), 0xF0 + 0x58) == 0);
	CHECK(read<double>(built.data(), 0x78) == 0.5);
	CHECK(read<double>(built.data(), 0xF0 + 0x48) == 0.75);
	ue::values::free(types.property, source.data());
	ue::values::free(types.property, built.data());
	CHECK(Engine::live == 0);
}

TEST_CASE("A cinematic's parameters with their spawnable actors round trip into a frame, which frees them",
	"[ue][values][frame]")
{
	World world;
	const Engine engine;
	const Cinematic types(world);
	std::vector<std::byte> source(0x150);
	types.fill(world, source.data());
	const std::array<std::wstring_view, 2> left_out{ L"Cinematic_Media_MediaTexture", L"GameActionToExecute" };
	const auto encoded = ue::values::encode(types.property, source.data(), left_out);
	REQUIRE(encoded);
	const int source_owns = Engine::live;
	{
		auto frame = ue::Frame::resolve(types.trigger);
		REQUIRE(frame);
		frame->set_decoded(L"TriggerCinematicVariableStruct", *encoded, world.names(), {}, left_out);
		const auto built = frame->get_struct(L"TriggerCinematicVariableStruct", L"S_TriggerCinematicVariables");
		REQUIRE(built);
		const std::byte* at = built->data();
		CHECK(ue::values::soft_text(at) == "/Game/Cinematics/Act00/CS_Prologue_Gommage_2.CS_Prologue_Gommage_2");
		CHECK(read<ue::FName>(at, 0x28) == world.ue.name(L"CIN_Prologue_Gommage"));
		CHECK(read<float>(at, 0x30 + 0x14) == 1.0f);
		CHECK(read<std::uint8_t>(at, 0x30 + 0x1C) == (0x08 | 0x20));
		CHECK(read<std::uint8_t>(at, 0x30 + 0x20) == 2);
		CHECK(read<std::uint8_t>(at, 0x5A) == 1);
		CHECK(read<ue::UObject*>(at, 0x70) == nullptr);
		CHECK(read<ue::UObject*>(at, 0x80) == types.music);
		CHECK(read<ue::UObject*>(at, 0x88) == types.ambience);
		const auto actors = map_of(types.at(L"SpawnableActors"));
		CHECK(actors.count(at) == 3);
		const void* lune = actors.find(at, world.ue.name(L"Lune"));
		REQUIRE(lune != nullptr);
		CHECK(
			ue::values::soft_text(lune)
			== "/Game/Levels/Lumiere/Lumiere_Main.Lumiere_Main:PersistentLevel.BP_Cine_Lune_C_UAID_00155D0A8F3B1A6301_"
			   "1202");
		CHECK(sub_path_data(lune) != sub_path_data(actors.find(source.data(), world.ue.name(L"Lune"))));
		const void* esquie = actors.find(at, world.ue.name(L"Esquie"));
		REQUIRE(esquie != nullptr);
		CHECK(ue::values::soft_text(esquie) == "/Game/Characters/Esquie/BP_Esquie_Cine.BP_Esquie_Cine_C");
		CHECK(ue::values::soft_text(at + 0xF0)
			  == "/Game/Levels/Lumiere/Lumiere_Main.Lumiere_Main:PersistentLevel.BP_Cine_ExitPoint_C_UAID_"
				 "00155D0A8F3B1A6301_1203");
		CHECK(read<ue::FName>(at, 0xF0 + 0x30) == world.ue.name(L"Skin_Maelle_Default"));
		CHECK(read<ue::FName>(at, 0xF0 + 0x38) == ue::FName{});
		CHECK(read<std::uint8_t>(at, 0xF0 + 0x40) == 1);
		CHECK(read<ue::UObject*>(at, 0xF0 + 0x58) == nullptr);
		// Built again, it encodes to the same bytes: every member and pair came through
		const auto again = ue::values::encode(types.property, at, left_out);
		REQUIRE(again);
		CHECK(*again == *encoded);
		// The map's slots and hash, two actors' sub paths and the exit point's
		CHECK(Engine::live == source_owns + 5);
	}
	CHECK(Engine::live == source_owns);
	ue::values::free(types.property, source.data());
	CHECK(Engine::live == 0);
}
