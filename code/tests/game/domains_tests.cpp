// Per-domain hashes: maps and sets whose entries the reader can split hash in any order.
#include "domains.hpp"
#include "gvas.hpp"
#include "gvas_builder.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace e33::game;
using e33::tests::GvasBuilder;

namespace
{

using TypeNode = GvasBuilder::TypeNode;

void append_i32(std::vector<std::byte>& out, std::int32_t value)
{
	const auto at = out.size();
	out.resize(at + 4);
	std::memcpy(out.data() + at, &value, 4);
}

// A container value: no keys to remove, then the entries as given.
std::vector<std::byte> container(const std::vector<std::vector<std::byte>>& entries)
{
	std::vector<std::byte> out;
	append_i32(out, 0);
	append_i32(out, static_cast<std::int32_t>(entries.size()));
	for (const std::vector<std::byte>& entry : entries)
	{
		out.insert(out.end(), entry.begin(), entry.end());
	}
	return out;
}

std::vector<std::byte> guid_bool(int key, bool value)
{
	std::vector<std::byte> entry(16, std::byte{ 0 });
	entry[0] = static_cast<std::byte>(key);
	entry.push_back(std::byte{ static_cast<std::uint8_t>(value ? 1 : 0) });
	return entry;
}

std::vector<std::byte> name_bool(const std::string& key, bool value)
{
	std::vector<std::byte> entry = GvasBuilder::fstring(key);
	entry.push_back(std::byte{ static_cast<std::uint8_t>(value ? 1 : 0) });
	return entry;
}

const std::vector<TypeNode> flags_type{ { "MapProperty", 2 }, { "StructProperty", 1 }, { "Guid", 1 },
	{ "/Script/CoreUObject", 0 }, { "BoolProperty", 0 } };
const std::vector<TypeNode> name_bool_type{ { "MapProperty", 2 }, { "NameProperty", 0 }, { "BoolProperty", 0 } };
const std::vector<TypeNode> struct_value_type{ { "MapProperty", 2 }, { "NameProperty", 0 }, { "StructProperty", 1 },
	{ "S_Thing", 1 }, { "/Game/S_Thing", 0 } };
const std::vector<TypeNode> name_set_type{ { "SetProperty", 1 }, { "NameProperty", 0 } };

// One tagged property as a struct's field: name, type, size, flags, value.
std::vector<std::byte> field(
	const std::string& name, const std::vector<TypeNode>& type, std::span<const std::byte> value)
{
	std::vector<std::byte> out = GvasBuilder::fstring(name);
	for (const auto& [node, parameters] : type)
	{
		const std::vector<std::byte> text = GvasBuilder::fstring(node);
		out.insert(out.end(), text.begin(), text.end());
		append_i32(out, parameters);
	}
	append_i32(out, static_cast<std::int32_t>(value.size()));
	out.push_back(std::byte{ 0 });
	out.insert(out.end(), value.begin(), value.end());
	return out;
}

// A struct value: its fields, then None.
std::vector<std::byte> fields(const std::vector<std::vector<std::byte>>& list)
{
	std::vector<std::byte> out;
	for (const std::vector<std::byte>& one : list)
	{
		out.insert(out.end(), one.begin(), one.end());
	}
	const std::vector<std::byte> none = GvasBuilder::fstring("None");
	out.insert(out.end(), none.begin(), none.end());
	return out;
}

// A character: a name key, then a struct with its health and its skills (an array of names).
std::vector<std::byte> character(const std::string& key, std::int32_t health, const std::vector<std::string>& skills)
{
	std::vector<std::byte> entry = GvasBuilder::fstring(key);
	std::vector<std::byte> health_bytes;
	append_i32(health_bytes, health);
	std::vector<std::byte> skill_bytes;
	append_i32(skill_bytes, static_cast<std::int32_t>(skills.size()));
	for (const std::string& skill : skills)
	{
		const std::vector<std::byte> text = GvasBuilder::fstring(skill);
		skill_bytes.insert(skill_bytes.end(), text.begin(), text.end());
	}
	const std::vector<std::byte> value = fields({ field("Health", { { "IntProperty", 0 } }, health_bytes),
		field("Skills", { { "ArrayProperty", 1 }, { "NameProperty", 0 } }, skill_bytes) });
	entry.insert(entry.end(), value.begin(), value.end());
	return entry;
}

Hashes hashes_of(const std::vector<std::byte>& file)
{
	const auto read = gvas::read(file);
	REQUIRE(read);
	return digest(*read, file).hashes;
}

std::size_t index(Domain domain)
{
	return static_cast<std::size_t>(domain);
}

} // namespace

