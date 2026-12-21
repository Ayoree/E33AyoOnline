#include "synthetic_ue.hpp"

#include <e33/ue/fname.hpp>
#include <e33/ue/layout.hpp>
#include <e33/ue/maps.hpp>
#include <e33/ue/memory.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

using namespace e33;
using e33::tests::SyntheticUe;

namespace
{

namespace script_map = ue::layout::script_map;

// TMap<FName, int32> as FScriptMapLayout lays it out: the pair {key 8, value 4}, then the hash's next id and index
constexpr std::int32_t value_offset = 8;
constexpr std::int32_t stride = 0x14;
constexpr std::uint32_t map_offset = 0x40;

// A pair with an int32 value: the key's size, the value's offset and the slot's size
struct PairLayout
{
	std::int32_t key_size;
	std::int32_t value_offset;
	std::int32_t stride;
};
constexpr PairLayout name_pairs{ 8, value_offset, stride };
constexpr PairLayout guid_pairs{ 16, 16, 0x1C };
constexpr PairLayout byte_pairs{ 1, 4, 0x10 };

using Guid = std::array<std::byte, 16>;

template<typename T> T read(const std::byte* base, std::size_t offset)
{
	T value;
	std::memcpy(&value, base + offset, sizeof(T));
	return value;
}

template<typename T> void write(std::byte* base, std::size_t offset, const T& value)
{
	std::memcpy(base + offset, &value, sizeof(T));
}

template<typename T> std::span<const std::byte> bytes(const T& value)
{
	return std::as_bytes(std::span(&value, 1));
}

Guid guid(std::uint8_t seed)
{
	Guid out{};
	for (std::size_t i = 0; i < out.size(); ++i)
	{
		out[i] = static_cast<std::byte>(seed + i);
	}
	return out;
}

// The slots and allocation bits of a map whose header lives in a container, as the engine keeps them.
class FakeMap
{
public:
	FakeMap(ue::UObject* container, std::int32_t capacity, PairLayout layout = name_pairs,
		std::uint32_t offset = map_offset)
		: m_header(reinterpret_cast<std::byte*>(container) + offset), m_layout(layout),
		  m_slots(static_cast<std::size_t>(capacity) * layout.stride),
		  m_bits(static_cast<std::size_t>(capacity / 32 + 1))
	{
		write(m_header, script_map::data, m_slots.data());
		if (capacity > 128)
		{
			write(m_header, script_map::bits_secondary, m_bits.data());
		}
	}

	void put(std::int32_t index, std::span<const std::byte> key, std::int32_t value)
	{
		std::byte* slot = m_slots.data() + static_cast<std::size_t>(index) * m_layout.stride;
		std::memcpy(slot, key.data(), static_cast<std::size_t>(m_layout.key_size));
		write(slot, static_cast<std::size_t>(m_layout.value_offset), value);
		set_bit(index, true);
		const auto slots = read<std::int32_t>(m_header, script_map::data_num);
		if (index >= slots)
		{
			write(m_header, script_map::data_num, index + 1);
			write(m_header, script_map::num_bits, index + 1);
		}
	}
	void put(std::int32_t index, ue::FName key, std::int32_t value)
	{
		put(index, bytes(key), value);
	}

	void free(std::int32_t index)
	{
		set_bit(index, false);
		write(m_header, script_map::num_free, read<std::int32_t>(m_header, script_map::num_free) + 1);
	}

	// The engine's add: replaces the value of a key there, else takes the next slot
	void add(std::span<const std::byte> key, std::int32_t value)
	{
		const auto slots = read<std::int32_t>(m_header, script_map::data_num);
		for (std::int32_t i = 0; i < slots; ++i)
		{
			std::byte* slot = m_slots.data() + static_cast<std::size_t>(i) * m_layout.stride;
			if (std::memcmp(slot, key.data(), static_cast<std::size_t>(m_layout.key_size)) == 0)
			{
				write(slot, static_cast<std::size_t>(m_layout.value_offset), value);
				return;
			}
		}
		put(slots, key, value);
	}

