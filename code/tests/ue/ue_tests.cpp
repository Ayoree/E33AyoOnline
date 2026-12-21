#include "synthetic_ue.hpp"

#include <e33/ue/call.hpp>
#include <e33/ue/fname.hpp>
#include <e33/ue/frame.hpp>
#include <e33/ue/hooks.hpp>
#include <e33/ue/memory.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>
#include <e33/ue/runtime.hpp>

#include <e33/core/perf.hpp>
#include <e33/core/text.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace e33;
using namespace std::chrono_literals;
using e33::tests::SyntheticUe;

namespace
{

// Points the layer at a freshly built world for one test case.
struct World
{
	SyntheticUe ue;
	World()
	{
		e33::ue::names::init(ue.pool());
		e33::ue::objects::init(ue.array());
	}
};

// The engine heap for one test case, counting what is freed.
struct Heap
{
	static inline int frees = 0;
	static void* __fastcall allocate(std::size_t size, std::uint32_t)
	{
		return std::malloc(size);
	}
	static void __fastcall release(void* pointer)
	{
		++frees;
		std::free(pointer);
	}
	Heap()
	{
		frees = 0;
		e33::ue::memory::init(reinterpret_cast<void*>(&allocate), reinterpret_cast<void*>(&release));
	}
	~Heap()
	{
		e33::ue::memory::init(nullptr, nullptr);
	}
	Heap(const Heap&) = delete;
	Heap& operator=(const Heap&) = delete;
};

// Busy for at least `time`, so a span measures something on a coarse clock
void spin(std::chrono::nanoseconds time)
{
	const core::perf::Clock::time_point until = core::perf::Clock::now() + time;
	while (core::perf::Clock::now() < until)
	{
	}
}

} // namespace

// A struct trait so Property<FVectorLike> resolves to StructProperty "Vector"
struct FVectorLike
{
	float x, y, z;
};
template<> struct e33::ue::struct_name<FVectorLike>
{
	static constexpr std::wstring_view value = L"Vector";
};

TEST_CASE("Names decode, with the instance number suffix", "[ue][names]")
{
	World world;
	const ue::FName actor = world.ue.name(L"Actor");
	CHECK(ue::names::to_string(actor) == L"Actor");
	CHECK(ue::names::to_string(world.ue.name(L"Acquire Targets")) == L"Acquire Targets");
	CHECK(ue::names::to_string({ actor.comparison_index, 3 }) == L"Actor_2");
	CHECK(ue::names::to_string({}) == L"None");
	// A block past the pool's table is no name
	CHECK(ue::names::to_string({ 1 << 29, 0 }).empty());
}

TEST_CASE("Names compare in place, without case, as to_string gives them", "[ue][names]")
{
	World world;
	const ue::FName actor = world.ue.name(L"Actor");
	CHECK(ue::names::equal(actor, L"Actor"));
	CHECK(ue::names::equal(actor, L"aCTOR"));
	CHECK_FALSE(ue::names::equal(actor, L"Acto"));
	CHECK_FALSE(ue::names::equal(actor, L"Actors"));
	CHECK(ue::names::equal({ actor.comparison_index, 3 }, L"Actor_2"));
	CHECK(ue::names::equal({ actor.comparison_index, 11 }, L"ACTOR_10"));
	CHECK_FALSE(ue::names::equal({ actor.comparison_index, 3 }, L"Actor"));
	CHECK_FALSE(ue::names::equal({ actor.comparison_index, 3 }, L"Actor_3"));
	CHECK_FALSE(ue::names::equal(actor, L"Actor_0"));
	CHECK_FALSE(ue::names::equal({ 1 << 29, 0 }, L""));
}

TEST_CASE("The object array is walked and read", "[ue][objects]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Script/CoreUObject");
	ue::UClass* object_class = world.ue.make_class(L"Object", package);
	ue::UClass* actor_class = world.ue.make_class(L"Actor", package, object_class);

	CHECK(ue::objects::num() == 6); // 3 meta classes from the builder, then package + two classes
	CHECK(ue::objects::name_of(package) == world.ue.name(L"/Script/CoreUObject"));
	CHECK(ue::objects::class_of(reinterpret_cast<ue::UObject*>(actor_class)) != nullptr);
	CHECK(ue::objects::outer_of(reinterpret_cast<ue::UObject*>(actor_class)) == package);
	CHECK(ue::objects::super_struct(reinterpret_cast<ue::UStruct*>(actor_class))
		  == reinterpret_cast<ue::UStruct*>(object_class));
	CHECK(ue::objects::super_struct(reinterpret_cast<ue::UStruct*>(object_class)) == nullptr);
	CHECK_FALSE(ue::objects::is_garbage(package));
}

TEST_CASE("A class default object and an archetype are templates, an instance is not", "[ue][objects]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Characters/Heros/Camps/BP_Character_Camp_Maelle");
	ue::UClass* klass = world.ue.make_class(L"BP_CinematicCharacterSkinComponent_C", package);
	ue::UObject* defaults = world.ue.instance(klass, L"Default__BP_CinematicCharacterSkinComponent_C");
	ue::UObject* component_template = world.ue.instance(klass, L"BP_CinematicCharacterSkinComponent_GEN_VARIABLE");
	ue::UObject* placed = world.ue.instance(klass, L"BP_CinematicCharacterSkinComponent");
	world.ue.add_flags(defaults, ue::layout::object_flag_class_default);
	world.ue.add_flags(component_template, ue::layout::object_flag_archetype);
	// A placed actor's component was loaded from its level's package
	world.ue.add_flags(placed, ue::layout::object_flag_was_loaded);

	CHECK(ue::objects::is_template(defaults));
	CHECK(ue::objects::is_template(component_template));
	CHECK_FALSE(ue::objects::is_template(placed));
	CHECK_FALSE(ue::objects::is_template(nullptr));
}

TEST_CASE("find_object resolves a full path and caches it", "[ue][objects]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/UI/WBP_PauseMenu");
	ue::UClass* widget = world.ue.make_class(L"WBP_PauseMenu_C", package);

	CHECK(
		ue::objects::find_object(L"/Game/UI/WBP_PauseMenu.WBP_PauseMenu_C") == reinterpret_cast<ue::UObject*>(widget));
	// Case-insensitive, and ':' separates a function the same as '.'
	CHECK(
		ue::objects::find_object(L"/game/ui/wbp_pausemenu.wbp_pausemenu_c") == reinterpret_cast<ue::UObject*>(widget));
	CHECK(ue::objects::find_object(L"/Game/UI/WBP_PauseMenu.Missing") == nullptr);
	CHECK(ue::objects::path_of(reinterpret_cast<ue::UObject*>(widget)) == L"/Game/UI/WBP_PauseMenu.WBP_PauseMenu_C");

	// An instance number is part of the name, as the engine prints it
	ue::UObject* chest = world.ue.instance(widget, L"Chest");
	world.ue.set_name(chest, world.ue.name(L"Chest", 4));
	CHECK(ue::objects::find_object(L"Chest_3") == chest);
	CHECK(ue::objects::find_object(L"Chest") == nullptr);
}

TEST_CASE("A weak reference dies with its object", "[ue][objects]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Thing");
	ue::UClass* klass = world.ue.make_class(L"Thing_C", package);
	ue::UObject* object = world.ue.instance(klass, L"ThingInstance");

	ue::Weak weak = ue::Weak::from(object);
	CHECK(weak.get() == object);
	CHECK(weak.valid());

	SECTION("the slot is cleared")
	{
		world.ue.clear_slot(ue::objects::index_of(object));
		CHECK(weak.get() == nullptr);
	}
	SECTION("the serial number changed (the slot was reused)")
	{
		world.ue.bump_serial(ue::objects::index_of(object));
		CHECK(weak.get() == nullptr);
	}
	SECTION("the object became garbage")
	{
		world.ue.mark_garbage(object);
		CHECK(weak.get() == nullptr);
	}
}

