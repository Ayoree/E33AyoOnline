#include <e33/core/build.hpp>

#include "synthetic_image.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <format>

using e33::core::BuildId;
using e33::core::Guid;
using e33::core::KnownBuild;
using namespace e33::tests;

namespace
{

// CodeView stores the first three GUID fields in little-endian order.
constexpr CodeViewSpec game_record{
	{ 0xC3, 0xA7, 0xF4, 0x93, 0xC3, 0x19, 0x31, 0x0A, 0x38, 0x24, 0x1E, 0x46, 0x8A, 0x81, 0x0E, 0xEC },
	1,
};

constexpr BuildId game_build{ { 0x93f4a7c3, 0x19c3, 0x0a31, { 0x38, 0x24, 0x1e, 0x46, 0x8a, 0x81, 0x0e, 0xec } }, 1 };

constexpr std::array<std::uint8_t, 1> text{ 0xC3 };

} // namespace

TEST_CASE("BuildId is read from the CodeView record", "[core][build]")
{
	const SyntheticImage synthetic(text, game_record);
	const auto image = e33::core::pe::Image::parse(synthetic.data(), synthetic.size());
	REQUIRE(image);

	const auto id = e33::core::read_build_id(*image);
	REQUIRE(id);
	CHECK(*id == game_build);
}

TEST_CASE("An image without a CodeView record has no BuildId", "[core][build]")
{
	const SyntheticImage synthetic(text);
	const auto image = e33::core::pe::Image::parse(synthetic.data(), synthetic.size());
	REQUIRE(image);
	CHECK_FALSE(e33::core::read_build_id(*image));
}

TEST_CASE("BuildId formats the way debuggers print a PDB signature", "[core][build]")
{
	CHECK(std::format("{}", game_build.guid) == "93f4a7c3-19c3-0a31-3824-1e468a810eec");
	CHECK(std::format("{}", game_build) == "93f4a7c3-19c3-0a31-3824-1e468a810eec age 1");
	CHECK(std::format("{}", Guid{}) == "00000000-0000-0000-0000-000000000000");
}

TEST_CASE("Known builds are matched on both GUID and age", "[core][build]")
{
	constexpr std::array known{
		KnownBuild{ 100, { { 1, 2, 3, { 4, 5, 6, 7, 8, 9, 10, 11 } }, 1 } },
		KnownBuild{ 200, game_build },
	};

	const KnownBuild* found = e33::core::find_known_build(known, game_build);
	REQUIRE(found != nullptr);
	CHECK(found->steam_build_id == 200);

	BuildId other_age = game_build;
	other_age.age = 2;
	CHECK(e33::core::find_known_build(known, other_age) == nullptr);

	BuildId other_guid = game_build;
	other_guid.guid.data1 ^= 1;
	CHECK(e33::core::find_known_build(known, other_guid) == nullptr);

	CHECK(e33::core::find_known_build({}, game_build) == nullptr);
}