	[[nodiscard]] const std::byte* slot(std::int32_t index) const
	{
		return m_slots.data() + static_cast<std::size_t>(index) * m_layout.stride;
	}
	[[nodiscard]] const std::byte* header() const
	{
		return m_header;
	}
	[[nodiscard]] std::int32_t key_size() const
	{
		return m_layout.key_size;
	}

private:
	void set_bit(std::int32_t index, bool on)
	{
		auto* bits = read<void*>(m_header, script_map::bits_secondary) != nullptr
						 ? reinterpret_cast<std::byte*>(m_bits.data())
						 : m_header + script_map::bits_inline;
		auto word = read<std::uint32_t>(bits, static_cast<std::size_t>(index >> 5) * 4);
		word = on ? (word | (1u << (index & 31))) : (word & ~(1u << (index & 31)));
		write(bits, static_cast<std::size_t>(index >> 5) * 4, word);
	}

	std::byte* m_header;
	PairLayout m_layout;
	std::vector<std::byte> m_slots;
	std::vector<std::uint32_t> m_bits;
};

struct AddCall
{
	const void* map = nullptr;
	const void* property = nullptr;
	std::vector<std::byte> key;
	std::int32_t value = 0;
};

std::vector<AddCall> g_calls;
FakeMap* g_target = nullptr;

void __fastcall fake_add(const void* map, const void* property, const void* key, const void* value)
{
	AddCall call{ .map = map, .property = property, .key = {}, .value = 0 };
	const auto* first = static_cast<const std::byte*>(key);
	call.key.assign(first, first + (g_target != nullptr ? g_target->key_size() : sizeof(ue::FName)));
	std::memcpy(&call.value, value, sizeof(call.value));
	g_calls.push_back(call);
	if (g_target != nullptr)
	{
		g_target->add(call.key, call.value);
	}
}

bool same(std::span<const std::byte> a, std::span<const std::byte> b)
{
	return std::ranges::equal(a, b);
}

// A struct value {FName, TArray<FName>} as the engine's add copies it: the array into memory of its own
struct CopiedLevel
{
	ue::FName key;
	ue::FName level;
	std::vector<ue::FName> tags;
};

std::vector<CopiedLevel> g_levels;

void __fastcall copy_level(const void*, const void*, const void* key, const void* value)
{
	CopiedLevel copy;
	std::memcpy(&copy.key, key, sizeof(copy.key));
	std::memcpy(&copy.level, value, sizeof(copy.level));
	const auto array = read<ue::ArrayHeader>(static_cast<const std::byte*>(value), sizeof(ue::FName));
	const auto* tags = static_cast<const ue::FName*>(array.data);
	copy.tags.assign(tags, tags + array.num);
	g_levels.push_back(std::move(copy));
}

// The fake in place of the engine's function for one test case, gone with it however the case ends
struct FakeEngine
{
	explicit FakeEngine(FakeMap& target)
	{
		g_calls.clear();
		g_target = &target;
		ue::maps::detail::set_add(&fake_add);
	}
	FakeEngine(const FakeEngine&) = delete;
	FakeEngine& operator=(const FakeEngine&) = delete;
	~FakeEngine()
	{
		ue::maps::detail::set_add(nullptr);
		g_target = nullptr;
	}
};

struct World
{
	SyntheticUe ue;
	ue::UClass* klass = nullptr;
	void* counts = nullptr;

	World()
	{
		e33::ue::names::init(ue.pool());
		e33::ue::objects::init(ue.array());
		ue::UObject* package = ue.package(L"/Game/Test");
		klass = ue.make_class(L"Holder", package);
		counts = ue.add_map_property(klass, L"Counts", map_offset, ue.make_property(L"NameProperty", 0, 8),
			ue.make_property(L"IntProperty", value_offset, 4), value_offset, stride);
	}