TEST_CASE(
	"An object a collection marked unreachable is gone to the layer, as the engine reads the mark", "[ue][objects]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Characters/Verso/BP_Verso_Companion");
	ue::UClass* klass = world.ue.make_class(L"BP_Verso_Companion_C", package);
	auto* object = reinterpret_cast<ue::UObject*>(klass);
	constexpr std::wstring_view path = L"/Game/Characters/Verso/BP_Verso_Companion.BP_Verso_Companion_C";
	// GUnreachableObjectFlag: one of the three reachability bits, swapped at each collection's end
	std::int32_t unreachable = 1 << 1;
	ue::objects::init_collector(&unreachable);

	const ue::Weak weak = ue::Weak::from(object);
	REQUIRE(ue::objects::find_object(path) == object); // cached from here on
	world.ue.add_item_flags(object, 1 << 1);

	CHECK(ue::objects::is_garbage(object));
	CHECK(weak.get() == nullptr);
	CHECK(ue::objects::find_object(path) == nullptr);
	{
		const ue::Rooted rooted(object);
		CHECK(rooted.get() == nullptr);
		CHECK_FALSE(ue::objects::is_rooted(object));
	}

	SECTION("the bit is another reachability state's once the collector swaps the flag's value")
	{
		unreachable = 1 << 2;
		CHECK_FALSE(ue::objects::is_garbage(object));
		CHECK(weak.get() == object);
		CHECK(ue::objects::find_object(path) == object);
	}
	SECTION("without the collector's flag the mark is not seen")
	{
		ue::objects::init_collector(nullptr);
		CHECK_FALSE(ue::objects::is_garbage(object));
		CHECK(ue::objects::find_object(path) == object);
	}
	SECTION("a new load of the class is found in its place")
	{
		ue::UObject* reloaded_package = world.ue.package(L"/Game/Characters/Verso/BP_Verso_Companion");
		ue::UClass* reloaded = world.ue.make_class(L"BP_Verso_Companion_C", reloaded_package);
		CHECK(ue::objects::find_object(path) == reinterpret_cast<ue::UObject*>(reloaded));
	}
	ue::objects::init_collector(nullptr);
}

TEST_CASE("A rooted reference keeps its object in the root set while it holds it", "[ue][objects]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Thing");
	ue::UClass* klass = world.ue.make_class(L"Thing_C", package);
	ue::UObject* object = world.ue.instance(klass, L"ThingInstance");

	SECTION("rooted while held, moved along, released at the end")
	{
		{
			ue::Rooted rooted(object);
			CHECK(rooted.get() == object);
			CHECK(ue::objects::is_rooted(object));
			ue::Rooted moved = std::move(rooted);
			CHECK(moved.get() == object);
			CHECK(ue::objects::is_rooted(object));
			rooted = ue::Rooted(object);
			moved = {};
			CHECK(ue::objects::is_rooted(object)); // the other holder keeps it
		}
		CHECK_FALSE(ue::objects::is_rooted(object));
		CHECK_FALSE(ue::objects::is_garbage(object));
	}
	SECTION("one already in the root set stays there")
	{
		ue::objects::add_to_root(object);
		{
			ue::Rooted rooted(object);
		}
		CHECK(ue::objects::is_rooted(object));
		ue::objects::remove_from_root(object);
		CHECK_FALSE(ue::objects::is_rooted(object));
	}
}

TEST_CASE("Properties are found along the super chain with type checks", "[ue][reflection]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Thing");
	ue::UClass* base = world.ue.make_class(L"Base_C", package);
	ue::UClass* derived = world.ue.make_class(L"Thing_C", package, base);
	world.ue.add_property(base, L"Health", L"FloatProperty", 0x40, 4);
	world.ue.add_property(derived, L"Count", L"IntProperty", 0x44, 4);
	world.ue.add_property(derived, L"Dead", L"BoolProperty", 0x48, 1, 0, 0x02);

	using e33::ue::reflection::find_property;
	CHECK(find_property(reinterpret_cast<ue::UStruct*>(derived), L"Count").class_name == L"IntProperty");
	// inherited from the base
	CHECK(find_property(reinterpret_cast<ue::UStruct*>(derived), L"Health").offset == 0x40);
	CHECK_FALSE(find_property(reinterpret_cast<ue::UStruct*>(derived), L"Missing"));
	// Names compare without case, as the engine's do
	CHECK(find_property(reinterpret_cast<ue::UStruct*>(derived), L"count").offset == 0x44);
	CHECK(e33::ue::reflection::find_property_prefix(reinterpret_cast<ue::UStruct*>(derived), L"HEAL").offset == 0x40);

	const auto dead = find_property(reinterpret_cast<ue::UStruct*>(derived), L"Dead");
	CHECK(dead.bool_mask == 0x02);
}

TEST_CASE("The type table matches C++ types to property classes", "[ue][reflection]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Thing");
	ue::UClass* klass = world.ue.make_class(L"Thing_C", package);
	ue::UObject* vector_struct
		= reinterpret_cast<ue::UObject*>(world.ue.make_class(L"Vector", package)); // stands in for a UScriptStruct

	world.ue.add_property(klass, L"I", L"IntProperty", 0x40, 4);
	world.ue.add_property(klass, L"U8", L"ByteProperty", 0x44, 1);
	world.ue.add_property(klass, L"F", L"FloatProperty", 0x48, 4);
	world.ue.add_property(klass, L"N", L"NameProperty", 0x50, 8);
	world.ue.add_property(klass, L"B", L"BoolProperty", 0x58, 1, 0, 0x01);
	world.ue.add_property(klass, L"V", L"StructProperty", 0x60, 12, 0, 0, vector_struct);

	using e33::ue::reflection::find_property;
	using e33::ue::reflection::type_matches;
	const auto* s = reinterpret_cast<ue::UStruct*>(klass);
	CHECK(type_matches(find_property(s, L"I"), e33::ue::type_spec<std::int32_t>()));
	CHECK_FALSE(type_matches(find_property(s, L"I"), e33::ue::type_spec<float>()));
	CHECK(type_matches(find_property(s, L"U8"), e33::ue::type_spec<std::uint8_t>()));
	CHECK(type_matches(find_property(s, L"F"), e33::ue::type_spec<float>()));
	CHECK(type_matches(find_property(s, L"N"), e33::ue::type_spec<ue::FName>()));
	CHECK(type_matches(find_property(s, L"B"), e33::ue::type_spec<bool>()));
	CHECK(type_matches(find_property(s, L"V"), e33::ue::type_spec<FVectorLike>()));
	// A struct of the wrong name does not match
	world.ue.add_property(klass, L"W", L"StructProperty", 0x70, 12, 0, 0,
		reinterpret_cast<ue::UObject*>(world.ue.make_class(L"Rotator", package)));
	CHECK_FALSE(type_matches(find_property(s, L"W"), e33::ue::type_spec<FVectorLike>()));
}

TEST_CASE("Property<T> reads and writes an instance", "[ue][reflection]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Thing");
	ue::UClass* klass = world.ue.make_class(L"Thing_C", package);
	world.ue.add_property(klass, L"Count", L"IntProperty", 0x40, 4);
	world.ue.add_property(klass, L"Dead", L"BoolProperty", 0x44, 1, 0, 0x04);
	ue::UObject* object = world.ue.instance(klass, L"ThingInstance");

	const auto count = ue::Property<std::int32_t>::resolve(L"/Game/Thing.Thing_C", L"Count");
	REQUIRE(count);
	count->set(object, 42);
	CHECK(count->get(object) == 42);

	const auto dead = ue::Property<bool>::resolve(L"/Game/Thing.Thing_C", L"Dead");
	REQUIRE(dead);
	CHECK_FALSE(dead->get(object));
	dead->set(object, true);
	CHECK(dead->get(object));
	count->set(object, 7);
	CHECK(dead->get(object)); // the bool bit did not disturb the neighbouring int

	CHECK_FALSE(ue::Property<float>::resolve(L"/Game/Thing.Thing_C", L"Count"));
	CHECK_FALSE(ue::Property<std::int32_t>::resolve(L"/Game/Thing.Thing_C", L"Missing"));
}

TEST_CASE("find_function walks the chain and ignores non-functions", "[ue][reflection]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Thing");
	ue::UClass* base = world.ue.make_class(L"Base_C", package);
	ue::UClass* derived = world.ue.make_class(L"Thing_C", package, base);
	world.ue.make_function(base, L"BaseEvent");
	world.ue.make_function(derived, L"Acquire Targets");

	CHECK(e33::ue::reflection::find_function(derived, L"Acquire Targets") != nullptr);
	CHECK(e33::ue::reflection::find_function(derived, L"BaseEvent") != nullptr); // inherited
	CHECK(e33::ue::reflection::find_function(derived, L"Nope") == nullptr);
	CHECK(e33::ue::reflection::find_function(derived, L"acquire targets") != nullptr);
}