TEST_CASE("the flags hash the same whatever order they were added in", "[game][domains]")
{
	GvasBuilder ab;
	ab.property("NamedIDsStates", flags_type, container({ guid_bool(1, true), guid_bool(2, false) }), 0x08);
	GvasBuilder ba;
	ba.property("NamedIDsStates", flags_type, container({ guid_bool(2, false), guid_bool(1, true) }), 0x08);
	GvasBuilder changed;
	changed.property("NamedIDsStates", flags_type, container({ guid_bool(2, true), guid_bool(1, true) }), 0x08);

	const Hashes first = hashes_of(ab.finish());
	CHECK(first[index(Domain::story)] == hashes_of(ba.finish())[index(Domain::story)]);
	CHECK(first[index(Domain::story)] != hashes_of(changed.finish())[index(Domain::story)]);
}

TEST_CASE("maps with name keys and sets split too", "[game][domains]")
{
	const auto world_of = [](const std::vector<std::vector<std::byte>>& entries)
	{
		GvasBuilder builder;
		builder.property("GPE_States", name_bool_type, container(entries));
		return hashes_of(builder.finish())[index(Domain::world)];
	};
	CHECK(world_of({ name_bool("Door", true), name_bool("Lift", false) })
		  == world_of({ name_bool("Lift", false), name_bool("Door", true) }));

	const auto set_of = [](const std::vector<std::vector<std::byte>>& entries)
	{
		GvasBuilder builder;
		builder.property("ActivatedChallengeIDs", name_set_type, container(entries));
		return hashes_of(builder.finish())[index(Domain::story)];
	};
	CHECK(set_of({ GvasBuilder::fstring("A"), GvasBuilder::fstring("B") })
		  == set_of({ GvasBuilder::fstring("B"), GvasBuilder::fstring("A") }));
}

TEST_CASE("struct values are walked to their fields, and names compare without case", "[game][domains]")
{
	const auto party_of = [](const std::vector<std::vector<std::byte>>& entries)
	{
		GvasBuilder builder;
		builder.property("CharactersCollection", struct_value_type, container(entries));
		return hashes_of(builder.finish())[index(Domain::party)];
	};
	const std::vector<std::byte> gustave = character("Gustave", 100, { "Overcharge" });
	const std::vector<std::byte> lune = character("Lune", 80, { "ThunderFall", "Immolation" });
	const std::uint64_t party = party_of({ gustave, lune });
	CHECK(party_of({ lune, gustave }) == party);
	// Each process spells a name the way it met it first
	CHECK(party_of({ gustave, character("Lune", 80, { "Thunderfall", "Immolation" }) }) == party);
	CHECK(party_of({ gustave, character("lune", 80, { "ThunderFall", "Immolation" }) }) == party);
	// A real difference still shows
	CHECK(party_of({ gustave, character("Lune", 79, { "ThunderFall", "Immolation" }) }) != party);
	CHECK(party_of({ gustave, character("Lune", 80, { "Immolation", "ThunderFall" }) }) != party); // arrays keep order

	// A string is not a name: its case counts
	const auto area_of = [](const std::string& area)
	{
		GvasBuilder builder;
		builder.property("ExplorationProgression", { { "StrProperty", 0 } }, GvasBuilder::fstring(area));
		return hashes_of(builder.finish())[index(Domain::story)];
	};
	CHECK(area_of("Meadows") != area_of("meadows"));
}