	[[nodiscard]] ue::reflection::Property property(std::wstring_view name) const
	{
		return ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(klass), name);
	}
};

} // namespace

TEST_CASE("A map property is taken with its value type and layout", "[ue][maps]")
{
	World world;
	auto& ue = world.ue;
	ue.add_map_property(world.klass, L"Flags", 0x90, ue.make_property(L"NameProperty", 0, 8),
		ue.make_property(L"BoolProperty", 8, 1), 8, 0x14);
	ue.add_map_property(world.klass, L"ByIndex", 0xE0, ue.make_property(L"IntProperty", 0, 4),
		ue.make_property(L"IntProperty", 4, 4), 4, 0x10);
	ue.add_map_property(world.klass, L"Frozen", 0x130, ue.make_property(L"NameProperty", 0, 8),
		ue.make_property(L"IntProperty", 8, 4), 8, 0x14, ue::layout::map_uses_memory_image);
	ue.add_map_property(world.klass, L"Cramped", 0x180, ue.make_property(L"NameProperty", 0, 8),
		ue.make_property(L"IntProperty", 8, 4), 8, 0x8);
	ue.add_property(world.klass, L"Plain", L"IntProperty", 0x1D0, 4);

	const auto counts = ue::maps::Map::of<std::int32_t>(world.property(L"Counts"));
	REQUIRE(counts);
	CHECK(counts->value().class_name == L"IntProperty");
	CHECK(ue::maps::Map::of<bool>(world.property(L"Flags")));

	CHECK_FALSE(ue::maps::Map::of<float>(world.property(L"Counts")));
	CHECK_FALSE(ue::maps::Map::of<std::int32_t>(world.property(L"ByIndex")));
	CHECK_FALSE(ue::maps::Map::of<std::int32_t>(world.property(L"Frozen")));
	CHECK_FALSE(ue::maps::Map::of<std::int32_t>(world.property(L"Cramped")));
	CHECK_FALSE(ue::maps::Map::of<std::int32_t>(world.property(L"Plain")));
}

TEST_CASE("find reads the allocated pairs in place", "[ue][maps]")
{
	World world;
	ue::UObject* holder = world.ue.instance(world.klass, L"Holder_0");
	const auto map = ue::maps::Map::of<std::int32_t>(world.property(L"Counts"));
	REQUIRE(map);
	CHECK(map->find(holder, world.ue.name(L"Anything")) == nullptr);
	CHECK(map->count(holder) == 0);

	FakeMap fake(holder, 8);
	const ue::FName a = world.ue.name(L"A");
	const ue::FName b = world.ue.name(L"B");
	const ue::FName c = world.ue.name(L"C");
	fake.put(0, a, 1);
	fake.put(1, b, 2);
	fake.put(2, c, 3);
	fake.free(1);
	CHECK(map->count(holder) == 2);

	auto* found = static_cast<std::byte*>(map->find(holder, a));
	REQUIRE(found != nullptr);
	CHECK(found == fake.slot(0) + value_offset);
	CHECK(read<std::int32_t>(found, 0) == 1);
	write<std::int32_t>(found, 0, 10);
	CHECK(read<std::int32_t>(fake.slot(0), value_offset) == 10);

	// A freed slot keeps its old bytes; its key is gone
	CHECK(map->find(holder, b) == nullptr);
	REQUIRE(map->find(holder, c) != nullptr);
	CHECK(read<std::int32_t>(static_cast<std::byte*>(map->find(holder, c)), 0) == 3);
	CHECK(map->find(holder, { a.comparison_index, 1 }) == nullptr);
	CHECK(map->find(holder, world.ue.name(L"D")) == nullptr);
	CHECK(map->find(nullptr, a) == nullptr);
}