TEST_CASE("A whole-class hook applies to the class's functions and its subclasses'", "[ue][hooks]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Thing");
	ue::UClass* base = world.ue.make_class(L"Director", package);
	ue::UClass* derived = world.ue.make_class(L"SEQ_Thing_DirectorBP_C", package, base);
	ue::UClass* other = world.ue.make_class(L"Other_C", package);
	ue::UObject* event = world.ue.make_function(derived, L"Thing_Event_0");
	ue::UObject* stranger = world.ue.make_function(other, L"Thing_Event_0");

	using e33::ue::hooks::detail::applies;
	const ue::Options whole{ .whole_class = true, .name_suffixes = {}, .name_prefixes = {} };
	CHECK(applies(L"/Game/Thing.Director", whole, event));
	CHECK(applies(L"/game/thing.seq_thing_directorbp_c", whole, event));
	CHECK_FALSE(applies(L"/Game/Thing.Director", whole, stranger));
	CHECK_FALSE(applies(L"/Game/Thing.Director", {}, event));
	CHECK(applies(L"/Game/Thing.SEQ_Thing_DirectorBP_C:Thing_Event_0", {}, event));

	// Limited by name: only the functions with these endings
	ue::UObject* finished = world.ue.make_function(derived, L"Timeline_Mortar__FinishedFunc");
	const ue::Options timelines{
		.whole_class = true, .name_suffixes = { L"__EventFunc", L"__finishedfunc" }, .name_prefixes = {}
	};
	CHECK(applies(L"/Game/Thing.Director", timelines, finished));
	CHECK_FALSE(applies(L"/Game/Thing.Director", timelines, event));
	// Or with these beginnings
	ue::UObject* ubergraph = world.ue.make_function(derived, L"ExecuteUbergraph_SEQ_Thing_DirectorBP");
	const ue::Options graphs{ .whole_class = true, .name_suffixes = {}, .name_prefixes = { L"executeubergraph_" } };
	CHECK(applies(L"/Game/Thing.Director", graphs, ubergraph));
	CHECK_FALSE(applies(L"/Game/Thing.Director", graphs, finished));
}

TEST_CASE("A hook decided for a function's address holds while the function there has the same path", "[ue][hooks]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Thing");
	ue::UClass* klass = world.ue.make_class(L"Thing_C", package);
	ue::UObject* function = world.ue.make_function(klass, L"Hit");
	auto hook = ue::hooks::add(L"/Game/Thing.Thing_C:Hit", [](ue::Call&) {}, {}, {});
	REQUIRE(hook);

	using e33::ue::hooks::detail::script_hooks;
	CHECK(script_hooks(function) == 1);
	// Collected, and another function took the address
	world.ue.set_name(function, world.ue.name(L"Miss"));
	CHECK(script_hooks(function) == 0);
	// The same function loaded again there
	world.ue.set_name(function, world.ue.name(L"Hit"));
	CHECK(script_hooks(function) == 1);
}

TEST_CASE("Path and whole-class hooks run in the order they were added, decided again as hooks change", "[ue][hooks]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Order");
	ue::UClass* base = world.ue.make_class(L"Base_C", package);
	ue::UClass* derived = world.ue.make_class(L"Derived_C", package, base);
	ue::UClass* other = world.ue.make_class(L"Other_C", package);
	ue::UObject* hit = world.ue.make_function(derived, L"Hit");
	ue::UObject* other_hit = world.ue.make_function(other, L"Hit");
	std::array<std::byte, 0x100> hit_frame{};
	std::memcpy(hit_frame.data() + ue::layout::fframe::node, &hit, sizeof hit);
	std::vector<int> ran;
	const auto add = [&](std::wstring_view path, int mark, bool whole_class, std::vector<std::wstring> suffixes = {})
	{
		auto hook = ue::hooks::add(path,
			[&ran, mark](ue::Call&)
			{
				ran.push_back(mark);
			},
			{},
			{ .game_thread_only = false,
				.whole_class = whole_class,
				.name_suffixes = std::move(suffixes),
				.name_prefixes = {} });
		REQUIRE(hook);
		return std::move(*hook);
	};
	ue::Handle on_base = add(L"/Game/Order.Base_C", 1, true);
	const ue::Handle on_hit = add(L"/Game/Order.Derived_C:Hit", 2, false);
	const ue::Handle on_derived = add(L"/Game/Order.Derived_C", 3, true, { L"hit" });
	const ue::Handle on_other = add(L"/Game/Order.Other_C:Hit", 4, false);
	const ue::Handle elsewhere = add(L"/Game/Order.Derived_C", 5, true, { L"Miss" });

	using e33::ue::hooks::detail::script_hooks;
	ue::hooks::detail::dispatch_script(&ran, hit_frame.data(), nullptr, [] {});
	CHECK(ran == std::vector{ 1, 2, 3 });
	CHECK(script_hooks(other_hit) == 1);

	// A hook added after the decisions on a super class applies too, and a removed one no longer
	const ue::Handle later = add(L"/Game/Order.Base_C", 6, true);
	on_base.reset();
	ran.clear();
	ue::hooks::detail::dispatch_script(&ran, hit_frame.data(), nullptr, [] {});
	CHECK(ran == std::vector{ 2, 3, 6 });
	CHECK(script_hooks(other_hit) == 1);
}

namespace
{

std::thread g_adder;
std::optional<ue::Handle> g_added;
std::atomic<bool> g_add_done{ false };

// Adds a hook on another thread while a decision is made, and gives it time to get ahead of the decision's keeping
void add_while_deciding()
{
	ue::hooks::detail::on_decided(nullptr);
	g_adder = std::thread(
		[]
		{
			if (auto hook = ue::hooks::add(L"/Game/Race.Race_C:Hit", [](ue::Call&) {}, {}, {}))
			{
				g_added = std::move(*hook);
			}
			g_add_done = true;
		});
	const auto until = std::chrono::steady_clock::now() + 100ms;
	while (!g_add_done && std::chrono::steady_clock::now() < until)
	{
		std::this_thread::yield();
	}
}

} // namespace

TEST_CASE("A decision made while a hook is added is not kept over the hook", "[ue][hooks]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Race");
	ue::UClass* klass = world.ue.make_class(L"Race_C", package);
	ue::UObject* hit = world.ue.make_function(klass, L"Hit");

	using e33::ue::hooks::detail::script_hooks;
	ue::hooks::detail::on_decided(&add_while_deciding);
	CHECK(script_hooks(hit) == 0);
	g_adder.join();
	REQUIRE(g_added);
	CHECK(script_hooks(hit) == 1);
	g_added.reset();
	g_add_done = false;
}

namespace
{

std::atomic<int> g_native_runs{ 0 };

void __fastcall native_original(void*, void*, void*)
{
	g_native_runs.fetch_add(1);
}

} // namespace

TEST_CASE("A native hook runs on the game thread, and on another only when it may", "[ue][hooks]")
{
	World world;
	ue::UClass* klass = world.ue.make_class(L"NativeMath", world.ue.package(L"/Script/NativeHooks"));
	ue::UObject* random = world.ue.make_function(klass, L"Random", ue::layout::func_native);
	using Thunk = void(__fastcall*)(void*, void*, void*);
	const Thunk original = &native_original;
	std::memcpy(reinterpret_cast<std::byte*>(random) + ue::layout::ufunction::func, &original, sizeof original);
	const auto func = [&]
	{
		Thunk thunk = nullptr;
		std::memcpy(&thunk, reinterpret_cast<std::byte*>(random) + ue::layout::ufunction::func, sizeof thunk);
		return thunk;
	};

	std::atomic<int> game_only = 0;
	std::atomic<int> anywhere = 0;
	auto game_hook = ue::hooks::add(L"/Script/NativeHooks.NativeMath:Random",
		[&](ue::Call&)
		{
			++game_only;
		},
		{});
	auto any_hook = ue::hooks::add(L"/Script/NativeHooks.NativeMath:Random",
		[&](ue::Call&)
		{
			++anywhere;
		},
		{}, { .game_thread_only = false, .whole_class = false, .name_suffixes = {}, .name_prefixes = {} });
	REQUIRE(game_hook);
	REQUIRE(any_hook);
	ue::hooks::detail::resolve_pending();
	REQUIRE(func() != original);

	ue::runtime::detail::set_game_thread(true);
	ue::runtime::detail::set_ready(true);
	std::array<std::byte, 0x100> frame{};
	std::memcpy(frame.data() + ue::layout::fframe::node, &random, sizeof random);
	int context = 0;
	const auto call_elsewhere = [&]
	{
		std::thread(
			[&]
			{
				func()(&context, frame.data(), nullptr);
			})
			.join();
	};
	g_native_runs = 0;
	func()(&context, frame.data(), nullptr);
	CHECK(g_native_runs == 1);
	CHECK(game_only == 1);
	CHECK(anywhere == 1);
	call_elsewhere();
	CHECK(g_native_runs == 2);
	CHECK(game_only == 1);
	CHECK(anywhere == 2);

	// With only the game thread's hook left, another thread's call runs the original alone
	any_hook->reset();
	call_elsewhere();
	func()(&context, frame.data(), nullptr);
	CHECK(g_native_runs == 4);
	CHECK(game_only == 2);
	CHECK(anywhere == 2);

	// The last hook gone, the function is the original again
	game_hook->reset();
	CHECK(func() == original);
	ue::runtime::detail::set_ready(false);
	ue::runtime::detail::set_game_thread(false);
}

