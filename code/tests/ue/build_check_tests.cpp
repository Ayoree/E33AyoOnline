#include "synthetic_ue.hpp"

#include <e33/ue/build_check.hpp>
#include <e33/ue/hooks.hpp>
#include <e33/ue/journal.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <expected>
#include <string>
#include <thread>
#include <vector>

using namespace e33;
using e33::tests::SyntheticUe;
using ue::build_check::Status;
using ue::journal::Entry;
using ue::journal::Kind;

namespace
{

struct Load
{
	std::wstring package;
	std::wstring asset;
	bool is_class = false;

	friend bool operator==(const Load&, const Load&) = default;
};

// A loaded hero class, recording on, and a loader double that brings what is not loaded yet.
struct World
{
	SyntheticUe ue;
	ue::UClass* base = nullptr;
	ue::UClass* hero = nullptr;
	std::vector<Load> loads;

	World()
	{
		e33::ue::names::init(ue.pool());
		e33::ue::objects::init(ue.array());
		ue::journal::clear();
		ue::journal::enable(true);

		ue::UObject* package = ue.package(L"/Game/Heroes/BP_Hero");
		base = ue.make_class(L"BP_HeroBase_C", package);
		hero = ue.make_class(L"BP_Hero_C", package, base);
		ue.add_property(base, L"Health", L"IntProperty", 0x30, 4);
		ue.add_property(base, L"Stat_2_2A63D4C5433428900D69748563F50580", L"IntProperty", 0x34, 4);
		ue::UObject* attack = ue.make_function(base, L"Attack");
		ue.add_property(attack, L"Target", L"ObjectProperty", 0, 8);
	}

	~World()
	{
		ue::journal::enable(false);
		ue::journal::clear();
	}

	// The villain's class and the rows load; the gone class's load gives nothing, the odd one's its package only, and
	// the broken one's cannot be made.
	ue::build_check::Loader loader()
	{
		return [this](std::wstring_view package, std::wstring_view asset,
				   bool is_class) -> std::expected<ue::UObject*, std::string>
		{
			loads.push_back(Load{ std::wstring(package), std::wstring(asset), is_class });
			(void)ue::reflection::find_class(L"/Game/Heroes/BP_Hero.BP_Hero_C");
			if (package == L"/Game/Villains/BP_Villain")
			{
				ue::UClass* villain = ue.make_class(L"BP_Villain_C", ue.package(package));
				ue.add_property(villain, L"Rage", L"IntProperty", 0x30, 4);
				ue::UObject* taunt = ue.make_function(villain, L"Taunt");
				ue.add_property(taunt, L"Target", L"ObjectProperty", 0, 8);
				return reinterpret_cast<ue::UObject*>(villain);
			}
			if (package == L"/Game/Data/DT_Rows")
			{
				return reinterpret_cast<ue::UObject*>(ue.make_class(L"DT_Rows", ue.package(package)));
			}
			if (package == L"/Game/Odd/BP_Odd")
			{
				return ue.package(package);
			}
			if (package == L"/Game/Broken/BP_Broken")
			{
				return std::unexpected("no class for LoadClassAsset_Blocking");
			}
			return nullptr;
		};
	}
};

std::vector<Status> statuses(const ue::build_check::Result& result)
{
	std::vector<Status> out;
	for (const ue::build_check::EntryResult& checked : result.entries)
	{
		out.push_back(checked.status);
	}
	return out;
}

} // namespace