TEST_CASE("the differences name the hashed properties that differ", "[game][domains]")
{
	const auto file = [](bool second_flag, bool with_party, bool swapped, const std::string& area)
	{
		GvasBuilder builder;
		builder.int_property("Gold", 10).property("AreaName", { { "StrProperty", 0 } }, GvasBuilder::fstring(area));
		std::vector<std::vector<std::byte>> flags{ guid_bool(2, second_flag), guid_bool(1, true) };
		if (swapped)
		{
			std::swap(flags[0], flags[1]);
		}
		builder.property("NamedIDsStates", flags_type, container(flags), 0x08);
		if (with_party)
		{
			builder.int_property("CurrentParty", 1);
		}
		return builder.finish();
	};
	const std::vector<std::byte> host = file(false, true, false, "Meadows");
	const std::vector<std::byte> here = file(true, false, false, "Meadows");
	const auto host_file = gvas::read(host);
	const auto here_file = gvas::read(here);
	REQUIRE(host_file);
	REQUIRE(here_file);
	const std::vector<Difference> found = differences(*host_file, host, *here_file, here);
	REQUIRE(found.size() == 2);
	CHECK(found[0].property == "CurrentParty");
	CHECK(found[0].domain == Domain::party);
	CHECK(found[0].here == 0);
	CHECK(found[1].property == "NamedIDsStates");
	CHECK(found[1].host == found[1].here);

	// Order alone, and properties outside the domains, are no difference
	const std::vector<std::byte> other_area = file(false, true, true, "Elsewhere");
	const auto other_file = gvas::read(other_area);
	REQUIRE(other_file);
	CHECK(differences(*host_file, host, *other_file, other_area).empty());
}

TEST_CASE("a differing map names its entries by key, names without case", "[game][domains]")
{
	const auto file = [](const std::vector<std::pair<std::string, std::int32_t>>& interacted)
	{
		GvasBuilder builder;
		builder.map_property("InteractedObjects", interacted);
		return builder.finish();
	};
	const std::vector<std::byte> host = file({ { "Chest_A", 1 }, { "Lever_B", 0 }, { "Door_C", 1 } });
	const std::vector<std::byte> here = file({ { "chest_a", 1 }, { "Lever_B", 1 }, { "Rope_D", 0 } });
	const auto host_file = gvas::read(host);
	const auto here_file = gvas::read(here);
	REQUIRE(host_file);
	REQUIRE(here_file);
	const std::vector<Difference> found = differences(*host_file, host, *here_file, here);
	REQUIRE(found.size() == 1);
	CHECK(found[0].only_host == std::vector<std::string>{ "door_c" });
	CHECK(found[0].only_here == std::vector<std::string>{ "rope_d" });
	CHECK(found[0].changed == std::vector<std::string>{ "lever_b" });

	// Left out of a digest, a property differs in no domain, and is not named as differing either
	const auto host_digest = digest(*host_file, host, left_out_after_battle);
	const auto here_digest = digest(*here_file, here, left_out_after_battle);
	CHECK(host_digest.hashes == here_digest.hashes);
	CHECK(digest(*host_file, host).hashes != digest(*here_file, here).hashes);
	CHECK(differences(*host_file, host, *here_file, here, left_out_after_battle).empty());
}