TEST_CASE("pairs reads every allocated pair in place, in the slots' order", "[ue][maps]")
{
	World world;
	ue::UObject* holder = world.ue.instance(world.klass, L"Holder_0");
	const auto map = ue::maps::Map::of<std::int32_t>(world.property(L"Counts"));
	REQUIRE(map);
	CHECK(map->pairs(holder).empty());
	CHECK(map->pairs(nullptr).empty());

	FakeMap fake(holder, 8);
	const ue::FName a = world.ue.name(L"A");
	const ue::FName b = world.ue.name(L"B");
	const ue::FName c = world.ue.name(L"C");
	fake.put(0, c, 3);
	fake.put(1, b, 2);
	fake.put(2, a, 1);
	fake.free(1);
	const auto pairs = map->pairs(holder);
	REQUIRE(pairs.size() == 2);
	CHECK(pairs[0].first == c);
	CHECK(pairs[0].second == fake.slot(0) + value_offset);
	CHECK(pairs[1].first == a);
	CHECK(read<std::int32_t>(static_cast<std::byte*>(pairs[1].second), 0) == 1);
}

TEST_CASE("find reads the allocation bits from their own buffer past 128 slots", "[ue][maps]")
{
	World world;
	ue::UObject* holder = world.ue.instance(world.klass, L"Holder_0");
	const auto map = ue::maps::Map::of<std::int32_t>(world.property(L"Counts"));
	REQUIRE(map);
	FakeMap fake(holder, 160);
	for (std::int32_t i = 0; i < 140; ++i)
	{
		fake.put(i, world.ue.name(L"Slot", i + 1), i);
	}
	const void* found = map->find(holder, world.ue.name(L"Slot", 136));
	REQUIRE(found != nullptr);
	CHECK(found == fake.slot(135) + value_offset);
	fake.free(135);
	CHECK(map->find(holder, world.ue.name(L"Slot", 136)) == nullptr);
	CHECK(map->count(holder) == 139);
}

TEST_CASE("add hands the engine the map, its property and the pair", "[ue][maps]")
{
	World world;
	ue::UObject* holder = world.ue.instance(world.klass, L"Holder_0");
	const auto map = ue::maps::Map::of<std::int32_t>(world.property(L"Counts"));
	REQUIRE(map);
	FakeMap fake(holder, 8);
	const ue::FName a = world.ue.name(L"A");
	const std::int32_t five = 5;

	ue::maps::detail::set_add(nullptr);
	CHECK_FALSE(ue::maps::is_ready());
	CHECK_FALSE(map->add(holder, a, &five));

	const FakeEngine engine(fake);
	CHECK(ue::maps::is_ready());
	CHECK(map->add(holder, a, &five));
	REQUIRE(g_calls.size() == 1);
	CHECK(g_calls[0].map == fake.header());
	CHECK(g_calls[0].property == world.counts);
	CHECK(same(g_calls[0].key, bytes(a)));
	CHECK(g_calls[0].value == 5);
	REQUIRE(map->find(holder, a) != nullptr);
	CHECK(read<std::int32_t>(static_cast<std::byte*>(map->find(holder, a)), 0) == 5);

	const std::int32_t seven = 7;
	CHECK(map->add(holder, a, &seven));
	CHECK(read<std::int32_t>(static_cast<std::byte*>(map->find(holder, a)), 0) == 7);
	CHECK(map->count(holder) == 1);
	CHECK_FALSE(map->add(nullptr, a, &seven));
	CHECK_FALSE(map->add(holder, a, nullptr));
	CHECK(g_calls.size() == 2);
}

