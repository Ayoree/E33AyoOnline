#include <e33/ue/dump_index.hpp>
#include <e33/ue/journal.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string_view>
#include <vector>

using namespace e33;
using ue::dump_index::Status;
using ue::journal::Entry;
using ue::journal::Kind;

namespace
{

// Two dumps of one game, taken at two places, in Dumper-7's form
constexpr std::string_view battle = "Object dump by Dumper-7\r\n"
									"\r\n"
									"5.4.4-68322+++streams+ProjectW-release-Sandfall\r\n"
									"\r\n"
									"Count: 15\r\n"
									"\r\n"
									"\r\n"
									"[00000000] {0x10000} Package CoreUObject\r\n"
									"[00000001] {0x10010} Class CoreUObject.Object\r\n"
									"[00000002] {0x10020} Package Engine\r\n"
									"[00000003] {0x10030} Class Engine.Actor\r\n"
									"[00000028] {0x10040}     StructProperty PrimaryActorTick\r\n"
									"[00000004] {0x10050} Function Engine.Actor.K2_DestroyActor\r\n"
									"[00000005] {0x10060} Package BP_Hero\r\n"
									"[00000006] {0x10070} BlueprintGeneratedClass BP_Hero.BP_Hero_C\r\n"
									"[00000670] {0x10080}     IntProperty Health\r\n"
									"[00000674] {0x10090}     IntProperty Stat_2_2A63D4C5433428900D69748563F50580\r\n"
									"[00000007] {0x100a0} Function BP_Hero.BP_Hero_C.Attack\r\n"
									"[00000000] {0x100b0}     ObjectProperty Target\r\n"
									"[00000008] {0x100c0} Function BP_Hero.BP_Hero_C.Register Dependency\r\n"
									"[00000000] {0x100d0}     StructProperty Character Bottom Location\r\n"
									"[00000009] {0x100e0} Package BP_Rival\r\n"
									"[0000000A] {0x100f0} BlueprintGeneratedClass BP_Rival.BP_Rival_C\r\n"
									"[00000670] {0x10100}     IntProperty Mana\r\n"
									"not a line of the dump\r\n"
									"[0000000B] {0x10110}  Class Engine.TwoSpaces\r\n"
									"[0000000C] {0x10120} Package Black\r\n"
									"[0000000D] {0x10130} Texture2D Black.Black\r\n"
									"[0000000E] {0x10140} Package Black\r\n";

constexpr std::string_view world_map = "Object dump by Dumper-7\n"
									   "\n"
									   "Count: 6\n"
									   "\n"
									   "[00000000] {0x20000} Package Engine\n"
									   "[00000001] {0x20010} Class Engine.Actor\n"
									   "[00000002] {0x20020} Package BP_Hero\n"
									   "[00000003] {0x20030} BlueprintGeneratedClass BP_Hero.BP_Hero_C\n"
									   "[00000670] {0x20040}     IntProperty Health\n"
									   "[00000004] {0x20050} Package BP_Esquie\n"
									   "[00000005] {0x20060} BlueprintGeneratedClass BP_Esquie.BP_Esquie_C\n"
									   "[00000670] {0x20070}     DoubleProperty Speed\n"
									   "[00000006] {0x20080} Package Sphere\n"
									   "[00000007] {0x20090} StaticMesh Sphere.Sphere\n";

Status status(const std::vector<ue::dump_index::Result>& results, const Entry& entry)
{
	for (const ue::dump_index::Result& result : results)
	{
		if (result.entry == entry)
		{
			return result.status;
		}
	}
	FAIL("no result for the entry");
	return Status::found;
}

} // namespace