TEST_CASE("the arrays the save fills from a map's values hash in any order", "[game][domains]")
{
	// A gear item's handle, as WeaponProgressions holds it: its ID and level
	const auto handle = [](const std::string& id, std::int32_t level)
	{
		std::vector<std::byte> level_bytes;
		append_i32(level_bytes, level);
		return fields({ field("DefinitionID_3_60EB24664894755B19F4EBA18A21AF1A", { { "NameProperty", 0 } },
							GvasBuilder::fstring(id)),
			field("CurrentLevel_6_227A00644D035BDD595B2D86C8455B71", { { "IntProperty", 0 } }, level_bytes) });
	};
	const std::vector<TypeNode> handles_type{ { "ArrayProperty", 1 }, { "StructProperty", 1 },
		{ "S_WeaponInstanceHandle", 1 }, { "/Game/S_WeaponInstanceHandle", 0 } };
	const auto array = [](const std::vector<std::vector<std::byte>>& elements)
	{
		std::vector<std::byte> out;
		append_i32(out, static_cast<std::int32_t>(elements.size()));
		for (const std::vector<std::byte>& element : elements)
		{
			out.insert(out.end(), element.begin(), element.end());
		}
		return out;
	};
	const auto inventory_of = [&](const std::vector<std::vector<std::byte>>& elements)
	{
		GvasBuilder builder;
		builder.property("WeaponProgressions", handles_type, array(elements));
		return hashes_of(builder.finish())[index(Domain::inventory)];
	};
	const std::uint64_t inventory = inventory_of({ handle("Lanceram", 3), handle("Chevalam", 1) });
	CHECK(inventory_of({ handle("Chevalam", 1), handle("Lanceram", 3) }) == inventory);
	CHECK(inventory_of({ handle("Chevalam", 2), handle("Lanceram", 3) }) != inventory);
	CHECK(inventory_of({ handle("Lanceram", 3) }) != inventory);

	// Any other array keeps its order
	const auto party_of = [&](const std::vector<std::string>& names)
	{
		std::vector<std::vector<std::byte>> elements;
		for (const std::string& name : names)
		{
			elements.push_back(GvasBuilder::fstring(name));
		}
		GvasBuilder builder;
		builder.property("CurrentParty", { { "ArrayProperty", 1 }, { "NameProperty", 0 } }, array(elements));
		return hashes_of(builder.finish())[index(Domain::party)];
	};
	CHECK(party_of({ "Gustave", "Lune" }) != party_of({ "Lune", "Gustave" }));
}

TEST_CASE("the revealed map and a level's unlocked rest points hash in any order", "[game][domains]")
{
	const auto array = [](const std::vector<std::vector<std::byte>>& elements)
	{
		std::vector<std::byte> out;
		append_i32(out, static_cast<std::int32_t>(elements.size()));
		for (const std::vector<std::byte>& element : elements)
		{
			out.insert(out.end(), element.begin(), element.end());
		}
		return out;
	};
	const auto sections_of = [&](const std::vector<int>& sections)
	{
		std::vector<std::vector<std::byte>> elements;
		for (const int section : sections)
		{
			elements.push_back({ static_cast<std::byte>(section) });
		}
		GvasBuilder builder;
		builder.property("UnlockedMapSections", { { "ArrayProperty", 1 }, { "ByteProperty", 0 } }, array(elements));
		return hashes_of(builder.finish())[index(Domain::world)];
	};
	const std::uint64_t sections = sections_of({ 3, 17, 40 });
	CHECK(sections_of({ 40, 3, 17 }) == sections);
	CHECK(sections_of({ 40, 3, 18 }) != sections);

	// A level's S_LevelSpawnPointsData: its name, and its rest points' tags, each a GameplayTag struct
	const auto level = [&](const std::string& name, const std::vector<std::string>& tags)
	{
		std::vector<std::vector<std::byte>> elements;
		for (const std::string& tag : tags)
		{
			elements.push_back(fields({ field("TagName", { { "NameProperty", 0 } }, GvasBuilder::fstring(tag)) }));
		}
		return fields({ field("LevelAssetName_7_D872F94549A7C2601ECF70AC3C4BAB27", { { "NameProperty", 0 } },
							GvasBuilder::fstring(name)),
			field("SpawnPointTags_3_511D41A44873049B1F83559F7CCBA8D7",
				{ { "ArrayProperty", 1 }, { "StructProperty", 1 }, { "GameplayTag", 1 },
					{ "/Script/GameplayTags", 0 } },
				array(elements)) });
	};
	const auto spawn_points_of = [&](const std::vector<std::vector<std::byte>>& levels)
	{
		GvasBuilder builder;
		builder.property("UnlockedSpawnPoints",
			{ { "ArrayProperty", 1 }, { "StructProperty", 1 }, { "S_LevelSpawnPointsData", 1 },
				{ "/Game/S_LevelSpawnPointsData", 0 } },
			array(levels));
		return hashes_of(builder.finish())[index(Domain::world)];
	};
	const std::uint64_t spawn_points
		= spawn_points_of({ level("Lumiere", { "SpawnPoint.Lumiere.Square", "SpawnPoint.Lumiere.Harbour" }),
			level("SpringMeadows", { "SpawnPoint.Meadows.Entrance" }) });
	CHECK(spawn_points_of({ level("SpringMeadows", { "SpawnPoint.Meadows.Entrance" }),
			  level("Lumiere", { "SpawnPoint.Lumiere.Harbour", "SpawnPoint.Lumiere.Square" }) })
		  == spawn_points);
	CHECK(spawn_points_of({ level("Lumiere", { "SpawnPoint.Lumiere.Square" }),
			  level("SpringMeadows", { "SpawnPoint.Meadows.Entrance" }) })
		  != spawn_points);
	CHECK(spawn_points_of({ level("Lumiere", { "SpawnPoint.Lumiere.Square", "SpawnPoint.Lumiere.Harbour" }),
			  level("SpringMeadows", { "SpawnPoint.Meadows.Exit" }) })
		  != spawn_points);

	// The levels visited keep their order
	const auto visited_of = [&](const std::vector<std::string>& names)
	{
		std::vector<std::vector<std::byte>> elements;
		for (const std::string& name : names)
		{
			elements.push_back(GvasBuilder::fstring(name));
		}
		GvasBuilder builder;
		builder.property("VisitedLevelRowNames", { { "ArrayProperty", 1 }, { "NameProperty", 0 } }, array(elements));
		return hashes_of(builder.finish())[index(Domain::world)];
	};
	CHECK(visited_of({ "Lumiere", "SpringMeadows" }) != visited_of({ "SpringMeadows", "Lumiere" }));
}