TEST_CASE("A hook skips only its own calls of its function, not the ones nested in the original", "[ue][hooks]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Thing");
	ue::UClass* klass = world.ue.make_class(L"Thing_C", package);
	ue::UObject* function = world.ue.make_function(klass, L"ExecuteUbergraph_Thing");
	std::array<std::byte, 0x100> frame{};
	std::memcpy(frame.data() + ue::layout::fframe::node, &function, sizeof function);
	int hero = 0;
	int enemy = 0;
	std::vector<const void*> pre;
	std::vector<const void*> post;
	bool call_own = false;
	using e33::ue::hooks::detail::dispatch_script;
	auto hook = ue::hooks::add(
		L"/Game/Thing.Thing_C:ExecuteUbergraph_Thing",
		[&](ue::Call& call)
		{
			pre.push_back(call.object());
			if (std::exchange(call_own, false))
			{
				dispatch_script(&hero, frame.data(), nullptr, [] {});
			}
		},
		[&](ue::Call& call)
		{
			post.push_back(call.object());
		},
		{ .game_thread_only = false, .whole_class = false, .name_suffixes = {}, .name_prefixes = {} });
	REQUIRE(hook);

	// A hero's run of the function enters it on an enemy
	dispatch_script(&hero, frame.data(), nullptr,
		[&]
		{
			dispatch_script(&enemy, frame.data(), nullptr, [] {});
		});
	CHECK(pre == std::vector<const void*>{ &hero, &enemy });
	CHECK(post == std::vector<const void*>{ &enemy, &hero });

	// The hook calls its own function: that call runs without it
	pre.clear();
	post.clear();
	call_own = true;
	dispatch_script(&enemy, frame.data(), nullptr, [] {});
	CHECK(pre == std::vector<const void*>{ &enemy });
	CHECK(post == std::vector<const void*>{ &enemy });
}

TEST_CASE("A hook callback's time counts in its record, and once in the game thread's frame", "[ue][hooks]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Thing");
	ue::UClass* klass = world.ue.make_class(L"Thing_C", package);
	ue::UObject* hit = world.ue.make_function(klass, L"Hit");
	ue::UObject* land = world.ue.make_function(klass, L"Land");
	std::array<std::byte, 0x100> hit_frame{};
	std::memcpy(hit_frame.data() + ue::layout::fframe::node, &hit, sizeof hit);
	std::array<std::byte, 0x100> land_frame{};
	std::memcpy(land_frame.data() + ue::layout::fframe::node, &land, sizeof land);
	int thing = 0;
	using e33::ue::hooks::detail::dispatch_script;
	const ue::Options anywhere{
		.game_thread_only = false, .whole_class = false, .name_suffixes = {}, .name_prefixes = {}
	};
	// Hit's callback runs Land, which is hooked too
	auto hit_hook = ue::hooks::add(
		L"/Game/Thing.Thing_C:Hit",
		[&](ue::Call&)
		{
			spin(50us);
			dispatch_script(&thing, land_frame.data(), nullptr, [] {});
		},
		{}, anywhere);
	auto land_hook = ue::hooks::add(
		L"/Game/Thing.Thing_C:Land",
		[](ue::Call&)
		{
			spin(50us);
		},
		{}, anywhere);
	REQUIRE(hit_hook);
	REQUIRE(land_hook);
	const auto time_of = [](std::wstring_view path)
	{
		const std::vector<ue::hooks::Stat> stats = ue::hooks::stats();
		const auto found = std::ranges::find(stats, path, &ue::hooks::Stat::path);
		REQUIRE(found != stats.end());
		return found->time;
	};

	core::perf::Section& hooks = core::perf::section("hooks", core::perf::Kind::total, core::perf::Thread::game);
	const core::perf::Clock::time_point now = core::perf::Clock::now();
	ue::runtime::detail::set_game_thread(true);
	(void)hooks.end_frame(now);
	dispatch_script(&thing, hit_frame.data(), nullptr, [] {});
	const std::chrono::nanoseconds hit_time = time_of(L"/game/thing.thing_c.hit");
	const std::chrono::nanoseconds land_time = time_of(L"/game/thing.thing_c.land");
	CHECK(land_time >= 50us);
	CHECK(hit_time >= 50us + land_time);
	// Land's callback ran inside Hit's: the frame has it once
	CHECK(hooks.end_frame(now) == hit_time);

	// Inside the tick's work, it is the tick's
	{
		const core::perf::Span tick(core::perf::section("ticks", core::perf::Kind::total, core::perf::Thread::game));
		dispatch_script(&thing, land_frame.data(), nullptr, [] {});
	}
	const std::chrono::nanoseconds in_tick = time_of(L"/game/thing.thing_c.land");
	CHECK(in_tick >= land_time + 50us);
	CHECK(hooks.end_frame(now) == 0ns);

	// Off the game thread, its record's alone
	ue::runtime::detail::set_game_thread(false);
	dispatch_script(&thing, land_frame.data(), nullptr, [] {});
	CHECK(time_of(L"/game/thing.thing_c.land") >= in_tick + 50us);
	CHECK(hooks.end_frame(now) == 0ns);
}

TEST_CASE("The dispatcher's frame: its Blueprint calls, a function's first deciding, its longest hooks", "[ue][hooks]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Frame");
	ue::UClass* klass = world.ue.make_class(L"Frame_C", package);
	std::vector<std::array<std::byte, 0x100>> frames;
	for (const wchar_t* name : { L"Plain", L"Short", L"Long", L"Middle", L"Least" })
	{
		ue::UObject* function = world.ue.make_function(klass, name);
		std::memcpy(frames.emplace_back().data() + ue::layout::fframe::node, &function, sizeof function);
	}
	const ue::Options anywhere{
		.game_thread_only = false, .whole_class = false, .name_suffixes = {}, .name_prefixes = {}
	};
	std::vector<ue::Handle> hooks;
	const std::array<std::pair<const wchar_t*, std::chrono::nanoseconds>, 4> waits{ { { L"Short", 300us },
		{ L"Long", 20ms }, { L"Middle", 1ms }, { L"Least", 0us } } };
	for (const auto& [name, wait] : waits)
	{
		auto hook = ue::hooks::add(
			std::wstring(L"/Game/Frame.Frame_C:") + name,
			[wait](ue::Call&)
			{
				spin(wait);
			},
			{}, anywhere);
		REQUIRE(hook);
		hooks.push_back(std::move(*hook));
	}
	int thing = 0;
	const auto run = [&](std::size_t function)
	{
		ue::hooks::detail::dispatch_script(&thing, frames[function].data(), nullptr, [] {});
	};
	ue::runtime::detail::set_game_thread(true);
	ue::hooks::detail::end_frame(nullptr);

	run(0);
	run(0);
	run(1);
	run(2);
	run(3);
	run(3);
	run(4);
	ue::hooks::Frame frame;
	ue::hooks::detail::end_frame(&frame);
	CHECK(frame.script_calls == 7);
	CHECK(frame.decisions == 5);
	// The three longest, the longest first, with their callbacks' runs. Which of the short ones are shown is the
	// clock's: a callback preempted under the tests' parallel load takes a scheduler quantum in.
	REQUIRE(frame.hooks.size() == 3);
	CHECK(std::ranges::is_sorted(frame.hooks, std::ranges::greater{}, &ue::hooks::FrameHook::time));
	for (const ue::hooks::FrameHook& hook : frame.hooks)
	{
		CAPTURE(core::text::to_utf8(hook.path));
		CHECK(hook.calls == (hook.path == L"/game/frame.frame_c.middle" ? 2u : 1u));
	}
	CHECK(std::ranges::any_of(frame.hooks,
		[](const ue::hooks::FrameHook& hook)
		{
			return hook.path == L"/game/frame.frame_c.long" && hook.time >= 20ms;
		}));

	// The next frame starts afresh, its functions decided already; a hook removed since its run is left out
	run(1);
	run(0);
	hooks[0].reset();
	ue::hooks::detail::end_frame(&frame);
	CHECK(frame.script_calls == 2);
	CHECK(frame.decisions == 0);
	CHECK(frame.hooks.empty());

	// Another thread's calls are its own
	std::thread(
		[&]
		{
			run(0);
		})
		.join();
	ue::hooks::detail::end_frame(&frame);
	CHECK(frame.script_calls == 0);
	ue::runtime::detail::set_game_thread(false);
}