TEST_CASE("A journal path in the dumps' form", "[ue][dump_index]")
{
	CHECK(ue::dump_index::dump_path(L"/Game/Heroes/BP_Hero.BP_Hero_C") == L"bp_hero.bp_hero_c");
	CHECK(ue::dump_index::dump_path(L"/Game/Heroes/BP_Hero.BP_Hero_C.Attack") == L"bp_hero.bp_hero_c.attack");
	CHECK(ue::dump_index::dump_path(L"/Game/Heroes/BP_Hero.BP_Hero_C:Attack") == L"bp_hero.bp_hero_c.attack");
	CHECK(ue::dump_index::dump_path(L"/Script/Engine.Actor") == L"engine.actor");
	CHECK(ue::dump_index::dump_path(L"/Game/Heroes/BP_Hero") == L"bp_hero");
	// Dumper-7 cuts every name at its last '/', not only the package's
	CHECK(ue::dump_index::dump_path(L"/Game/Heroes/BP_Hero.BP_Hero_C:A/DTrails") == L"bp_hero.bp_hero_c.dtrails");
}

TEST_CASE("A member whose name holds a slash is matched as the dumps cut it", "[ue][dump_index]")
{
	const Entry function{ Kind::function, L"/Game/Heroes/BP_Hero.BP_Hero_C", L"A/DTrails" };
	const Entry parameter{ Kind::property, L"/Game/Heroes/BP_Hero.BP_Hero_C.A/DTrails", L"Velocity" };
	const Entry property{ Kind::property, L"/Game/Heroes/BP_Hero.BP_Hero_C", L"Trail/Color" };
	const std::vector<Entry> entries{ function, parameter, property };

	ue::dump_index::Index index(entries);
	CHECK(index
			.add("[00000000] {0x1} Package BP_Hero\n"
				 "[00000001] {0x2} BlueprintGeneratedClass BP_Hero.BP_Hero_C\n"
				 "[00000670] {0x3}     StructProperty Color\n"
				 "[00000002] {0x4} Function BP_Hero.BP_Hero_C.DTrails\n"
				 "[00000000] {0x5}     StructProperty Velocity\n")
			.empty());
	const std::vector<ue::dump_index::Result> results = index.match();
	CHECK(status(results, function) == Status::found);
	CHECK(status(results, parameter) == Status::found);
	CHECK(status(results, property) == Status::found);
}

TEST_CASE(
	"The dumps' objects, functions and their own properties are read, an unreadable line named", "[ue][dump_index]")
{
	const Entry health{ Kind::property, L"/Game/Heroes/BP_Hero.BP_Hero_C", L"health" };
	const Entry stat{ Kind::prefix, L"/Game/Heroes/BP_Hero.BP_Hero_C", L"Stat_" };
	const Entry attack{ Kind::function, L"/Game/Heroes/BP_Hero.BP_Hero_C", L"Attack" };
	const Entry target{ Kind::property, L"/Game/Heroes/BP_Hero.BP_Hero_C.Attack", L"Target" };
	const Entry spaced{ Kind::function, L"/Game/Heroes/BP_Hero.BP_Hero_C", L"Register Dependency" };
	const Entry spaced_parameter{ Kind::property, L"/Game/Heroes/BP_Hero.BP_Hero_C.Register Dependency",
		L"Character Bottom Location" };
	const Entry native{ Kind::function, L"/Script/Engine.Actor", L"K2_DestroyActor" };
	const Entry native_property{ Kind::property, L"/Script/Engine.Actor", L"PrimaryActorTick" };
	const Entry object{ Kind::object, L"", L"/Script/CoreUObject.Object" };
	// Another class's property, and a property asked for as a function
	const Entry mana{ Kind::property, L"/Game/Heroes/BP_Hero.BP_Hero_C", L"Mana" };
	const Entry not_a_function{ Kind::function, L"/Game/Heroes/BP_Hero.BP_Hero_C", L"Health" };
	const std::vector<Entry> entries{ health, stat, attack, target, spaced, spaced_parameter, native, native_property,
		object, mana, not_a_function };

	ue::dump_index::Index index(entries);
	const std::vector<ue::dump_index::BadLine> bad = index.add(battle);
	REQUIRE(bad.size() == 2);
	CHECK(bad[0].number == 25);
	CHECK(bad[0].text == "not a line of the dump");
	CHECK(bad[1].number == 26);
	CHECK(bad[1].text == "[0000000B] {0x10110}  Class Engine.TwoSpaces");

	const std::vector<ue::dump_index::Result> results = index.match();
	REQUIRE(results.size() == entries.size());
	for (const Entry& entry :
		{ health, stat, attack, target, spaced, spaced_parameter, native, native_property, object })
	{
		CHECK(status(results, entry) == Status::found);
	}
	CHECK(status(results, mana) == Status::member_missing);
	CHECK(status(results, not_a_function) == Status::member_missing);

	// A property line before any object is not one of the dump's; those after an unreadable object line are not taken
	// for the object above's
	ue::dump_index::Index other(entries);
	const std::vector<ue::dump_index::BadLine> orphan
		= other.add("[00000670] {0x1}     IntProperty Health\n"
					"[00000000] {0x2} Package BP_Hero\n"
					"[00000001] {0x3} BlueprintGeneratedClass BP_Hero.BP_Hero_C\n"
					"[00000670] {0x4}     IntProperty Health\n"
					"[00000002] {0x5}  BlueprintGeneratedClass BP_Hero.BP_Broken_C\n"
					"[00000670] {0x6}     IntProperty Mana\n");
	REQUIRE(orphan.size() == 2);
	CHECK(orphan[0].number == 1);
	CHECK(orphan[1].number == 5);
	const std::vector<ue::dump_index::Result> other_results = other.match();
	CHECK(status(other_results, health) == Status::found);
	CHECK(status(other_results, mana) == Status::member_missing);
}