TEST_CASE("the exploration and world map capacities hash in any order", "[game][domains]")
{
	const auto names = [](const std::string& enumeration, const std::vector<int>& values)
	{
		std::vector<std::byte> out;
		append_i32(out, static_cast<std::int32_t>(values.size()));
		for (const int value : values)
		{
			const std::vector<std::byte> text
				= GvasBuilder::fstring(std::format("{}::NewEnumerator{}", enumeration, value));
			out.insert(out.end(), text.begin(), text.end());
		}
		return out;
	};
	const auto enums_type = [](const std::string& enumeration) -> std::vector<TypeNode>
	{
		return { { "ArrayProperty", 1 }, { "ByteProperty", 1 }, { enumeration, 1 }, { "/Game/" + enumeration, 0 } };
	};
	// FExplorationProgression_SaveState: the two lists and free aim's damage level between them
	const auto story_of = [&](const std::vector<int>& exploration, const std::vector<int>& world_map)
	{
		std::vector<std::byte> level;
		append_i32(level, 2);
		const std::vector<std::byte> value
			= fields({ field("ExplorationCapacities_22_D278AAE341C821F118686B81FD83BBB0",
						   enums_type("E_ExplorationCapacity"), names("E_ExplorationCapacity", exploration)),
				field("FreeAimDamageLevel_4_CE1A4941408FA32FC2731D9BF52F53EC", { { "IntProperty", 0 } }, level),
				field("WorldMapCapacities_18_A3C2B46042CDC1AD2B027BB41415D062",
					enums_type("E_WorldMapExplorationCapacity"), names("E_WorldMapExplorationCapacity", world_map)) });
		GvasBuilder builder;
		builder.property("ExplorationProgression",
			{ { "StructProperty", 1 }, { "FExplorationProgression_SaveState", 1 },
				{ "/Game/FExplorationProgression_SaveState", 0 } },
			value);
		return hashes_of(builder.finish())[index(Domain::story)];
	};
	const std::uint64_t story = story_of({ 0, 4, 6 }, { 1, 3 });
	CHECK(story_of({ 6, 0, 4 }, { 3, 1 }) == story);
	CHECK(story_of({ 0, 4, 5 }, { 1, 3 }) != story);
	CHECK(story_of({ 0, 4, 6 }, { 1, 2 }) != story);
	CHECK(story_of({ 0, 4 }, { 1, 3 }) != story);
}