TEST_CASE("The build check resolves a journal's entries, loading the assets not there once each", "[ue][build_check]")
{
	World world;
	const std::vector<Entry> reference{
		{ Kind::property, L"/Game/Heroes/BP_Hero.BP_HeroBase_C", L"health" },
		{ Kind::function, L"/Game/Heroes/BP_Hero.BP_HeroBase_C", L"Attack" },
		{ Kind::property, L"/Game/Heroes/BP_Hero.BP_HeroBase_C.Attack", L"Target" },
		{ Kind::prefix, L"/Game/Heroes/BP_Hero.BP_HeroBase_C", L"Stat_" },
		{ Kind::object, L"", L"/game/heroes/bp_hero:bp_hero_c" },
		{ Kind::property, L"/Game/Heroes/BP_Hero.BP_HeroBase_C", L"Mana" },
		{ Kind::function, L"/Game/Heroes/BP_Hero.BP_HeroBase_C", L"Defend" },
		{ Kind::prefix, L"/Game/Heroes/BP_Hero.BP_HeroBase_C", L"Speed_" },
		{ Kind::property, L"/Game/Heroes/BP_Hero.BP_HeroBase_C.Block", L"Target" },
		{ Kind::property, L"/Game/Villains/BP_Villain.BP_Villain_C", L"Rage" },
		{ Kind::property, L"/Game/Villains/BP_Villain.BP_Villain_C.Taunt", L"Target" },
		{ Kind::object, L"", L"/Game/Data/DT_Rows.DT_Rows" },
		{ Kind::function, L"/Game/Gone/BP_Gone.BP_Gone_C", L"Fn" },
		{ Kind::property, L"/Game/Odd/BP_Odd.BP_Odd_C", L"Value" },
		{ Kind::property, L"/Game/Broken/BP_Broken.BP_Broken_C", L"Value" },
		{ Kind::property, L"/Script/Engine.Missing", L"Value" },
	};
	const ue::build_check::Result result = ue::build_check::run(reference, {}, world.loader());

	REQUIRE(result.entries.size() == reference.size());
	for (std::size_t i = 0; i < reference.size(); ++i)
	{
		CHECK(result.entries[i].entry == reference[i]);
	}
	CHECK(statuses(result)
		  == std::vector<Status>{ Status::found, Status::found, Status::found, Status::found, Status::found,
			  Status::member_missing, Status::member_missing, Status::member_missing, Status::owner_missing,
			  Status::found, Status::found, Status::found, Status::owner_not_loadable, Status::owner_missing,
			  Status::owner_not_loadable, Status::owner_missing });

	// Once per asset not loaded yet, a class by its "_C", never a /Script/ path
	CHECK(world.loads
		  == std::vector<Load>{ { L"/Game/Villains/BP_Villain", L"BP_Villain_C", true },
			  { L"/Game/Data/DT_Rows", L"DT_Rows", false }, { L"/Game/Gone/BP_Gone", L"BP_Gone_C", true },
			  { L"/Game/Odd/BP_Odd", L"BP_Odd_C", true }, { L"/Game/Broken/BP_Broken", L"BP_Broken_C", true } });
	REQUIRE(result.assets.size() == 5);
	CHECK(result.assets[0].path == L"/Game/Villains/BP_Villain.BP_Villain_C");
	CHECK(result.assets[0].loaded);
	CHECK(result.assets[2].path == L"/Game/Gone/BP_Gone.BP_Gone_C");
	CHECK_FALSE(result.assets[2].loaded);
	CHECK(result.assets[2].error.empty());
	CHECK(result.assets[3].loaded);
	CHECK_FALSE(result.assets[4].loaded);
	CHECK(result.assets[4].error == "no class for LoadClassAsset_Blocking");
}

TEST_CASE("The build check finds a hook's function by its own path, its class loaded first", "[ue][build_check]")
{
	World world;
	const std::vector<ue::hooks::Registered> hooks{
		{ L"/Game/Heroes/BP_Hero.BP_HeroBase_C:Attack", false },
		{ L"/game/heroes/bp_hero.bp_herobase_c.attack", false },
		{ L"/Game/Heroes/BP_Hero.BP_Hero_C:Attack", false },
		{ L"/Game/Heroes/BP_Hero.BP_HeroBase_C:Defend", false },
		{ L"/Game/Heroes/BP_Hero.BP_HeroBase_C", true },
		{ L"/Game/Villains/BP_Villain.BP_Villain_C:Taunt", false },
		{ L"/Game/Gone/BP_Gone.BP_Gone_C", true },
		{ L"/Script/Engine.Actor:K2_DestroyActor", false },
	};
	const ue::build_check::Result result = ue::build_check::run({}, hooks, world.loader());

	REQUIRE(result.hooks.size() == 7);
	CHECK(result.hooks[0].path == L"/Game/Heroes/BP_Hero.BP_HeroBase_C:Attack");
	CHECK(result.hooks[0].status == Status::found);
	// Inherited: the hook layer matches a Blueprint function by its own path, so this hook never fires
	CHECK(result.hooks[1].path == L"/Game/Heroes/BP_Hero.BP_Hero_C:Attack");
	CHECK(result.hooks[1].status == Status::member_missing);
	CHECK(result.hooks[2].status == Status::member_missing);
	CHECK(result.hooks[3].whole_class);
	CHECK(result.hooks[3].status == Status::found);
	CHECK(result.hooks[4].status == Status::found);
	CHECK(result.hooks[5].status == Status::owner_not_loadable);
	CHECK(result.hooks[6].status == Status::owner_missing);
	CHECK(world.loads
		  == std::vector<Load>{
			  { L"/Game/Villains/BP_Villain", L"BP_Villain_C", true }, { L"/Game/Gone/BP_Gone", L"BP_Gone_C", true } });
}

