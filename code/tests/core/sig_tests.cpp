#include <e33/core/sig.hpp>

#include "synthetic_image.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <initializer_list>
#include <string>
#include <vector>

namespace sig = e33::core::sig;
using namespace e33::tests;

namespace
{

constexpr auto pattern_of(std::string_view text)
{
	return sig::parse_pattern(text);
}

// Compile-time checks: a valid literal parses, and its contents are what the text says
static_assert(sig::pattern("48 8B 05").size == 3);
static_assert(sig::pattern("48 8b 05").bytes[1] == 0x8B);
static_assert(!sig::pattern("48 ?? 05").fixed[1]);
static_assert(sig::pattern("48 ? 05").size == 3);
static_assert(sig::pattern("  48   8B ").size == 2);
static_assert(pattern_of("").error() == sig::PatternError::empty);
static_assert(pattern_of("   ").error() == sig::PatternError::empty);
static_assert(pattern_of("?? ??").error() == sig::PatternError::no_fixed_byte);
static_assert(pattern_of("4").error() == sig::PatternError::bad_token);
static_assert(pattern_of("488B").error() == sig::PatternError::bad_token);
static_assert(pattern_of("4G").error() == sig::PatternError::bad_token);
static_assert(pattern_of("???").error() == sig::PatternError::bad_token);

constexpr std::size_t text_size = 0x800;

// A ".text" of 0xCC with byte runs written into it at chosen offsets
class TextBuilder
{
public:
	TextBuilder() : m_text(text_size, 0xCC)
	{}

	TextBuilder& put(std::size_t offset, std::initializer_list<std::uint8_t> bytes)
	{
		std::copy(bytes.begin(), bytes.end(), m_text.begin() + static_cast<std::ptrdiff_t>(offset));
		return *this;
	}

	[[nodiscard]] SyntheticImage image() const
	{
		return SyntheticImage(m_text);
	}

private:
	std::vector<std::uint8_t> m_text;
};

sig::Report scan_one(const SyntheticImage& synthetic, const sig::Signature& signature)
{
	const auto image = e33::core::pe::Image::parse(synthetic.data(), synthetic.size());
	REQUIRE(image);
	const std::array<const sig::Signature*, 1> list{ &signature };
	return sig::scan(*image, list);
}

inline constexpr auto plain = sig::make("test.plain", "11 22 ?? 44 55", sig::Need::required);
inline constexpr auto absent = sig::make("test.absent", "DE AD BE EF 01", sig::Need::optional);
inline constexpr auto wildcard_first = sig::make("test.wildcard_first", "?? ?? 77 88 99", sig::Need::required);
inline constexpr auto wildcard_last = sig::make("test.wildcard_last", "AA BB CC ?? ??", sig::Need::required);
inline constexpr auto call_target
	= sig::make("test.call", "E8 ?? ?? ?? ?? 90 90 91", sig::Need::required, sig::rip(1, 5));
inline constexpr auto lea_target
	= sig::make("test.lea", "48 8D 05 ?? ?? ?? ?? 91 92", sig::Need::required, sig::rip(3, 7));
inline constexpr auto shifted
	= sig::make("test.shifted", "A1 A2 A3 A4", sig::Need::required, sig::add(0x10), sig::add(-4));
inline constexpr auto chained
	= sig::make("test.chained", "B1 ?? ?? ?? ?? B2", sig::Need::required, sig::rip(1, 5), sig::add(2));
inline constexpr auto elsewhere = sig::make("test.elsewhere", "11 22 ?? 44 55", sig::Need::optional);

static_assert(plain.step_count == 0);
static_assert(shifted.step_count == 2);
static_assert(shifted.steps[0].kind == sig::Step::Kind::add && shifted.steps[0].first == 0x10);
static_assert(call_target.steps[0].kind == sig::Step::Kind::rip && call_target.steps[0].second == 5);
static_assert(plain.section == ".text");

} // namespace

TEST_CASE("A unique pattern is found at its RVA", "[core][sig]")
{
	const auto synthetic = TextBuilder().put(0x120, { 0x11, 0x22, 0x99, 0x44, 0x55 }).image();
	const auto report = scan_one(synthetic, plain);

	REQUIRE(report.entries().size() == 1);
	CHECK(report.entries()[0].outcome == sig::Outcome::found);
	CHECK(report.rva(plain) == text_rva + 0x120);
	CHECK(report.complete());
	CHECK(report.find(plain) == &report.entries()[0]);
}

TEST_CASE("A missing pattern is reported as not found", "[core][sig]")
{
	const auto synthetic = TextBuilder().put(0x120, { 0x11, 0x22, 0x99, 0x44, 0x56 }).image();
	const auto report = scan_one(synthetic, plain);

	CHECK(report.entries()[0].outcome == sig::Outcome::not_found);
	CHECK_FALSE(report.rva(plain));
	CHECK_FALSE(report.complete());
}