TEST_CASE("A journal is matched against several dumps: missing, not in the dumps, ambiguous", "[ue][dump_index]")
{
	const Entry health{ Kind::property, L"/Game/Heroes/BP_Hero.BP_Hero_C", L"Health" };
	const Entry speed{ Kind::property, L"/Game/WorldMap/BP_Esquie.BP_Esquie_C", L"Speed" };
	const Entry defend{ Kind::function, L"/Game/Heroes/BP_Hero.BP_Hero_C", L"Defend" };
	const Entry gone_class{ Kind::property, L"/Game/Heroes/BP_Hero.BP_HeroOld_C", L"Health" };
	const Entry gone_native{ Kind::object, L"", L"/Script/Engine.Gone" };
	const Entry villain{ Kind::property, L"/Game/Villains/BP_Villain.BP_Villain_C", L"Rage" };
	const Entry black{ Kind::object, L"", L"/Game/Textures/Black.Black" };
	const Entry black_other{ Kind::object, L"", L"/Game/Other/Black.Other" };
	const Entry sphere{ Kind::object, L"", L"/Game/Meshes/Sphere.Sphere" };
	// Both game instances appended it: one result
	const std::vector<Entry> entries{ health, speed, defend, gone_class, gone_native, villain, black, black_other,
		sphere, health };

	ue::dump_index::Index index(entries);
	CHECK(index.add(battle).size() == 2);
	CHECK(index.add(world_map).empty());
	const std::vector<ue::dump_index::Result> results = index.match();
	REQUIRE(results.size() == entries.size() - 1);
	CHECK(results.front().entry == health);
	CHECK(results.back().entry == sphere);

	// BP_Hero_C is in both dumps, Esquie in one: each one object
	CHECK(status(results, health) == Status::found);
	CHECK(status(results, speed) == Status::found);
	CHECK(status(results, defend) == Status::member_missing);
	// Their packages are in a dump, they are not
	CHECK(status(results, gone_class) == Status::owner_missing);
	CHECK(status(results, gone_native) == Status::owner_missing);
	CHECK(status(results, villain) == Status::not_in_dumps);
	// Two packages named Black in one dump: either could be /Game/Textures/Black or /Game/Other/Black
	CHECK(status(results, black) == Status::ambiguous);
	CHECK(status(results, black_other) == Status::ambiguous);
	CHECK(status(results, sphere) == Status::found);
}
