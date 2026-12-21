#include <e33/core/version.hpp>

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>

using e33::core::Version;

template<> struct Catch::StringMaker<Version>
{
	static std::string convert(const Version& version)
	{
		return std::format("{}", version);
	}
};

TEST_CASE("mod_version matches the project version", "[core][version]")
{
	constexpr Version expected{ E33_EXPECTED_VERSION_MAJOR, E33_EXPECTED_VERSION_MINOR, E33_EXPECTED_VERSION_PATCH };
	CHECK(e33::core::mod_version() == expected);
}

TEST_CASE("Version formats as major.minor.patch", "[core][version]")
{
	CHECK(std::format("{}", Version{ 1, 2, 3 }) == "1.2.3");
	CHECK(std::format("{}", Version{ 10, 0, 65535 }) == "10.0.65535");
}

TEST_CASE("Version orders by major, then minor, then patch", "[core][version]")
{
	CHECK(Version{ 1, 0, 0 } > Version{ 0, 9, 9 });
	CHECK(Version{ 1, 2, 0 } > Version{ 1, 1, 9 });
	CHECK(Version{ 1, 2, 3 } > Version{ 1, 2, 2 });
	CHECK(Version{ 1, 2, 3 } == Version{ 1, 2, 3 });
}
