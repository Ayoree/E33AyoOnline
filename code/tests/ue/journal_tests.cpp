#include "synthetic_ue.hpp"

#include <e33/ue/journal.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using namespace e33;
using e33::tests::SyntheticUe;
using ue::journal::Entry;
using ue::journal::Kind;

namespace
{

// A small world with recording on for one test case: a base class declares the members, a subclass inherits them.
struct World
{
	SyntheticUe ue;
	ue::UObject* package = nullptr;
	ue::UClass* base = nullptr;
	ue::UClass* hero = nullptr;
	ue::UObject* attack = nullptr;

	World()
	{
		e33::ue::names::init(ue.pool());
		e33::ue::objects::init(ue.array());
		ue::journal::clear();
		ue::journal::enable(true);

		package = ue.package(L"/Game/Heroes/BP_Hero");
		base = ue.make_class(L"BP_HeroBase_C", package);
		hero = ue.make_class(L"BP_Hero_C", package, base);
		ue.add_property(base, L"Health", L"IntProperty", 0x30, 4);
		ue.add_property(base, L"Stat_2_2A63D4C5433428900D69748563F50580", L"IntProperty", 0x34, 4);
		attack = ue.make_function(base, L"Attack");
		ue.add_property(attack, L"Target", L"ObjectProperty", 0, 8);
	}

	~World()
	{
		ue::journal::enable(false);
		ue::journal::clear();
	}

	[[nodiscard]] const ue::UStruct* structure(const void* object) const
	{
		return static_cast<const ue::UStruct*>(object);
	}
};

} // namespace

TEST_CASE("The journal records what each lookup found, by the struct that declares it", "[ue][journal]")
{
	World world;
	CHECK(ue::reflection::find_property(world.structure(world.hero), L"health"));
	CHECK(ue::reflection::find_function(world.hero, L"Attack") == world.attack);
	CHECK(ue::reflection::find_property(world.structure(world.attack), L"Target"));
	CHECK(ue::reflection::find_property_prefix(world.structure(world.hero), L"Stat_"));
	CHECK(ue::reflection::find_class(L"/Game/Heroes/BP_Hero:BP_Hero_C") == world.hero);

	const std::vector<Entry> expected{
		{ Kind::property, L"/Game/Heroes/BP_Hero.BP_HeroBase_C", L"health" },
		{ Kind::function, L"/Game/Heroes/BP_Hero.BP_HeroBase_C", L"Attack" },
		{ Kind::property, L"/Game/Heroes/BP_Hero.BP_HeroBase_C.Attack", L"Target" },
		{ Kind::prefix, L"/Game/Heroes/BP_Hero.BP_HeroBase_C", L"Stat_" },
		{ Kind::object, L"", L"/Game/Heroes/BP_Hero.BP_Hero_C" },
	};
	CHECK(ue::journal::take_new() == expected);
}

TEST_CASE("A miss, or a lookup while recording is off, is not journaled", "[ue][journal]")
{
	World world;
	CHECK_FALSE(ue::reflection::find_property(world.structure(world.hero), L"Mana"));
	CHECK(ue::reflection::find_function(world.hero, L"Defend") == nullptr);
	CHECK_FALSE(ue::reflection::find_property_prefix(world.structure(world.hero), L"Speed_"));
	CHECK(ue::objects::find_object(L"/Game/Heroes/BP_Hero.BP_Villain_C") == nullptr);
	CHECK(ue::journal::take_new().empty());

	ue::journal::enable(false);
	CHECK(ue::reflection::find_property(world.structure(world.hero), L"Health"));
	CHECK(ue::reflection::find_class(L"/Game/Heroes/BP_Hero.BP_Hero_C") == world.hero);
	CHECK(ue::journal::take_new().empty());
}