TEST_CASE("add hands the engine a struct value with the caller's array, which the engine copies", "[ue][maps]")
{
	World world;
	auto& ue = world.ue;
	// UnlockedSpawnPoints' value: a level's name, then its rest points' tags, each a name
	ue::UClass* level_data = ue.make_class(L"S_LevelSpawnPointsData", ue.package(L"/Game/Data"));
	ue.add_map_property(world.klass, L"Levels", 0x90, ue.make_property(L"NameProperty", 0, 8),
		ue.make_property(L"StructProperty", 8, 0x18, reinterpret_cast<ue::UObject*>(level_data)), 8, 0x28);
	const ue::TypeSpec level_spec{ ue::TypeKind::structure, 0x18, false, L"S_LevelSpawnPointsData" };
	const auto map = ue::maps::Map::of(world.property(L"Levels"), level_spec);
	REQUIRE(map);
	CHECK_FALSE(ue::maps::Map::of(
		world.property(L"Levels"), ue::TypeSpec{ ue::TypeKind::structure, 0x18, false, L"S_MerchantSaveData" }));

	struct Engine
	{
		Engine()
		{
			g_levels.clear();
			ue::maps::detail::set_add(&copy_level);
		}
		Engine(const Engine&) = delete;
		Engine& operator=(const Engine&) = delete;
		~Engine()
		{
			ue::maps::detail::set_add(nullptr);
		}
	};
	const Engine engine;
	ue::UObject* holder = ue.instance(world.klass, L"Holder_0");
	const ue::FName lumiere = ue.name(L"Lumiere");
	const std::vector<ue::FName> expected{ ue.name(L"SpawnPoint.Square"), ue.name(L"SpawnPoint.Harbour") };
	std::vector<ue::FName> tags = expected;
	std::array<std::byte, 0x18> value{};
	write(value.data(), 0, lumiere);
	write(value.data(), sizeof(ue::FName), ue::ArrayHeader{ tags.data(), 2, 2 });
	CHECK(map->add(holder, lumiere, value.data()));
	// The caller's buffer is its own again once the call returns
	tags.assign(2, ue::FName{});
	REQUIRE(g_levels.size() == 1);
	CHECK(g_levels[0].key == lumiere);
	CHECK(g_levels[0].level == lumiere);
	CHECK(g_levels[0].tags == expected);
}

TEST_CASE("A map is taken with its key type, when its keys can be found by their bytes", "[ue][maps]")
{
	World world;
	auto& ue = world.ue;
	ue::UObject* core = ue.package(L"/Script/CoreUObject");
	auto* guid_struct = reinterpret_cast<ue::UObject*>(ue.make_class(L"Guid", core));
	auto* vector_struct = reinterpret_cast<ue::UObject*>(ue.make_class(L"Vector", core));
	ue.add_map_property(world.klass, L"Dialogues", 0x90, ue.make_property(L"StructProperty", 0, 16, guid_struct),
		ue.make_property(L"IntProperty", 16, 4), 16, 0x1C);
	ue.add_map_property(world.klass, L"Levels", 0xE0, ue.make_property(L"EnumProperty", 0, 1),
		ue.make_property(L"IntProperty", 4, 4), 4, 0x10);
	ue.add_map_property(world.klass, L"Points", 0x130, ue.make_property(L"ByteProperty", 0, 1),
		ue.make_property(L"IntProperty", 4, 4), 4, 0x10);
	ue.add_map_property(world.klass, L"ByScale", 0x180, ue.make_property(L"FloatProperty", 0, 4),
		ue.make_property(L"IntProperty", 4, 4), 4, 0x10);
	ue.add_map_property(world.klass, L"ByPlace", 0x1D0, ue.make_property(L"StructProperty", 0, 24, vector_struct),
		ue.make_property(L"IntProperty", 24, 4), 24, 0x24);

	constexpr ue::TypeSpec int32 = ue::type_spec<std::int32_t>();
	CHECK(ue::maps::Map::of(world.property(L"Dialogues"), ue::maps::guid_key, int32));
	CHECK(ue::maps::Map::of(world.property(L"Levels"), ue::maps::byte_enum_key, int32));
	CHECK(ue::maps::Map::of(world.property(L"Points"), ue::maps::byte_enum_key, int32));
	CHECK(ue::maps::Map::of<std::uint8_t, std::int32_t>(world.property(L"Points")));
	CHECK(ue::maps::Map::of<ue::FName, std::int32_t>(world.property(L"Counts")));

	// A key of another type
	CHECK_FALSE(ue::maps::Map::of<std::int32_t>(world.property(L"Dialogues")));
	CHECK_FALSE(ue::maps::Map::of(world.property(L"Counts"), ue::maps::guid_key, int32));
	CHECK_FALSE(ue::maps::Map::of(world.property(L"Dialogues"), ue::maps::byte_enum_key, int32));
	// Keys whose equal values can differ in their bytes
	CHECK_FALSE(ue::maps::Map::of<float, std::int32_t>(world.property(L"ByScale")));
	CHECK_FALSE(ue::maps::Map::of(
		world.property(L"ByPlace"), ue::TypeSpec{ ue::TypeKind::structure, 24, false, L"Vector" }, int32));
}