TEST_CASE("the character a player walks as is not part of the party's hash", "[game][domains]")
{
	const auto party_of = [](const std::string& walking)
	{
		GvasBuilder builder;
		builder.property("CurrentCharacterWorld", { { "NameProperty", 0 } }, GvasBuilder::fstring(walking));
		return hashes_of(builder.finish())[index(Domain::party)];
	};
	CHECK(party_of("Frey") == party_of("Lune"));
}

TEST_CASE("the 99 Gestrals' map is part of the world's hash, under the save's own name", "[game][domains]")
{
	const auto world_of = [](bool found)
	{
		GvasBuilder builder;
		builder.property("99Gestrals", name_bool_type, container({ name_bool("Gestral_1", found) }));
		const std::vector<std::byte> file = builder.finish();
		const auto read = gvas::read(file);
		REQUIRE(read);
		return digest(*read, file);
	};
	const Digest found = world_of(true);
	CHECK(found.unknown.empty());
	CHECK(found.hashes[index(Domain::world)] != world_of(false).hashes[index(Domain::world)]);
	CHECK(domain_of("99Gestrals") == Domain::world);
}

TEST_CASE("whether a player rides Esquie is not part of the world's hash", "[game][domains]")
{
	const auto world_of = [](bool riding)
	{
		GvasBuilder builder;
		builder.name_property("MapToLoad", "Level_WorldMap").bool_property("IsMountInUse", riding);
		return hashes_of(builder.finish())[index(Domain::world)];
	};
	CHECK(world_of(true) == world_of(false));
	CHECK(is_known("IsMountInUse"));
	CHECK_FALSE(domain_of("IsMountInUse"));
}

TEST_CASE("the AP a hero kept from its last battle is not part of the party's hash", "[game][domains]")
{
	const auto party_of = [](const std::string& field_name, float ap, std::int32_t health)
	{
		std::vector<std::byte> ap_bytes(4);
		std::memcpy(ap_bytes.data(), &ap, 4);
		std::vector<std::byte> health_bytes;
		append_i32(health_bytes, health);
		std::vector<std::byte> lune = GvasBuilder::fstring("Lune");
		const std::vector<std::byte> value = fields({ field("Health", { { "IntProperty", 0 } }, health_bytes),
			field(field_name, { { "FloatProperty", 0 } }, ap_bytes) });
		lune.insert(lune.end(), value.begin(), value.end());
		GvasBuilder builder;
		builder.property("CharactersCollection", struct_value_type, container({ lune }));
		return hashes_of(builder.finish())[index(Domain::party)];
	};
	const std::string current_mp = "CurrentMP_57_41D543664CC0A23407A2D4B4D32029F6";
	CHECK(party_of(current_mp, 6.0f, 80) == party_of(current_mp, 3.0f, 80));
	CHECK(party_of(current_mp, 6.0f, 80) == party_of("currentmp_57_41d543664cc0a23407a2d4b4d32029f6", 3.0f, 80));
	CHECK(party_of(current_mp, 6.0f, 80) != party_of(current_mp, 6.0f, 79));
	CHECK(party_of("CurrentHP_58_0", 6.0f, 80) != party_of("CurrentHP_58_0", 3.0f, 80));
}