TEST_CASE("A name is journaled once, also for an owner made again under its path", "[ue][journal]")
{
	World world;
	for (int i = 0; i < 3; ++i)
	{
		CHECK(ue::reflection::find_property(world.structure(world.hero), L"Health"));
		CHECK(ue::reflection::find_class(L"/Game/Heroes/BP_Hero.BP_HeroBase_C") == world.base);
	}
	CHECK(ue::journal::take_new().size() == 2);

	// The class unloaded and loaded again: a new object, so a new weak reference, under the same path
	const std::int32_t slot = ue::objects::index_of(reinterpret_cast<const ue::UObject*>(world.base));
	world.ue.clear_slot(slot);
	world.ue.bump_serial(slot);
	ue::UClass* again = world.ue.make_class(L"BP_HeroBase_C", world.package);
	world.ue.add_property(again, L"Health", L"IntProperty", 0x30, 4);
	CHECK(ue::reflection::find_property(world.structure(again), L"Health"));
	CHECK(ue::reflection::find_class(L"/Game/Heroes/BP_Hero.BP_HeroBase_C") == again);
	CHECK(ue::journal::take_new().empty());
}

TEST_CASE("New entries are handed out once, and seeded ones never", "[ue][journal]")
{
	World world;
	const std::vector<Entry> seeded{ { Kind::property, L"/Game/Heroes/BP_Hero.BP_HeroBase_C", L"Health" } };
	ue::journal::seed(seeded);

	CHECK(ue::reflection::find_property(world.structure(world.hero), L"Health"));
	CHECK(ue::reflection::find_function(world.hero, L"Attack"));
	const std::vector<Entry> expected{ { Kind::function, L"/Game/Heroes/BP_Hero.BP_HeroBase_C", L"Attack" } };
	CHECK(ue::journal::take_new() == expected);
	CHECK(ue::journal::take_new().empty());

	CHECK(ue::reflection::find_function(world.hero, L"Attack"));
	CHECK(ue::journal::take_new().empty());
}

TEST_CASE("The journal's text form round-trips every kind, paths kept whole", "[ue][journal]")
{
	const std::vector<Entry> entries{
		{ Kind::object, L"", L"/Game/A/B.B_C" },
		{ Kind::function, L"/Script/Engine.Actor", L"K2_DestroyActor" },
		{ Kind::property, L"/Game/A/B.B_C.Fn:Inner", L"Acquire Targets" },
		{ Kind::prefix, L"/Game/A/S_Data.S_Data", L"CharacterHardcodedName_" },
	};
	std::string text = ue::journal::build_line("93f4a7c3-19c3-0a31-3824-1e468a810eec-1") + "\n";
	for (const Entry& entry : entries)
	{
		CHECK(ue::journal::parse(ue::journal::to_text(entry)) == entry);
		text += ue::journal::to_text(entry) + "\r\n";
	}
	CHECK(ue::journal::to_text(entries[1]) == "function\t/Script/Engine.Actor\tK2_DestroyActor");
	CHECK(ue::journal::to_text(entries[0]) == "object\t/Game/A/B.B_C");

	const ue::journal::Text read = ue::journal::read_text(text);
	CHECK(read.build == "93f4a7c3-19c3-0a31-3824-1e468a810eec-1");
	CHECK(read.entries == entries);
	CHECK(read.bad_lines == 0);

	// A copy saved by hand with a byte order mark keeps its build line
	const ue::journal::Text copied = ue::journal::read_text("\xEF\xBB\xBF" + text);
	CHECK(copied.build == read.build);
	CHECK(copied.entries == entries);
	CHECK(copied.bad_lines == 0);
}

TEST_CASE("A journal's lines that do not parse are skipped and counted", "[ue][journal]")
{
	const ue::journal::Text read = ue::journal::read_text("object\t/Game/A/B.B_C\n"
														  "\n"
														  "property\t/Game/A/B.B_C\n"
														  "function\t/Game/A/B.B_C\tFn\textra\n"
														  "prefix\t\tName_\n"
														  "object\t\n"
														  "method\t/Game/A/B.B_C\tFn\n"
														  "build\t93f4a7c3-19c3-0a31-3824-1e468a810eec-1\n"
														  "property\t/Game/A/B.B_C\tHealth\n");
	CHECK(read.build.empty());
	const std::vector<Entry> expected{
		{ Kind::object, L"", L"/Game/A/B.B_C" },
		{ Kind::property, L"/Game/A/B.B_C", L"Health" },
	};
	CHECK(read.entries == expected);
	CHECK(read.bad_lines == 6);
}