TEST_CASE("A pattern that matches twice is ambiguous and lists the hits", "[core][sig]")
{
	const auto synthetic = TextBuilder()
							   .put(0x100, { 0x11, 0x22, 0x00, 0x44, 0x55 })
							   .put(0x300, { 0x11, 0x22, 0xFF, 0x44, 0x55 })
							   .image();
	const auto report = scan_one(synthetic, plain);

	const sig::Entry& entry = report.entries()[0];
	CHECK(entry.outcome == sig::Outcome::ambiguous);
	REQUIRE(entry.hits == 2);
	CHECK(entry.hit_rvas[0] == text_rva + 0x100);
	CHECK(entry.hit_rvas[1] == text_rva + 0x300);
	CHECK_FALSE(report.rva(plain));
}

TEST_CASE("Overlapping hits are all counted", "[core][sig]")
{
	constexpr auto repeating = sig::make("test.repeating", "AB AB AB", sig::Need::optional);
	const auto synthetic = TextBuilder().put(0x40, { 0xAB, 0xAB, 0xAB, 0xAB }).image();
	const auto report = scan_one(synthetic, repeating);

	CHECK(report.entries()[0].outcome == sig::Outcome::ambiguous);
	CHECK(report.entries()[0].hits == 2);
}

TEST_CASE("Hits are capped at the number the report keeps", "[core][sig]")
{
	constexpr auto frequent = sig::make("test.frequent", "CC", sig::Need::optional);
	const auto synthetic = TextBuilder().image();
	const auto report = scan_one(synthetic, frequent);

	CHECK(report.entries()[0].outcome == sig::Outcome::ambiguous);
	CHECK(report.entries()[0].hits == sig::max_reported_hits);
}

TEST_CASE("A match at the very start and the very end of the section is found", "[core][sig]")
{
	SECTION("start")
	{
		const auto synthetic = TextBuilder().put(0, { 0x11, 0x22, 0x00, 0x44, 0x55 }).image();
		CHECK(scan_one(synthetic, plain).rva(plain) == text_rva);
	}

	SECTION("end")
	{
		const auto synthetic = TextBuilder().put(text_size - 5, { 0x11, 0x22, 0x00, 0x44, 0x55 }).image();
		CHECK(scan_one(synthetic, plain).rva(plain) == text_rva + text_size - 5);
	}

	SECTION("a match cut off by the end of the section is not a match")
	{
		const auto synthetic = TextBuilder().put(text_size - 4, { 0x11, 0x22, 0x00, 0x44 }).image();
		CHECK(scan_one(synthetic, plain).entries()[0].outcome == sig::Outcome::not_found);
	}
}

TEST_CASE("Wildcards at the edges of a pattern keep the match start right", "[core][sig]")
{
	SECTION("leading wildcards, match at the start of the section")
	{
		const auto synthetic = TextBuilder().put(0, { 0x01, 0x02, 0x77, 0x88, 0x99 }).image();
		CHECK(scan_one(synthetic, wildcard_first).rva(wildcard_first) == text_rva);
	}

	SECTION("leading wildcards would start before the section")
	{
		const auto synthetic = TextBuilder().put(0, { 0x77, 0x88, 0x99 }).image();
		CHECK(scan_one(synthetic, wildcard_first).entries()[0].outcome == sig::Outcome::not_found);
	}

	SECTION("trailing wildcards, match at the end of the section")
	{
		const auto synthetic = TextBuilder().put(text_size - 5, { 0xAA, 0xBB, 0xCC, 0x01, 0x02 }).image();
		CHECK(scan_one(synthetic, wildcard_last).rva(wildcard_last) == text_rva + text_size - 5);
	}

	SECTION("trailing wildcards would run past the section")
	{
		const auto synthetic = TextBuilder().put(text_size - 3, { 0xAA, 0xBB, 0xCC }).image();
		CHECK(scan_one(synthetic, wildcard_last).entries()[0].outcome == sig::Outcome::not_found);
	}
}

TEST_CASE("rip resolves a rel32 forward and backward", "[core][sig]")
{
	SECTION("call forward")
	{
		// target = match + 5 + 0x100
		const auto synthetic = TextBuilder().put(0x50, { 0xE8, 0x00, 0x01, 0x00, 0x00, 0x90, 0x90, 0x91 }).image();
		CHECK(scan_one(synthetic, call_target).rva(call_target) == text_rva + 0x50 + 5 + 0x100);
	}

	SECTION("call backward")
	{
		// -0x40 = 0xFFFFFFC0
		const auto synthetic = TextBuilder().put(0x200, { 0xE8, 0xC0, 0xFF, 0xFF, 0xFF, 0x90, 0x90, 0x91 }).image();
		CHECK(scan_one(synthetic, call_target).rva(call_target) == text_rva + 0x200 + 5 - 0x40);
	}

	SECTION("lea with the displacement after a three byte opcode")
	{
		// target = match + 7 + 0x1000, into .rdata
		const auto synthetic
			= TextBuilder().put(0x10, { 0x48, 0x8D, 0x05, 0x00, 0x10, 0x00, 0x00, 0x91, 0x92 }).image();
		CHECK(scan_one(synthetic, lea_target).rva(lea_target) == text_rva + 0x10 + 7 + 0x1000);
	}
}