TEST_CASE("A slow frame's line names the mod's sections, the dispatcher's calls, the hooks and the log", "[ue][hooks]")
{
	ue::runtime::detail::SlowFrame frame;
	frame.time = 612'340us;
	frame.mod = 14'200us;
	frame.sections = { { "coop.battle", 10'100us }, { "hooks", 3'900us }, { "hooks.decide", 400us } };
	frame.hooks.script_calls = 18'345;
	frame.hooks.decisions = 412;
	frame.hooks.hooks = { { L"/game/a.a_c.hit", 2, 4'100us }, { L"/game/b.b_c.land", 7, 300us } };
	frame.log_lines = 8;
	frame.log_time = 240us;
	CHECK(
		ue::runtime::detail::slow_frame_text(frame)
		== "perf: a slow frame of 612.3 ms: the mod's sections 14.2 ms (coop.battle 10.1, hooks 3.9, hooks.decide "
		   "0.4); 18345 Blueprint calls, 412 of them a function's first; the longest hooks: /game/a.a_c.hit 4.1 ms in "
		   "2 calls, /game/b.b_c.land 0.3 ms in 7 calls; the log 8 lines in 0.2 ms");

	// Nothing of the mod's in it
	ue::runtime::detail::SlowFrame idle;
	idle.time = 80ms;
	CHECK(ue::runtime::detail::slow_frame_text(idle)
		  == "perf: a slow frame of 80.0 ms: the mod's sections 0.0 ms; 0 Blueprint calls, 0 of them a function's "
			 "first; the log 0 lines in 0.0 ms");
}

TEST_CASE("A multicast delegate gives the objects bound to it that are still alive", "[ue][reflection]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Thing");
	ue::UClass* klass = world.ue.make_class(L"Projectile_C", package);
	world.ue.add_property(klass, L"HitEvent", L"MulticastInlineDelegateProperty", 0x100, 16);
	world.ue.add_property(klass, L"Speed", L"FloatProperty", 0x110, 4);
	ue::UObject* projectile = world.ue.instance(klass, L"Projectile_0");
	ue::UObject* enemy = world.ue.instance(klass, L"Enemy_0");
	ue::UObject* gone = world.ue.instance(klass, L"Gone_0");

	// FScriptDelegate {FWeakObjectPtr {index; serial}; FName}
	std::array<std::int32_t, 8> entries{};
	for (std::size_t i = 0; ue::UObject* bound : { enemy, gone })
	{
		const std::uint64_t weak = ue::Weak::from(bound).pack();
		entries[i * 4] = static_cast<std::int32_t>(weak >> 32);
		entries[i * 4 + 1] = static_cast<std::int32_t>(weak & 0xFFFFFFFFu);
		++i;
	}
	const ue::ArrayHeader list{ entries.data(), 2, 2 };
	std::memcpy(reinterpret_cast<std::byte*>(projectile) + 0x100, &list, sizeof(list));
	world.ue.bump_serial(static_cast<std::int32_t>(ue::Weak::from(gone).pack() >> 32));

	const auto delegates = ue::reflection::properties_of_class(
		reinterpret_cast<const ue::UStruct*>(klass), L"MulticastInlineDelegateProperty");
	REQUIRE(delegates.size() == 1);
	CHECK(ue::reflection::bound_objects(projectile, delegates[0]) == std::vector<ue::UObject*>{ enemy });
	const auto speed = ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(klass), L"Speed");
	CHECK(ue::reflection::bound_objects(projectile, speed).empty());
}

TEST_CASE("A binding goes once at the end of a multicast delegate's list, moved to the engine heap", "[ue][reflection]")
{
	World world;
	Heap heap;
	ue::UObject* package = world.ue.package(L"/Game/UI");
	ue::UClass* button_class = world.ue.make_class(L"WBP_BaseButton_C", package);
	world.ue.add_property(button_class, L"OnButtonBaseClicked", L"MulticastInlineDelegateProperty", 0x100, 16);
	world.ue.add_property(button_class, L"Speed", L"FloatProperty", 0x110, 4);
	ue::UClass* menu_class = world.ue.make_class(L"WBP_PauseMenu_C", package);
	ue::UObject* clicked = world.ue.make_function(menu_class, L"BndEvt__Clicked", 0, 8);
	ue::UObject* button = world.ue.instance(button_class, L"Button_0");
	ue::UObject* menu = world.ue.instance(menu_class, L"PauseMenu_0");
	ue::UObject* other = world.ue.instance(menu_class, L"PauseMenu_1");
	const auto delegate
		= ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(button_class), L"OnButtonBaseClicked");
	const auto list = [&]
	{
		ue::ArrayHeader out;
		std::memcpy(&out, reinterpret_cast<const std::byte*>(button) + 0x100, sizeof(out));
		return out;
	};
	const auto entry = [&](std::int32_t at)
	{
		std::array<std::int32_t, 4> out{};
		std::memcpy(out.data(), static_cast<const std::byte*>(list().data) + static_cast<std::size_t>(at) * 16, 16);
		return out;
	};
	const std::int32_t menu_index = ue::objects::index_of(menu);
	REQUIRE(world.ue.serial(menu_index) == 0);

	// An empty list: one entry, naming the menu with a serial number given as the engine gives one, and the function
	REQUIRE(ue::reflection::bind(button, delegate, menu, clicked));
	REQUIRE(list().num == 1);
	CHECK(list().max == 1);
	const std::int32_t serial = world.ue.serial(menu_index);
	CHECK(serial != 0);
	const ue::FName name = ue::objects::name_of(clicked);
	CHECK(entry(0) == std::array{ menu_index, serial, name.comparison_index, name.number });
	CHECK(ue::reflection::bound_objects(button, delegate) == std::vector<ue::UObject*>{ menu });

	// The same binding again: nothing added, nothing freed
	REQUIRE(ue::reflection::bind(button, delegate, menu, clicked));
	CHECK(list().num == 1);
	CHECK(Heap::frees == 0);

	// A list with an entry: the entry kept first, the old allocation freed
	REQUIRE(ue::reflection::bind(button, delegate, other, clicked));
	REQUIRE(list().num == 2);
	CHECK(Heap::frees == 1);
	CHECK(entry(0) == std::array{ menu_index, serial, name.comparison_index, name.number });
	CHECK(ue::reflection::bound_objects(button, delegate) == std::vector<ue::UObject*>{ menu, other });

	// No multicast delegate, no function, no object: refused, the list untouched
	const auto speed = ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(button_class), L"Speed");
	const auto refused = ue::reflection::bind(button, speed, menu, clicked);
	REQUIRE_FALSE(refused);
	CHECK(refused.error() == "not a multicast delegate: Speed");
	CHECK_FALSE(ue::reflection::bind(button, delegate, menu, menu));
	CHECK_FALSE(ue::reflection::bind(button, delegate, nullptr, clicked));
	CHECK(list().num == 2);

	std::free(list().data);
}

