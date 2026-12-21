// The build check's reference and report (mod/build_check.cpp, compiled in).
#include "build_check.hpp"
#include "synthetic_image.hpp"
#include "temp_dir.hpp"

#include <e33/core/pe.hpp>
#include <e33/core/sig.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

using namespace e33;
using e33::tests::SyntheticImage;
using e33::tests::TempDir;
using ue::build_check::Status;
using ue::journal::Entry;
using ue::journal::Kind;

namespace
{

namespace fs = std::filesystem;
using namespace std::chrono_literals;

constexpr core::BuildId build{ { 0x93f4a7c3, 0x19c3, 0x0a31, { 0x38, 0x24, 0x1e, 0x46, 0x8a, 0x81, 0x0e, 0xec } }, 1 };
constexpr char build_text[] = "93f4a7c3-19c3-0a31-3824-1e468a810eec-1";
constexpr std::array<core::KnownBuild, 1> known{ { { 23765773, build } } };

inline constexpr auto found_signature = core::sig::make("test.found", "11 22 ?? 44 55", core::sig::Need::required);
inline constexpr auto absent_signature = core::sig::make("test.absent", "DE AD BE EF", core::sig::Need::optional);
inline constexpr auto twice_signature = core::sig::make("test.twice", "AA BB CC DD", core::sig::Need::required);

// test.found at 0x1020, test.twice at 0x1040 and 0x1080, test.absent nowhere
core::sig::Report signatures()
{
	std::vector<std::uint8_t> text(0x100, 0xCC);
	const auto put = [&](std::size_t offset, std::initializer_list<std::uint8_t> bytes)
	{
		std::ranges::copy(bytes, text.begin() + static_cast<std::ptrdiff_t>(offset));
	};
	put(0x20, { 0x11, 0x22, 0x33, 0x44, 0x55 });
	put(0x40, { 0xAA, 0xBB, 0xCC, 0xDD });
	put(0x80, { 0xAA, 0xBB, 0xCC, 0xDD });
	const SyntheticImage synthetic(text);
	const auto image = core::pe::Image::parse(synthetic.data(), synthetic.size());
	REQUIRE(image);
	const std::array<const core::sig::Signature*, 3> list{ &found_signature, &absent_signature, &twice_signature };
	return core::sig::scan(*image, list);
}

ue::build_check::Result result()
{
	ue::build_check::Result result;
	result.entries = {
		{ { Kind::property, L"/Game/Heroes/BP_Hero.BP_Hero_C", L"Health" }, Status::found },
		{ { Kind::function, L"/Game/Heroes/BP_Hero.BP_Hero_C", L"Defend" }, Status::member_missing },
		{ { Kind::object, L"", L"/Game/Data/DT_Gone.DT_Gone" }, Status::owner_missing },
		{ { Kind::property, L"/Game/Villains/BP_Villain.BP_Villain_C", L"Rage" }, Status::member_missing },
		{ { Kind::property, L"/Game/Heroes/BP_Hero.BP_Hero_C", L"Mana" }, Status::member_missing },
		{ { Kind::prefix, L"/Game/Gone/BP_Gone.BP_Gone_C", L"Stat_" }, Status::owner_not_loadable },
		{ { Kind::object, L"", L"/Game/Heroes/BP_Hero.BP_Hero_C" }, Status::found },
	};
	result.hooks = {
		{ L"/Game/Heroes/BP_Hero.BP_Hero_C:Attack", false, Status::found },
		{ L"/Game/Heroes/BP_Hero.BP_Hero_C:Defend", false, Status::member_missing },
		{ L"/Game/Gone/BP_Gone.BP_Gone_C", true, Status::owner_not_loadable },
	};
	result.assets = {
		{ L"/Game/Villains/BP_Villain.BP_Villain_C", true, "" },
		{ L"/Game/Gone/BP_Gone.BP_Gone_C", false, "" },
		{ L"/Game/Broken/BP_Broken.BP_Broken_C", false, "no class for LoadClassAsset_Blocking" },
	};
	return result;
}

// A journal's file, written `age` before now
void journal(const fs::path& path, std::string_view text, std::chrono::hours age)
{
	std::ofstream(path, std::ios::binary) << text;
	fs::last_write_time(path, fs::file_time_type::clock::now() - age);
}

} // namespace