TEST_CASE("rip that leaves the image is a failed step, not a wild address", "[core][sig]")
{
	SECTION("past the end")
	{
		const auto synthetic = TextBuilder().put(0x50, { 0xE8, 0xFF, 0xFF, 0xFF, 0x7F, 0x90, 0x90, 0x91 }).image();
		CHECK(scan_one(synthetic, call_target).entries()[0].outcome == sig::Outcome::bad_step);
	}

	SECTION("before the start")
	{
		const auto synthetic = TextBuilder().put(0x50, { 0xE8, 0x00, 0x00, 0x00, 0x80, 0x90, 0x90, 0x91 }).image();
		CHECK(scan_one(synthetic, call_target).entries()[0].outcome == sig::Outcome::bad_step);
	}
}

TEST_CASE("Steps run in order", "[core][sig]")
{
	SECTION("add then add")
	{
		const auto synthetic = TextBuilder().put(0x60, { 0xA1, 0xA2, 0xA3, 0xA4 }).image();
		CHECK(scan_one(synthetic, shifted).rva(shifted) == text_rva + 0x60 + 0x10 - 4);
	}

	SECTION("rip then add")
	{
		const auto synthetic = TextBuilder().put(0x70, { 0xB1, 0x10, 0x00, 0x00, 0x00, 0xB2 }).image();
		CHECK(scan_one(synthetic, chained).rva(chained) == text_rva + 0x70 + 5 + 0x10 + 2);
	}
}

TEST_CASE("A signature for a section the image lacks is reported", "[core][sig]")
{
	constexpr auto in_missing = sig::make("test.missing_section", "11 22", sig::Need::required);
	constexpr auto in_rdata = []
	{
		auto signature = sig::make("test.rdata", "52 53 44 53", sig::Need::optional);
		signature.section = ".rdata";
		return signature;
	}();

	const auto synthetic = TextBuilder().image();
	auto image = e33::core::pe::Image::parse(synthetic.data(), synthetic.size());
	REQUIRE(image);

	auto missing = in_missing;
	missing.section = ".nope";
	const std::array<const sig::Signature*, 1> list{ &missing };
	CHECK(sig::scan(*image, list).entries()[0].outcome == sig::Outcome::no_section);

	const std::array<const sig::Signature*, 1> rdata_list{ &in_rdata };
	CHECK(sig::scan(*image, rdata_list).entries()[0].outcome == sig::Outcome::not_found);
}

TEST_CASE("A report is complete when every required signature was found", "[core][sig]")
{
	const auto synthetic = TextBuilder().put(0x120, { 0x11, 0x22, 0x99, 0x44, 0x55 }).image();
	const auto image = e33::core::pe::Image::parse(synthetic.data(), synthetic.size());
	REQUIRE(image);

	SECTION("a missing optional signature does not matter")
	{
		const std::array<const sig::Signature*, 2> list{ &plain, &absent };
		const auto report = sig::scan(*image, list);
		CHECK(report.complete());
		CHECK(report.entries().size() == 2);
		CHECK_FALSE(report.rva(absent));
	}

	SECTION("a missing required signature does")
	{
		const std::array<const sig::Signature*, 2> list{ &plain, &wildcard_first };
		CHECK_FALSE(sig::scan(*image, list).complete());
	}

	SECTION("results are looked up by the object, not by the name")
	{
		const std::array<const sig::Signature*, 1> list{ &plain };
		const auto report = sig::scan(*image, list);
		CHECK(report.find(plain) != nullptr);
		CHECK(report.find(elsewhere) == nullptr);
	}
}

TEST_CASE("The scanner finds a pattern in the test executable's own code", "[core][sig]")
{
	// The first bytes of this function, copied at run time and turned into a pattern, must find themselves
	const auto module = e33::core::pe::Image::from_loaded_module(GetModuleHandleW(nullptr));
	REQUIRE(module);
	const auto* text = module->find_section(".text");
	REQUIRE(text != nullptr);

	const auto bytes = module->section_bytes(*text);
	REQUIRE(bytes.size() > 4096);
	// 20 bytes from the middle of the section, made into a pattern by hand
	std::string literal;
	for (std::size_t i = 0; i < 20; ++i)
	{
		literal += std::format("{:02X} ", static_cast<unsigned>(bytes[bytes.size() / 2 + i]));
	}
	const auto pattern = sig::parse_pattern(literal);
	REQUIRE(pattern);

	sig::Signature signature{ .name = "test.self", .pattern = *pattern };
	const std::array<const sig::Signature*, 1> list{ &signature };
	const auto report = sig::scan(*module, list);
	// Identical code can repeat (padding, templates), so ambiguity is fine; a miss is not
	CHECK(report.entries()[0].hits >= 1);
}