TEST_CASE("A property's value reads as text for the log", "[ue][reflection]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Thing");
	ue::UClass* klass = world.ue.make_class(L"Thing_C", package);
	world.ue.add_property(klass, L"Count", L"IntProperty", 0x100, 4);
	world.ue.add_property(klass, L"Ready", L"BoolProperty", 0x104, 1, 0, 0x02);
	world.ue.add_property(klass, L"Kind", L"EnumProperty", 0x105, 1);
	world.ue.add_property(klass, L"Rate", L"DoubleProperty", 0x108, 8);
	world.ue.add_property(klass, L"Target", L"ObjectProperty", 0x110, 8);
	world.ue.add_property(klass, L"Row", L"NameProperty", 0x118, 8);
	world.ue.add_property(klass, L"Hits", L"ArrayProperty", 0x120, 16);
	world.ue.add_property(klass, L"Nobody", L"ObjectProperty", 0x130, 8);
	world.ue.add_property(klass, L"Event", L"MulticastInlineDelegateProperty", 0x138, 16);
	ue::UObject* thing = world.ue.instance(klass, L"Thing_0");
	ue::UObject* target = world.ue.instance(klass, L"Target_7");
	const auto set = [&](std::uint32_t offset, const auto& value)
	{
		std::memcpy(reinterpret_cast<std::byte*>(thing) + offset, &value, sizeof(value));
	};
	set(0x100, std::int32_t{ -12 });
	set(0x104, std::uint8_t{ 0x02 });
	set(0x105, std::uint8_t{ 3 });
	set(0x108, 1.5);
	set(0x110, target);
	set(0x118, world.ue.name(L"GO_Luster"));
	set(0x128, std::int32_t{ 4 });

	const auto text = [&](std::wstring_view name)
	{
		const auto property = ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(klass), name);
		return ue::reflection::value_text(property, reinterpret_cast<const std::byte*>(thing) + property.offset);
	};
	CHECK(text(L"Count") == "-12");
	CHECK(text(L"Ready") == "true");
	CHECK(text(L"Kind") == "3");
	CHECK(text(L"Rate") == "1.5");
	CHECK(text(L"Target") == "Target_7");
	CHECK(text(L"Row") == "GO_Luster");
	CHECK(text(L"Hits") == "[4 element(s)]");
	CHECK(text(L"Nobody") == "None");
	CHECK(text(L"Event") == "<MulticastInlineDelegateProperty>");
	set(0x104, std::uint8_t{ 0x01 });
	CHECK(text(L"Ready") == "false"); // another bit of the byte
}

TEST_CASE("Function<> resolves and checks its signature", "[ue][call]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Thing");
	ue::UClass* klass = world.ue.make_class(L"Thing_C", package);

	// int Add(int A, int B): two int params and an int return value
	ue::UObject* add = world.ue.make_function(klass, L"Add", 0, 12);
	world.ue.add_property(add, L"A", L"IntProperty", 0, 4, e33::ue::layout::cpf_parm);
	world.ue.add_property(add, L"B", L"IntProperty", 4, 4, e33::ue::layout::cpf_parm);
	world.ue.add_property(
		add, L"ReturnValue", L"IntProperty", 8, 4, e33::ue::layout::cpf_parm | e33::ue::layout::cpf_return_parm);

	CHECK((ue::Function<std::int32_t(std::int32_t, std::int32_t)>::resolve(L"/Game/Thing.Thing_C", L"Add")));
	// wrong parameter count
	CHECK_FALSE((ue::Function<std::int32_t(std::int32_t)>::resolve(L"/Game/Thing.Thing_C", L"Add")));
	// wrong parameter type
	CHECK_FALSE((ue::Function<std::int32_t(float, std::int32_t)>::resolve(L"/Game/Thing.Thing_C", L"Add")));
	// expecting void but there is a return value
	CHECK_FALSE((ue::Function<void(std::int32_t, std::int32_t)>::resolve(L"/Game/Thing.Thing_C", L"Add")));

	// void Notify(): no params, no return
	world.ue.make_function(klass, L"Notify", 0, 0);
	CHECK((ue::Function<void()>::resolve(L"/Game/Thing.Thing_C", L"Notify")));
	CHECK_FALSE((ue::Function<std::int32_t()>::resolve(L"/Game/Thing.Thing_C", L"Notify")));

	// an out parameter is rejected for now
	ue::UObject* out = world.ue.make_function(klass, L"GetXY", 0, 8);
	world.ue.add_property(out, L"X", L"IntProperty", 0, 4, e33::ue::layout::cpf_parm | e33::ue::layout::cpf_out_parm);
	CHECK_FALSE((ue::Function<void(std::int32_t)>::resolve(L"/Game/Thing.Thing_C", L"GetXY")));
}

TEST_CASE("A frame's array of plain values is laid out on the engine heap and freed with it", "[ue][frame]")
{
	World world;
	Heap heap;
	ue::UObject* package = world.ue.package(L"/Game/Thing");
	ue::UClass* klass = world.ue.make_class(L"Thing_C", package);
	// void Unlock(TArray<uint8>& Capacities, int32 Level)
	ue::UObject* unlock = world.ue.make_function(klass, L"Unlock", 0, 0x18);
	world.ue.add_array_property(unlock, L"Capacities", 0, world.ue.make_property(L"ByteProperty", 0, 1),
		e33::ue::layout::cpf_parm | e33::ue::layout::cpf_out_parm);
	world.ue.add_property(unlock, L"Level", L"IntProperty", 0x10, 4, e33::ue::layout::cpf_parm);
	const std::array<std::uint8_t, 3> capacities{ 1, 3, 5 };
	{
		auto frame = ue::Frame::resolve(klass, L"Unlock");
		REQUIRE(frame);
		const auto header = [&]
		{
			ue::ArrayHeader out;
			std::memcpy(&out, frame->get_raw(L"Capacities")->data(), sizeof(out));
			return out;
		};
		frame->set_values<std::uint8_t>(L"Capacities", capacities);
		REQUIRE(header().data != nullptr);
		CHECK(header().num == 3);
		CHECK(header().max == 3);
		CHECK(std::memcmp(header().data, capacities.data(), capacities.size()) == 0);

		// Set again: the first elements are freed
		frame->set_values<std::uint8_t>(L"Capacities", std::span(capacities).first(1));
		CHECK(Heap::frees == 1);
		CHECK(header().num == 1);
		CHECK(*static_cast<const std::uint8_t*>(header().data) == 1);

		// Elements of another type, or a parameter that is no array: refused, and the call fails with it
		const std::array<std::int32_t, 1> levels{ 2 };
		frame->set_values<std::int32_t>(L"Capacities", levels);
		CHECK(header().num == 1);
		frame->set_values<std::int32_t>(L"Level", levels);
		const auto called = frame->invoke(nullptr);
		REQUIRE_FALSE(called);
		CHECK(called.error().find("is not an array of that type") != std::string::npos);
	}
	CHECK(Heap::frees == 2);
}

TEST_CASE("A frame takes a const reference to a text, which the engine flags as an out parameter, and a text output",
	"[ue][frame]")
{
	World world;
	ue::UClass* klass = world.ue.make_class(L"KismetTextLibrary", world.ue.package(L"/Script/Engine"));
	// static FString Conv_TextToString(const FText& InText)
	ue::UObject* convert = world.ue.make_function(klass, L"Conv_TextToString", 0, 0x20);
	world.ue.add_property(convert, L"InText", L"TextProperty", 0, 0x10,
		e33::ue::layout::cpf_parm | e33::ue::layout::cpf_out_parm | e33::ue::layout::cpf_const_parm);
	world.ue.add_property(convert, L"ReturnValue", L"StrProperty", 0x10, 0x10,
		e33::ue::layout::cpf_parm | e33::ue::layout::cpf_out_parm | e33::ue::layout::cpf_return_parm);
	auto frame = ue::Frame::resolve(klass, L"Conv_TextToString");
	REQUIRE(frame);
	CHECK(frame->get_raw(L"InText")->size() == 0x10);

	// void GetName(FText& Name)
	ue::UObject* get = world.ue.make_function(klass, L"GetName", 0, 0x10);
	world.ue.add_property(
		get, L"Name", L"TextProperty", 0, 0x10, e33::ue::layout::cpf_parm | e33::ue::layout::cpf_out_parm);
	CHECK(ue::Frame::resolve(klass, L"GetName"));
}

namespace
{

// An ITextData: AddRef and Release at the engine's vtable offsets count its references
struct FakeTextData
{
	static void __fastcall add_ref(void* data)
	{
		++static_cast<FakeTextData*>(data)->references;
	}
	static void __fastcall release(void* data)
	{
		--static_cast<FakeTextData*>(data)->references;
	}
	static inline const std::array<const void*, 3> functions{ nullptr, reinterpret_cast<const void*>(&add_ref),
		reinterpret_cast<const void*>(&release) };
	static_assert(ue::layout::text_data::add_ref == 8 && ue::layout::text_data::release == 16);

	const void* const* vtable = functions.data();
	std::int32_t references = 0;
};

} // namespace