TEST_CASE("the party hash ignores the order of learned skills and equipped Luminas", "[game][domains]")
{
	// Loading a save can reorder both lists without changing the character.
	const auto names = [](const std::vector<std::string>& list)
	{
		std::vector<std::byte> out;
		append_i32(out, static_cast<std::int32_t>(list.size()));
		for (const std::string& name : list)
		{
			const std::vector<std::byte> text = GvasBuilder::fstring(name);
			out.insert(out.end(), text.begin(), text.end());
		}
		return out;
	};
	const std::vector<TypeNode> names_type{ { "ArrayProperty", 1 }, { "NameProperty", 0 } };
	const auto hero = [&](const std::string& key, std::int32_t health, const std::vector<std::string>& skills,
						  const std::vector<std::string>& luminas, const std::vector<std::string>& equipped)
	{
		std::vector<std::byte> entry = GvasBuilder::fstring(key);
		std::vector<std::byte> health_bytes;
		append_i32(health_bytes, health);
		const std::vector<std::byte> value = fields({ field("CurrentHP_58_0", { { "IntProperty", 0 } }, health_bytes),
			field("UnlockedSkills_197_FAA1BD934F68CFC542FB048E3C0F3592", names_type, names(skills)),
			field("EquippedPassiveEffects_176_BE669BB547A1E730FDBF5AB2F0675853", names_type, names(luminas)),
			field("EquippedSkills_201_05B6B5E9490E2586B23751B11CDA521F", names_type, names(equipped)) });
		entry.insert(entry.end(), value.begin(), value.end());
		return entry;
	};
	const auto file = [](const std::vector<std::vector<std::byte>>& heroes)
	{
		GvasBuilder builder;
		builder.property("CharactersCollection", struct_value_type, container(heroes));
		return builder.finish();
	};
	const auto party_of = [&](const std::vector<std::vector<std::byte>>& heroes)
	{
		return hashes_of(file(heroes))[index(Domain::party)];
	};
	const std::vector<std::byte> lune = hero("Lune", 80, { "Immolation" }, {}, { "Immolation" });
	const std::vector<std::string> equipped{ "ChalierRelentlessSword", "Sanctuary" };
	const std::vector<std::byte> live
		= hero("Monoco", 120, { "ChalierRelentlessSword", "DemineurThunderStrike", "Sanctuary", "BrulerAnchorSmash" },
			{ "CriticalBurn", "AutoShell" }, equipped);
	const std::vector<std::byte> loaded
		= hero("Monoco", 120, { "BrulerAnchorSmash", "ChalierRelentlessSword", "DemineurThunderStrike", "Sanctuary" },
			{ "AutoShell", "CriticalBurn" }, equipped);
	const std::uint64_t party = party_of({ lune, live });
	CHECK(party_of({ lune, loaded }) == party);
	// Missing entries and changes to equipped skill slots must still affect the hash.
	CHECK(party_of({ lune, hero("Monoco", 120, { "ChalierRelentlessSword", "DemineurThunderStrike", "Sanctuary" },
							   { "CriticalBurn", "AutoShell" }, equipped) })
		  != party);
	CHECK(party_of({ lune, hero("Monoco", 120,
							   { "ChalierRelentlessSword", "DemineurThunderStrike", "Sanctuary", "BrulerAnchorSmash" },
							   { "CriticalBurn" }, equipped) })
		  != party);
	CHECK(party_of({ lune, hero("Monoco", 120,
							   { "ChalierRelentlessSword", "DemineurThunderStrike", "Sanctuary", "BrulerAnchorSmash" },
							   { "CriticalBurn", "AutoShell" }, { "Sanctuary", "ChalierRelentlessSword" }) })
		  != party);

	// Only the hero whose HP changed should appear in the diff.
	const std::vector<std::byte> host = file({ lune, live });
	const std::vector<std::byte> here = file({ hero("Lune", 79, { "Immolation" }, {}, { "Immolation" }), loaded });
	const auto host_file = gvas::read(host);
	const auto here_file = gvas::read(here);
	REQUIRE(host_file);
	REQUIRE(here_file);
	const std::vector<Difference> found = differences(*host_file, host, *here_file, here);
	REQUIRE(found.size() == 1);
	CHECK(found[0].changed == std::vector<std::string>{ "lune" });
}

TEST_CASE("a value the hash cannot parse counts as its bytes", "[game][domains]")
{
	const auto story_of = [](const std::vector<std::vector<std::byte>>& entries, bool broken)
	{
		std::vector<std::byte> value = container(entries);
		if (broken)
		{
			value[4] = std::byte{ 5 }; // claims five entries
		}
		GvasBuilder builder;
		builder.property("NamedIDsStates", flags_type, value, 0x08);
		return hashes_of(builder.finish())[index(Domain::story)];
	};
	const std::vector<std::byte> first = guid_bool(1, true);
	const std::vector<std::byte> second = guid_bool(2, true);
	CHECK(story_of({ first, second }, true) != 0);
	CHECK(story_of({ first, second }, true) != story_of({ second, first }, true));
	CHECK(story_of({ first, second }, false) == story_of({ second, first }, false));
}