TEST_CASE("A map taken as its property declares it adds and walks a struct key it does not find", "[ue][maps]")
{
	World world;
	auto& ue = world.ue;
	// EquippedItemsPerSlot: FFEquipmentSlot {E_jRPG_ItemType, three bytes of padding, int32} to an item's name
	auto* slot_struct = reinterpret_cast<ue::UObject*>(ue.make_class(L"FEquipmentSlot", ue.package(L"/Game/Items")));
	ue.add_map_property(world.klass, L"EquippedItemsPerSlot", 0x90,
		ue.make_property(L"StructProperty", 0, 8, slot_struct), ue.make_property(L"IntProperty", 8, 4), 8, 0x18);
	ue::UObject* holder = ue.instance(world.klass, L"Holder_0");
	CHECK_FALSE(ue::maps::Map::of(world.property(L"EquippedItemsPerSlot"),
		ue::TypeSpec{ ue::TypeKind::structure, 8, false, L"FEquipmentSlot" }, ue::type_spec<std::int32_t>()));
	const auto map = ue::maps::Map::declared(world.property(L"EquippedItemsPerSlot"));
	REQUIRE(map);
	CHECK(map->key().class_name == L"StructProperty");
	CHECK(map->value().class_name == L"IntProperty");
	CHECK_FALSE(ue::maps::Map::declared(world.property(L"Plain_does_not_exist")));

	FakeMap fake(holder, 8, PairLayout{ 8, 8, 0x18 }, 0x90);
	const FakeEngine engine(fake);
	std::array<std::byte, 8> weapon{};
	weapon[0] = std::byte{ 2 };
	const std::int32_t item = 7;
	CHECK(map->add(holder, weapon, &item));
	REQUIRE(g_calls.size() == 1);
	CHECK(same(g_calls[0].key, weapon));
	const auto entries = map->entries(holder);
	REQUIRE(entries.size() == 1);
	CHECK(same(entries[0].first, weapon));
	CHECK(read<std::int32_t>(static_cast<std::byte*>(entries[0].second), 0) == 7);
	// Padding the engine does not compare could tell equal keys apart
	CHECK(map->find(holder, weapon) == nullptr);
	// A name key declared is found as with of()
	const auto counts = ue::maps::Map::declared(world.property(L"Counts"));
	REQUIRE(counts);
	FakeMap names(holder, 8);
	names.put(0, ue.name(L"A"), 1);
	CHECK(counts->find(holder, ue.name(L"A")) != nullptr);
}