TEST_CASE("A text holds one reference to its text data, and a frame's text parameter one of its own", "[ue][frame]")
{
	World world;
	Heap heap;
	ue::UClass* klass = world.ue.make_class(L"KismetTextLibrary", world.ue.package(L"/Script/Engine"));
	// static FText Conv_StringToText(const FString& InString)
	ue::UObject* make = world.ue.make_function(klass, L"Conv_StringToText", 0, 0x20);
	world.ue.add_property(make, L"InString", L"StrProperty", 0, 0x10,
		e33::ue::layout::cpf_parm | e33::ue::layout::cpf_out_parm | e33::ue::layout::cpf_const_parm);
	world.ue.add_property(make, L"ReturnValue", L"TextProperty", 0x10, 0x10,
		e33::ue::layout::cpf_parm | e33::ue::layout::cpf_out_parm | e33::ue::layout::cpf_return_parm);
	// static FString Conv_TextToString(const FText& InText)
	ue::UObject* convert = world.ue.make_function(klass, L"Conv_TextToString", 0, 0x20);
	world.ue.add_property(convert, L"InText", L"TextProperty", 0, 0x10,
		e33::ue::layout::cpf_parm | e33::ue::layout::cpf_out_parm | e33::ue::layout::cpf_const_parm);
	world.ue.add_property(convert, L"ReturnValue", L"StrProperty", 0x10, 0x10,
		e33::ue::layout::cpf_parm | e33::ue::layout::cpf_out_parm | e33::ue::layout::cpf_return_parm);

	FakeTextData data;
	std::optional<ue::Text> text;
	{
		auto made = ue::Frame::resolve(klass, L"Conv_StringToText");
		REQUIRE(made);
		made->set_string(L"InString", L"Create lobby");
		// The callee's write: the return value holds the reference the engine gave it
		data.references = 1;
		const ue::TextHeader written{ &data, 2 };
		std::memcpy(const_cast<std::byte*>(made->get_raw(L"ReturnValue")->data()), &written, sizeof(written));

		auto got = made->get_text(L"ReturnValue");
		REQUIRE(got);
		CHECK(data.references == 2);
		CHECK(got->header().data == &data);
		CHECK(got->header().flags == 2);
		text = std::move(*got);
		CHECK(data.references == 2);
		CHECK_FALSE(made->get_text(L"InString"));
	}
	// The frame released the callee's reference, not the one it gave
	REQUIRE(text);
	CHECK(data.references == 1);
	{
		const ue::Text copy = *text;
		CHECK(data.references == 2);
	}
	CHECK(data.references == 1);
	{
		auto frame = ue::Frame::resolve(klass, L"Conv_TextToString");
		REQUIRE(frame);
		frame->set_text(L"InText", *text);
		CHECK(data.references == 2);
		// Set again: the earlier reference released
		frame->set_text(L"InText", *text);
		CHECK(data.references == 2);
		frame->set_text(L"InText", {});
		CHECK(data.references == 1);
		frame->set_text(L"InText", *text);
		CHECK(data.references == 2);
	}
	CHECK(data.references == 1);

	// What would leave the frame holding a reference it never took, or drop one it holds, is refused
	const auto refused = [&](const auto& misuse)
	{
		auto frame = ue::Frame::resolve(klass, L"Conv_TextToString");
		REQUIRE(frame);
		misuse(*frame);
		const auto called = frame->invoke(nullptr);
		REQUIRE_FALSE(called);
		return called.error();
	};
	const std::array<std::byte, 0x10> bytes{};
	CHECK(refused(
			  [&](ue::Frame& frame)
			  {
				  frame.set_raw(L"InText", bytes);
			  })
			  .find("InText does not take 16 bytes")
		  != std::string::npos);
	CHECK(refused(
			  [](ue::Frame& frame)
			  {
				  frame.clear(L"InText");
			  })
			  .find("InText owns memory")
		  != std::string::npos);
	CHECK(refused(
			  [&](ue::Frame& frame)
			  {
				  frame.set_text(L"ReturnValue", *text);
			  })
			  .find("ReturnValue is not a text")
		  != std::string::npos);
	CHECK(data.references == 1);

	// Given away and adopted again: the count untouched
	const ue::TextHeader given = text->release();
	CHECK_FALSE(*text);
	CHECK(data.references == 1);
	text = ue::Text::adopt(given);
	CHECK(data.references == 1);
	text.reset();
	CHECK(data.references == 0);
}

TEST_CASE(
	"A frame builds Format's arguments from FFormatArgumentData's members and frees them with the frame", "[ue][frame]")
{
	World world;
	Heap heap;
	using e33::ue::layout::cpf_out_parm;
	using e33::ue::layout::cpf_parm;
	using e33::ue::layout::cpf_return_parm;
	ue::UObject* engine = world.ue.package(L"/Script/Engine");
	ue::UClass* klass = world.ue.make_class(L"KismetTextLibrary", engine);
	auto* argument = reinterpret_cast<ue::UObject*>(world.ue.make_class(L"FormatArgumentData", engine));
	world.ue.add_property(argument, L"ArgumentName", L"StrProperty", 0, 0x10);
	world.ue.add_property(argument, L"ArgumentValueType", L"ByteProperty", 0x10, 1);
	world.ue.add_property(argument, L"ArgumentValue", L"TextProperty", 0x18, 0x10);
	world.ue.add_property(argument, L"ArgumentValueInt", L"Int64Property", 0x28, 8);
	world.ue.add_property(argument, L"ArgumentValueFloat", L"FloatProperty", 0x30, 4);
	world.ue.add_property(argument, L"ArgumentValueDouble", L"DoubleProperty", 0x38, 8);
	world.ue.add_property(argument, L"ArgumentValueGender", L"EnumProperty", 0x40, 1);
	constexpr std::size_t argument_size = 0x48;
	// static FText Format(FText InPattern, TArray<FFormatArgumentData> InArgs)
	ue::UObject* format = world.ue.make_function(klass, L"Format", 0, 0x30);
	world.ue.add_property(format, L"InPattern", L"TextProperty", 0, 0x10, cpf_parm);
	world.ue.add_array_property(format, L"InArgs", 0x10,
		world.ue.make_property(L"StructProperty", 0, static_cast<std::int32_t>(argument_size), argument), cpf_parm);
	world.ue.add_property(
		format, L"ReturnValue", L"TextProperty", 0x20, 0x10, cpf_parm | cpf_out_parm | cpf_return_parm);

	FakeTextData pattern;
	pattern.references = 1;
	FakeTextData empty;
	empty.references = 1;
	ue::Text held_pattern = ue::Text::adopt({ &pattern, 0 });
	const ue::Text held_empty = ue::Text::adopt({ &empty, 0 });
	{
		auto frame = ue::Frame::resolve(klass, L"Format");
		REQUIRE(frame);
		frame->set_text(L"InPattern", held_pattern);
		{
			const std::vector<ue::FormatArgument> arguments{ { L"PlayerCharacterGender", 5, held_empty, 1 },
				{ L"Name", 4, held_empty, 0 } };
			frame->set_format_arguments(L"InArgs", arguments);
		}
		// The frame's own reference for each argument's text
		CHECK(empty.references == 3);
		ue::ArrayHeader header;
		std::memcpy(&header, frame->get_raw(L"InArgs")->data(), sizeof(header));
		REQUIRE(header.num == 2);
		CHECK(header.max == 2);
		const auto* elements = static_cast<const std::byte*>(header.data);
		const auto element = [&](std::size_t index, std::size_t offset)
		{
			return elements + index * argument_size + offset;
		};
		CHECK(ue::read_string(*reinterpret_cast<const ue::ArrayHeader*>(element(0, 0))) == L"PlayerCharacterGender");
		CHECK(std::to_integer<int>(*element(0, 0x10)) == 5);
		CHECK(reinterpret_cast<const ue::TextHeader*>(element(0, 0x18))->data == &empty);
		CHECK(std::to_integer<int>(*element(0, 0x40)) == 1);
		CHECK(ue::read_string(*reinterpret_cast<const ue::ArrayHeader*>(element(1, 0))) == L"Name");
		CHECK(std::to_integer<int>(*element(1, 0x10)) == 4);
		CHECK(std::to_integer<int>(*element(1, 0x40)) == 0);
		std::int64_t zero = -1;
		std::memcpy(&zero, element(1, 0x28), sizeof(zero));
		CHECK(zero == 0);

		// Set again: the earlier names and array freed, their texts released
		const std::vector<ue::FormatArgument> one{ { L"Count", 4, held_empty, 0 } };
		frame->set_format_arguments(L"InArgs", one);
		CHECK(Heap::frees == 3);
		CHECK(empty.references == 3);

		// Not an argument array: refused, and the call fails with it
		frame->set_format_arguments(L"InPattern", one);
		const auto called = frame->invoke(nullptr);
		REQUIRE_FALSE(called);
		CHECK(called.error().find("InPattern is not an array of FFormatArgumentData") != std::string::npos);
	}
	// The last argument's name and the array freed, every reference the frame took released
	CHECK(Heap::frees == 5);
	CHECK(empty.references == 1);
	CHECK(pattern.references == 1);
}