TEST_CASE("The check's reference is the newest other build's journal, else this build's own", "[mod][build_check]")
{
	TempDir dir;
	const fs::path older = dir.path() / L"names-23000000.txt";
	const fs::path newer = dir.path() / L"names-OTHER-2.txt";
	const fs::path own = dir.path() / L"names-23765773.txt";
	const fs::path guid = dir.path() / L"names-93f4a7c3-19c3-0a31-3824-1e468a810eec-1.txt";
	journal(older, "build\tolder-1\nproperty\t/Game/A/B.B_C\tOld\n", 9h);
	journal(newer,
		"build\tnewer-2\nproperty\t/Game/A/B.B_C\tNew\nproperty\t/Game/A/B.B_C\tNew\nfunction\t/Game/A/B.B_C\tFn\n",
		8h);
	// Newer still, but no journal of another build: no build line, this build's under another name, not a journal's
	// name
	journal(dir.path() / L"names-1.txt", "property\t/Game/A/B.B_C\tNoBuild\n", 7h);
	journal(guid, std::string("build\t") + build_text + "\nproperty\t/Game/A/B.B_C\tGuid\n", 6h);
	journal(own, std::string("build\t") + build_text + "\nproperty\t/Game/A/B.B_C\tOwn\n", 5h);
	journal(dir.path() / L"other.txt", "build\tlatest-3\nproperty\t/Game/A/B.B_C\tOther\n", 4h);

	const auto reference = [&]
	{
		return mod::build_check::pick_reference(dir.path(), build_text, L"names-23765773.txt");
	};
	auto picked = reference();
	REQUIRE(picked);
	CHECK(picked->path == newer);
	CHECK(picked->build == "newer-2");
	// A name both game instances appended is checked once
	CHECK(picked->entries
		  == std::vector<Entry>{
			  { Kind::property, L"/Game/A/B.B_C", L"New" }, { Kind::function, L"/Game/A/B.B_C", L"Fn" } });

	fs::remove(newer);
	picked = reference();
	REQUIRE(picked);
	CHECK(picked->path == older);

	fs::remove(older);
	picked = reference();
	REQUIRE(picked);
	CHECK(picked->path == own);
	CHECK(picked->entries == std::vector<Entry>{ { Kind::property, L"/Game/A/B.B_C", L"Own" } });

	// This build's file under its other name is never the reference
	fs::remove(own);
	CHECK_FALSE(reference());
	CHECK_FALSE(mod::build_check::pick_reference(dir.path() / L"missing", build_text, L"names-23765773.txt"));
}

TEST_CASE("The check's report lists what did not resolve, grouped, with the counts", "[mod][build_check]")
{
	const core::sig::Report scanned = signatures();
	const ue::build_check::Result checked = result();

	const mod::build_check::Counts counts = mod::build_check::count(scanned, checked);
	CHECK(counts.signatures == 3);
	CHECK(counts.signatures_found == 1);
	CHECK(counts.hooks == 3);
	CHECK(counts.hooks_found == 1);
	CHECK(counts.names == 7);
	CHECK(counts.names_found == 2);
	CHECK(counts.owners_loaded == 1);
	CHECK(counts.owners_not_loadable == 2);
	CHECK(counts.failed() == 9);

	CHECK(mod::build_check::describe(build_text, known)
		  == "Steam build 23765773 (93f4a7c3-19c3-0a31-3824-1e468a810eec-1)");
	CHECK(mod::build_check::describe("other-2", known) == "other-2, not a known build");
	CHECK(mod::build_check::reference_text(nullptr, known) == "none");
	const mod::build_check::Reference reference{ L"D:/debug/names-OTHER-2.txt", "other-2",
		{ { Kind::property, L"/Game/A/B.B_C", L"X" }, { Kind::function, L"/Game/A/B.B_C", L"Y" } } };

	const mod::build_check::Header header{ "0.1.0 (Debug)", mod::build_check::describe(build_text, known),
		mod::build_check::reference_text(&reference, known), 1234ms };
	CHECK(mod::build_check::report_text(header, scanned, checked)
		  == "E33AyoOnline build check\n"
			 "Mod: 0.1.0 (Debug)\n"
			 "Build: Steam build 23765773 (93f4a7c3-19c3-0a31-3824-1e468a810eec-1)\n"
			 "Reference: names-OTHER-2.txt (other-2, not a known build), 2 names\n"
			 "Took: 1234 ms\n"
			 "\n"
			 "Signatures: 1 of 3 found\n"
			 "  test.found (required): rva 0x1020\n"
			 "  test.absent (optional): not found\n"
			 "  test.twice (required): ambiguous, hits at 0x1040 0x1080\n"
			 "\n"
			 "Hooks\n"
			 "  member missing: /Game/Heroes/BP_Hero.BP_Hero_C:Defend\n"
			 "  owner not loadable: /Game/Gone/BP_Gone.BP_Gone_C (whole class)\n"
			 "  1 of 3 resolved\n"
			 "\n"
			 "Names\n"
			 "  member missing\n"
			 "    /Game/Heroes/BP_Hero.BP_Hero_C\n"
			 "      function Defend\n"
			 "      property Mana\n"
			 "    /Game/Villains/BP_Villain.BP_Villain_C\n"
			 "      property Rage\n"
			 "  owner missing\n"
			 "    object /Game/Data/DT_Gone.DT_Gone\n"
			 "  owner not loadable\n"
			 "    /Game/Gone/BP_Gone.BP_Gone_C\n"
			 "      prefix Stat_\n"
			 "  object: 1 found, 1 owner missing\n"
			 "  function: 0 found, 1 member missing\n"
			 "  property: 1 found, 2 member missing\n"
			 "  prefix: 0 found, 1 owner not loadable\n"
			 "  2 of 7 found\n"
			 "\n"
			 "Owners loaded: 1\n"
			 "  /Game/Villains/BP_Villain.BP_Villain_C\n"
			 "\n"
			 "Owners not loadable: 2\n"
			 "  /Game/Gone/BP_Gone.BP_Gone_C: the load gave nothing\n"
			 "  /Game/Broken/BP_Broken.BP_Broken_C: no class for LoadClassAsset_Blocking\n");
}

TEST_CASE("The check's report is named by the build as the journal is, and the time", "[mod][build_check]")
{
	const core::log::Timestamp time{ 2026, 10, 19, 22, 5, 9, 123 };
	CHECK(mod::build_check::report_name(build, known.data(), time) == L"build-check-23765773-20261019-220509.txt");
	CHECK(mod::build_check::report_name(build, nullptr, time)
		  == L"build-check-93f4a7c3-19c3-0a31-3824-1e468a810eec-1-20261019-220509.txt");
}