TEST_CASE("find, entries and add take a GUID key's bytes", "[ue][maps]")
{
	World world;
	auto& ue = world.ue;
	auto* guid_struct = reinterpret_cast<ue::UObject*>(ue.make_class(L"Guid", ue.package(L"/Script/CoreUObject")));
	void* dialogues = ue.add_map_property(world.klass, L"Dialogues", 0x90,
		ue.make_property(L"StructProperty", 0, 16, guid_struct), ue.make_property(L"IntProperty", 16, 4), 16, 0x1C);
	ue::UObject* holder = ue.instance(world.klass, L"Holder_0");
	const auto map = ue::maps::Map::of(world.property(L"Dialogues"), ue::maps::guid_key, ue::type_spec<std::int32_t>());
	REQUIRE(map);

	FakeMap fake(holder, 8, guid_pairs, 0x90);
	const Guid one = guid(0x10);
	const Guid two = guid(0x20);
	fake.put(0, one, 1);
	fake.put(1, two, 2);

	void* found = map->find(holder, two);
	REQUIRE(found != nullptr);
	CHECK(found == fake.slot(1) + guid_pairs.value_offset);
	CHECK(read<std::int32_t>(static_cast<std::byte*>(found), 0) == 2);
	CHECK(map->find(holder, guid(0x30)) == nullptr);
	// A key of another size, or a name, is not this map's
	CHECK(map->find(holder, std::span(one).first(15)) == nullptr);
	CHECK(map->find(holder, ue.name(L"A")) == nullptr);
	CHECK(map->pairs(holder).empty());

	const auto entries = map->entries(holder);
	REQUIRE(entries.size() == 2);
	CHECK(entries[0].first.data() == fake.slot(0));
	CHECK(same(entries[0].first, one));
	CHECK(same(entries[1].first, two));
	CHECK(entries[1].second == fake.slot(1) + guid_pairs.value_offset);

	const FakeEngine engine(fake);
	const Guid three = guid(0x30);
	const std::int32_t seven = 7;
	CHECK(map->add(holder, three, &seven));
	REQUIRE(g_calls.size() == 1);
	CHECK(g_calls[0].property == dialogues);
	CHECK(same(g_calls[0].key, three));
	REQUIRE(map->find(holder, three) != nullptr);
	CHECK(read<std::int32_t>(static_cast<std::byte*>(map->find(holder, three)), 0) == 7);
	CHECK_FALSE(map->add(holder, std::span(three).first(8), &seven));
	CHECK_FALSE(map->add(holder, ue.name(L"A"), &seven));
	CHECK(g_calls.size() == 1);
	CHECK(map->count(holder) == 3);
}

TEST_CASE("A one-byte enum key is found and added by its byte alone", "[ue][maps]")
{
	World world;
	auto& ue = world.ue;
	void* levels = ue.add_map_property(world.klass, L"Levels", 0xE0, ue.make_property(L"EnumProperty", 0, 1),
		ue.make_property(L"IntProperty", 4, 4), 4, 0x10);
	ue::UObject* holder = ue.instance(world.klass, L"Holder_0");
	const auto map
		= ue::maps::Map::of(world.property(L"Levels"), ue::maps::byte_enum_key, ue::type_spec<std::int32_t>());
	REQUIRE(map);

	FakeMap fake(holder, 8, byte_pairs, 0xE0);
	const std::uint8_t two = 2;
	const std::uint8_t five = 5;
	fake.put(0, bytes(two), 1);
	fake.put(1, bytes(five), 3);
	// The bytes between the key and the value are the pair's padding, whatever the engine left there
	const_cast<std::byte*>(fake.slot(1))[1] = std::byte{ 0xCD };

	void* found = map->find(holder, bytes(five));
	REQUIRE(found != nullptr);
	CHECK(read<std::int32_t>(static_cast<std::byte*>(found), 0) == 3);
	CHECK(map->find(holder, bytes(std::uint8_t{ 4 })) == nullptr);
	CHECK(map->find(holder, bytes(std::int32_t{ 5 })) == nullptr);

	const FakeEngine engine(fake);
	const std::uint8_t six = 6;
	const std::int32_t level = 4;
	CHECK(map->add(holder, bytes(six), &level));
	REQUIRE(g_calls.size() == 1);
	CHECK(g_calls[0].property == levels);
	CHECK(same(g_calls[0].key, bytes(six)));
	CHECK(map->count(holder) == 3);
	REQUIRE(map->find(holder, bytes(six)) != nullptr);
	CHECK(read<std::int32_t>(static_cast<std::byte*>(map->find(holder, bytes(six))), 0) == 4);
}