TEST_CASE("A frame's array of texts holds a reference to each and releases them with the frame", "[ue][frame]")
{
	World world;
	Heap heap;
	using e33::ue::layout::cpf_const_parm;
	using e33::ue::layout::cpf_out_parm;
	using e33::ue::layout::cpf_parm;
	ue::UClass* klass = world.ue.make_class(L"WBP_DialogueContainer_C", world.ue.package(L"/Game/UI"));
	// void SetChoices(const TArray<FText>& Choices)
	ue::UObject* set = world.ue.make_function(klass, L"SetChoices", 0, 0x10);
	world.ue.add_array_property(
		set, L"Choices", 0, world.ue.make_property(L"TextProperty", 0, 0x10), cpf_parm | cpf_out_parm | cpf_const_parm);
	// void SetVisibility(ESlateVisibility InVisibility), no array
	ue::UObject* visibility = world.ue.make_function(klass, L"SetVisibility", 0, 1);
	world.ue.add_property(visibility, L"InVisibility", L"EnumProperty", 0, 1, cpf_parm);

	FakeTextData first;
	first.references = 1;
	FakeTextData second;
	second.references = 1;
	const ue::Text held_first = ue::Text::adopt({ &first, 0 });
	const ue::Text held_second = ue::Text::adopt({ &second, 0 });
	{
		auto frame = ue::Frame::resolve(klass, L"SetChoices");
		REQUIRE(frame);
		{
			const std::vector<ue::Text> texts{ held_first, held_second, held_first };
			frame->set_texts(L"Choices", texts);
		}
		CHECK(first.references == 3);
		CHECK(second.references == 2);
		ue::ArrayHeader header;
		std::memcpy(&header, frame->get_raw(L"Choices")->data(), sizeof(header));
		REQUIRE(header.num == 3);
		CHECK(header.max == 3);
		const auto* elements = static_cast<const ue::TextHeader*>(header.data);
		CHECK(elements[0].data == &first);
		CHECK(elements[1].data == &second);
		CHECK(elements[2].data == &first);

		// Set again: the earlier array freed, its references released
		const std::vector<ue::Text> one{ held_second };
		frame->set_texts(L"Choices", one);
		CHECK(Heap::frees == 1);
		CHECK(first.references == 1);
		CHECK(second.references == 3);
		frame->set_texts(L"Choices", {});
		CHECK(Heap::frees == 2);
		CHECK(second.references == 2);
		frame->set_texts(L"Choices", one);
		CHECK(second.references == 3);

		// An empty text is refused, the array kept as it was
		const std::vector<ue::Text> with_empty{ held_first, ue::Text() };
		frame->set_texts(L"Choices", with_empty);
		CHECK(first.references == 2); // the vector's copy, none of the frame's
		CHECK(second.references == 3);
		const auto called = frame->invoke(nullptr);
		REQUIRE_FALSE(called);
		CHECK(called.error().find("Choices is given an empty text") != std::string::npos);
	}
	// The last array freed and its reference released
	CHECK(Heap::frees == 3);
	CHECK(first.references == 1);
	CHECK(second.references == 1);

	auto other = ue::Frame::resolve(klass, L"SetVisibility");
	REQUIRE(other);
	const std::vector<ue::Text> texts{ held_first };
	other->set_texts(L"InVisibility", texts);
	const auto called = other->invoke(nullptr);
	REQUIRE_FALSE(called);
	CHECK(called.error().find("InVisibility is not an array of texts") != std::string::npos);
	CHECK(first.references == 2);
}

TEST_CASE("A frame's enum parameter takes its byte raw and refuses it as an integer", "[ue][frame]")
{
	World world;
	ue::UClass* klass = world.ue.make_class(L"Widget", world.ue.package(L"/Script/UMG"));
	// void SetVisibility(ESlateVisibility InVisibility)
	ue::UObject* show = world.ue.make_function(klass, L"SetVisibility", 0, 0x1);
	world.ue.add_property(show, L"InVisibility", L"EnumProperty", 0, 1, e33::ue::layout::cpf_parm);
	const std::uint8_t collapsed = 1;

	auto raw = ue::Frame::resolve(klass, L"SetVisibility");
	REQUIRE(raw);
	raw->set_raw(L"InVisibility", std::as_bytes(std::span(&collapsed, 1)));
	CHECK(std::to_integer<std::uint8_t>(raw->get_raw(L"InVisibility")->front()) == collapsed);

	auto typed = ue::Frame::resolve(klass, L"SetVisibility");
	REQUIRE(typed);
	typed->set<std::uint8_t>(L"InVisibility", collapsed);
	CHECK(std::to_integer<std::uint8_t>(typed->get_raw(L"InVisibility")->front()) == 0);
	const auto called = typed->invoke(nullptr);
	REQUIRE_FALSE(called);
	CHECK(called.error().find("parameter InVisibility is a EnumProperty") != std::string::npos);
}

TEST_CASE("An array in engine memory takes new elements in an allocation of its own, the old one freed", "[ue][memory]")
{
	Heap heap;
	ue::ArrayHeader array;
	const std::array<std::uint8_t, 3> flags{ 1, 0, 1 };
	REQUIRE(ue::assign(array, std::as_bytes(std::span(flags)), 1));
	REQUIRE(array.data != nullptr);
	CHECK(array.num == 3);
	CHECK(array.max == 3);
	CHECK(std::memcmp(array.data, flags.data(), flags.size()) == 0);
	CHECK(Heap::frees == 0);

	const std::array<std::int32_t, 2> numbers{ 7, 9 };
	REQUIRE(ue::assign(array, std::as_bytes(std::span(numbers)), sizeof(std::int32_t)));
	CHECK(Heap::frees == 1);
	CHECK(array.num == 2);
	CHECK(static_cast<const std::int32_t*>(array.data)[1] == 9);

	REQUIRE(ue::assign(array, {}, 1));
	CHECK(Heap::frees == 2);
	CHECK(array.data == nullptr);
	CHECK(array.num == 0);
	CHECK(array.max == 0);
}

TEST_CASE("A frame's array of names is laid out on the engine heap and freed with it", "[ue][frame]")
{
	World world;
	Heap heap;
	ue::UClass* klass = world.ue.make_class(L"BP_jRPG_GI_Custom_C", world.ue.package(L"/Game/Thing"));
	// void SetCharacterExclusions(const TArray<FName>& CharactersToExclude, const TArray<FName>& CharactersToInclude)
	ue::UObject* exclusions = world.ue.make_function(klass, L"SetCharacterExclusions", 0, 0x20);
	world.ue.add_array_property(exclusions, L"CharactersToExclude", 0, world.ue.make_property(L"NameProperty", 0, 8),
		e33::ue::layout::cpf_parm);
	world.ue.add_array_property(exclusions, L"CharactersToInclude", 0x10, world.ue.make_property(L"IntProperty", 0, 4),
		e33::ue::layout::cpf_parm);
	const std::array names{ world.ue.name(L"Gustave"), world.ue.name(L"Lune") };
	{
		auto frame = ue::Frame::resolve(klass, L"SetCharacterExclusions");
		REQUIRE(frame);
		frame->set_names(L"CharactersToExclude", names);
		ue::ArrayHeader header;
		std::memcpy(&header, frame->get_raw(L"CharactersToExclude")->data(), sizeof(header));
		REQUIRE(header.num == 2);
		CHECK(header.max == 2);
		CHECK(static_cast<const ue::FName*>(header.data)[1] == names[1]);
		CHECK(frame->get_names(L"CharactersToExclude").value() == std::vector(names.begin(), names.end()));
		frame->set_names(L"CharactersToExclude", {});
		CHECK(Heap::frees == 1);

		// An array of another element type
		frame->set_names(L"CharactersToInclude", names);
		const auto called = frame->invoke(nullptr);
		REQUIRE_FALSE(called);
		CHECK(called.error().find("is not an array of that type") != std::string::npos);
	}
	CHECK(Heap::frees == 1);
}