TEST_CASE(
	"The build check takes the first object under a path that is not garbage, as find_object does", "[ue][build_check]")
{
	World world;
	ue::UObject* package = world.ue.package(L"/Game/Twins/BP_Twin");
	ue::UClass* collected = world.ue.make_class(L"BP_Twin_C", package);
	world.ue.mark_garbage(reinterpret_cast<ue::UObject*>(collected));
	ue::UClass* live = world.ue.make_class(L"BP_Twin_C", package);
	world.ue.add_property(live, L"Value", L"IntProperty", 0x30, 4);

	const std::vector<Entry> reference{ { Kind::property, L"/Game/Twins/BP_Twin.BP_Twin_C", L"Value" } };
	const ue::build_check::Result result = ue::build_check::run(reference, {}, world.loader());
	CHECK(statuses(result) == std::vector<Status>{ Status::found });
	CHECK(world.loads.empty());
	CHECK(result.assets.empty());
}

TEST_CASE("The build check's own lookups are not journaled, and recording goes on after it", "[ue][build_check]")
{
	World world;
	const std::vector<Entry> reference{
		{ Kind::property, L"/Game/Heroes/BP_Hero.BP_HeroBase_C", L"Health" },
		{ Kind::function, L"/Game/Heroes/BP_Hero.BP_HeroBase_C", L"Attack" },
		{ Kind::property, L"/Game/Villains/BP_Villain.BP_Villain_C", L"Rage" },
	};
	const std::vector<ue::hooks::Registered> hooks{ { L"/Game/Heroes/BP_Hero.BP_HeroBase_C:Attack", false } };
	(void)ue::build_check::run(reference, hooks, world.loader());
	CHECK(ue::journal::take_new().empty());

	CHECK(ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(world.base), L"Health"));
	const std::vector<Entry> expected{ { Kind::property, L"/Game/Heroes/BP_Hero.BP_HeroBase_C", L"Health" } };
	CHECK(ue::journal::take_new() == expected);
}

TEST_CASE("A journal pause keeps out only its own thread's lookups", "[ue][journal]")
{
	World world;
	{
		const ue::journal::Pause pause;
		CHECK(ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(world.base), L"Health"));
		bool found = false;
		std::thread other(
			[&]
			{
				found = ue::reflection::find_function(world.hero, L"Attack") != nullptr;
			});
		other.join();
		CHECK(found);
	}
	const std::vector<Entry> expected{ { Kind::function, L"/Game/Heroes/BP_Hero.BP_HeroBase_C", L"Attack" } };
	CHECK(ue::journal::take_new() == expected);
}

TEST_CASE("The registered hooks are listed by the paths they were given", "[ue][hooks]")
{
	World world;
	auto function = ue::hooks::add(L"/Game/Heroes/BP_Hero.BP_HeroBase_C:Attack", {}, {}, {});
	auto whole = ue::hooks::add(L"/Game/Heroes/BP_Hero.BP_HeroBase_C", {}, {},
		{ .whole_class = true, .name_suffixes = {}, .name_prefixes = { L"ExecuteUbergraph_" } });
	REQUIRE(function);
	REQUIRE(whole);

	const auto listed = [](std::wstring_view path, bool whole_class)
	{
		return std::ranges::any_of(ue::hooks::registered(),
			[&](const ue::hooks::Registered& hook)
			{
				return hook.path == path && hook.whole_class == whole_class;
			});
	};
	CHECK(listed(L"/Game/Heroes/BP_Hero.BP_HeroBase_C:Attack", false));
	CHECK(listed(L"/Game/Heroes/BP_Hero.BP_HeroBase_C", true));
	function->reset();
	CHECK_FALSE(listed(L"/Game/Heroes/BP_Hero.BP_HeroBase_C:Attack", false));
}
