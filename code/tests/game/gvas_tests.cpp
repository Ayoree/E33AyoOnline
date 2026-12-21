// The GVAS reader and the per-domain hashes.
#include "domains.hpp"
#include "gvas.hpp"
#include "gvas_builder.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <string>

using namespace e33::game;
using e33::tests::GvasBuilder;

namespace
{

std::string text_of(std::span<const std::byte> bytes)
{
	return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

} // namespace

TEST_CASE("the GVAS reader takes the header and slices each top-level property exactly", "[game][gvas]")
{
	GvasBuilder builder("/Game/Save/Test.Test_C");
	builder.int_property("Gold", 1234).name_property("MapToLoad", "Level_Lumiere").bool_property("IsMountInUse", true);
	const std::vector<std::byte> data = builder.finish();

	const auto file = gvas::read(data);
	REQUIRE(file);
	CHECK(file->header.file_version == 3);
	CHECK(file->header.ue5_version == 1012);
	CHECK(file->header.engine_minor == 4);
	CHECK(file->header.engine_branch == "++streams+Test-release");
	CHECK(file->header.custom_versions.size() == 20);
	CHECK(file->header.class_path == "/Game/Save/Test.Test_C");
	REQUIRE(file->properties.size() == 3);

	const gvas::Property& gold = file->properties[0];
	CHECK(gold.name == "Gold");
	CHECK(gold.type == "IntProperty");
	CHECK(gold.end - gold.value == 4);
	std::int32_t value = 0;
	std::memcpy(&value, data.data() + gold.value, 4);
	CHECK(value == 1234);
	CHECK(text_of(std::span(data).subspan(gold.begin + 4, 4)) == "Gold");
	CHECK(file->properties[1].begin == gold.end);

	CHECK(gvas::string_value(data, file->properties[1]) == "Level_Lumiere");
	CHECK(file->properties[2].type == "BoolProperty");
	CHECK(file->properties[2].value == file->properties[2].end); // a bool's value is in its tag
}

TEST_CASE("the GVAS reader skips the array index, the property GUID and an empty extension", "[game][gvas]")
{
	GvasBuilder builder;
	const std::array<std::byte, 4> value{};
	builder.property("Indexed", { { "IntProperty", 0 } }, value, GvasBuilder::flag_array_index, 2)
		.property("WithGuid", { { "IntProperty", 0 } }, value, GvasBuilder::flag_guid)
		.property("Extended", { { "IntProperty", 0 } }, value, GvasBuilder::flag_extensions)
		.guid_struct("NamedIDsStates")
		.map_property("Map", { { "a", 1 }, { "b", 2 } });
	const auto file = gvas::read(builder.finish());
	REQUIRE(file);
	REQUIRE(file->properties.size() == 5);
	for (const gvas::Property& property : file->properties)
	{
		CHECK(property.end > property.value);
	}
	CHECK(file->properties[3].type == "StructProperty");
	CHECK(file->properties[4].type == "MapProperty");
}

TEST_CASE("every cut of a GVAS file fails cleanly", "[game][gvas]")
{
	GvasBuilder builder;
	builder.int_property("Gold", 5).map_property("InventoryItems", { { "Potion", 3 } }).name_property("MapToLoad", "M");
	const std::vector<std::byte> data = builder.finish();
	// The four bytes after "None" are not read
	for (std::size_t size = 0; size + 4 < data.size(); ++size)
	{
		CHECK_FALSE(gvas::read(std::span(data).first(size)));
	}
	CHECK(gvas::read(data));
}

TEST_CASE("a GVAS file with a lying length, a foreign magic or an unknown extension is refused", "[game][gvas]")
{
	{
		std::vector<std::byte> data = GvasBuilder().finish();
		data[0] = std::byte{ 'X' };
		CHECK_FALSE(gvas::read(data));
	}
	{
		GvasBuilder builder;
		builder.raw(""); // properties start here
		builder.i32(0x7FFFFFF0); // a name length far past the end
		CHECK_FALSE(gvas::read(builder.finish()));
	}
	{
		GvasBuilder builder;
		builder.string("Gold");
		builder.string("IntProperty");
		builder.i32(-1); // a negative parameter count
		CHECK_FALSE(gvas::read(builder.finish()));
	}
	{
		GvasBuilder builder;
		builder.string("Gold");
		builder.string("IntProperty");
		builder.i32(0);
		builder.i32(-4); // a negative size
		builder.u8(0);
		CHECK_FALSE(gvas::read(builder.finish()));
	}
	{
		GvasBuilder builder;
		builder.string("Gold");
		builder.string("IntProperty");
		builder.i32(0);
		builder.i32(4);
		builder.u8(GvasBuilder::flag_extensions);
		builder.u8(0x02); // overridable information: not known to the reader
		builder.i32(0);
		CHECK_FALSE(gvas::read(builder.finish()));
	}
	{
		GvasBuilder builder;
		builder.string("Deep");
		for (int i = 0; i < 100; ++i)
		{
			builder.string("StructProperty");
			builder.i32(1);
		}
		CHECK_FALSE(gvas::read(builder.finish()));
	}
}

TEST_CASE("a GVAS name in UTF-16 is read", "[game][gvas]")
{
	GvasBuilder builder;
	builder.i32(-5);
	for (const char16_t c : std::u16string(u"Gold"))
	{
		builder.u16(static_cast<std::uint16_t>(c));
	}
	builder.u16(0);
	builder.string("IntProperty");
	builder.i32(0);
	builder.i32(4);
	builder.u8(0);
	builder.i32(9);
	const auto file = gvas::read(builder.finish());
	REQUIRE(file);
	REQUIRE(file->properties.size() == 1);
	CHECK(file->properties[0].name == "Gold");
}

TEST_CASE("the domain hashes do not depend on the order of the properties", "[game][domains]")
{
	GvasBuilder a;
	a.int_property("Gold", 10).map_property("InteractedObjects", { { "Chest_1", 1 } }).name_property("MapToLoad", "M");
	GvasBuilder b;
	b.name_property("MapToLoad", "M").map_property("InteractedObjects", { { "Chest_1", 1 } }).int_property("Gold", 10);
	const std::vector<std::byte> first = a.finish();
	const std::vector<std::byte> second = b.finish();
	const auto file_a = gvas::read(first);
	const auto file_b = gvas::read(second);
	REQUIRE(file_a);
	REQUIRE(file_b);
	CHECK(digest(*file_a, first).hashes == digest(*file_b, second).hashes);
}

TEST_CASE("only a hashed property changes its domain's hash", "[game][domains]")
{
	const auto hashes = [](std::int32_t gold, double time, std::int32_t chest)
	{
		GvasBuilder builder;
		std::array<std::byte, 8> time_bytes{};
		std::memcpy(time_bytes.data(), &time, 8);
		builder.int_property("Gold", gold)
			.property("TimePlayed", { { "DoubleProperty", 0 } }, time_bytes)
			.map_property("InteractedObjects", { { "Chest_1", chest } });
		const std::vector<std::byte> data = builder.finish();
		return digest(*gvas::read(data), data).hashes;
	};
	const Hashes base = hashes(10, 1.0, 1);
	CHECK(hashes(10, 99.0, 1) == base); // TimePlayed is left out
	const Hashes more_gold = hashes(11, 1.0, 1);
	CHECK(differing(more_gold, base) == 1u << static_cast<int>(Domain::inventory));
	const Hashes other_chest = hashes(10, 1.0, 0);
	CHECK(differing(other_chest, base) == 1u << static_cast<int>(Domain::world));
	CHECK(describe(differing(more_gold, other_chest)) == "inventory, world");
}

TEST_CASE("a property in no domain is reported, a left-out one is not", "[game][domains]")
{
	GvasBuilder builder;
	builder.int_property("SomethingNew", 1).int_property("SaveVersion", 8).int_property("Gold", 1);
	const std::vector<std::byte> data = builder.finish();
	const Digest result = digest(*gvas::read(data), data);
	REQUIRE(result.unknown.size() == 1);
	CHECK(result.unknown[0] == "SomethingNew");
	CHECK(domain_of("CharactersCollection") == Domain::party);
	CHECK(domain_of("NamedIDsStates") == Domain::story);
	CHECK_FALSE(domain_of("LastTransform"));
	CHECK(is_known("LastTransform"));
}
