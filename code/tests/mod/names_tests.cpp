// The name journal's file (mod/names.cpp, compiled in) over the synthetic UE.
#include "names.hpp"
#include "synthetic_ue.hpp"
#include "temp_dir.hpp"

#include <e33/ue/journal.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

using namespace e33;
using e33::tests::SyntheticUe;
using e33::tests::TempDir;

namespace
{

namespace fs = std::filesystem;

constexpr core::BuildId build{ { 0x93f4a7c3, 0x19c3, 0x0a31, { 0x38, 0x24, 0x1e, 0x46, 0x8a, 0x81, 0x0e, 0xec } }, 1 };
constexpr char build_text[] = "93f4a7c3-19c3-0a31-3824-1e468a810eec-1";

// A class with two members to look up; recording is turned off again at the end of the test case.
struct World
{
	SyntheticUe ue;
	ue::UClass* hero = nullptr;

	World()
	{
		e33::ue::names::init(ue.pool());
		e33::ue::objects::init(ue.array());
		ue::journal::clear();
		hero = ue.make_class(L"BP_Hero_C", ue.package(L"/Game/Heroes/BP_Hero"));
		ue.add_property(hero, L"Health", L"IntProperty", 0x30, 4);
		ue.make_function(hero, L"Attack");
	}

	~World()
	{
		ue::journal::enable(false);
		ue::journal::clear();
	}

	void look_up() const
	{
		CHECK(ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(hero), L"Health"));
		CHECK(ue::reflection::find_function(hero, L"Attack") != nullptr);
	}
};

void write(const fs::path& path, std::string_view text)
{
	std::ofstream(path, std::ios::binary) << text;
}

std::string read(const fs::path& path)
{
	std::ifstream stream(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };
}

} // namespace

TEST_CASE("The journal's file is named by the Steam build when known, else by the exe's identity", "[mod][names]")
{
	const core::KnownBuild known{ 23765773, build };
	CHECK(mod::names::file_name(build, &known) == L"names-23765773.txt");
	CHECK(mod::names::file_name(build, nullptr) == L"names-93f4a7c3-19c3-0a31-3824-1e468a810eec-1.txt");
	CHECK(mod::names::identity(build) == build_text);
}

TEST_CASE("A run appends only the names its build's file did not have", "[mod][names]")
{
	World world;
	TempDir dir;
	const fs::path path = dir.path() / L"names-23765773.txt";
	const std::string before
		= std::string("build\t") + build_text + "\nproperty\t/Game/Heroes/BP_Hero.BP_Hero_C\tHealth\n";
	write(path, before);

	mod::names::Recorder recorder(path, build_text);
	CHECK(ue::journal::enabled());
	CHECK(recorder.count() == 1);
	world.look_up();
	CHECK(recorder.flush());
	CHECK(read(path) == before + "function\t/Game/Heroes/BP_Hero.BP_Hero_C\tAttack\n");
	CHECK(recorder.count() == 2);

	world.look_up();
	CHECK(recorder.flush());
	CHECK(read(path) == before + "function\t/Game/Heroes/BP_Hero.BP_Hero_C\tAttack\n");
}

TEST_CASE("A file that is not this build's journal is started over with this build's line", "[mod][names]")
{
	World world;
	TempDir dir;
	const std::string expected = std::string("build\t") + build_text
								 + "\nproperty\t/Game/Heroes/BP_Hero.BP_Hero_C\tHealth\n"
								   "function\t/Game/Heroes/BP_Hero.BP_Hero_C\tAttack\n";

	SECTION("another build's")
	{
		const fs::path path = dir.path() / L"names-23765773.txt";
		write(path, "build\tother\nproperty\t/Game/Heroes/BP_Hero.BP_Hero_C\tHealth\n");
		mod::names::Recorder recorder(path, build_text);
		CHECK(recorder.count() == 0);
		world.look_up();
		CHECK(recorder.flush());
		CHECK(read(path) == expected);
	}
	SECTION("none yet, in a folder not made yet")
	{
		const fs::path path = dir.path() / L"debug" / L"names-23765773.txt";
		mod::names::Recorder recorder(path, build_text);
		CHECK(recorder.flush());
		CHECK_FALSE(fs::exists(path));
		world.look_up();
		CHECK(recorder.flush());
		CHECK(read(path) == expected);
	}
	SECTION("deleted while the game runs")
	{
		const fs::path path = dir.path() / L"names-23765773.txt";
		mod::names::Recorder recorder(path, build_text);
		CHECK(ue::reflection::find_class(L"/Game/Heroes/BP_Hero.BP_Hero_C") == world.hero);
		CHECK(recorder.flush());
		fs::remove(path);
		world.look_up();
		CHECK(recorder.flush());
		CHECK(read(path) == expected);
	}
}

TEST_CASE("Two game instances started together write one journal", "[mod][names]")
{
	World world;
	TempDir dir;
	const fs::path path = dir.path() / L"names-23765773.txt";
	// Both read the folder before either writes: neither finds a journal of this build
	mod::names::Recorder first(path, build_text);
	mod::names::Recorder second(path, build_text);
	world.look_up();
	CHECK(first.flush());
	CHECK(ue::reflection::find_class(L"/Game/Heroes/BP_Hero.BP_Hero_C") == world.hero);
	CHECK(second.flush());
	CHECK(read(path)
		  == std::string("build\t") + build_text
				 + "\nproperty\t/Game/Heroes/BP_Hero.BP_Hero_C\tHealth\n"
				   "function\t/Game/Heroes/BP_Hero.BP_Hero_C\tAttack\n"
				   "object\t/Game/Heroes/BP_Hero.BP_Hero_C\n");
}

TEST_CASE("While another game instance writes the journal, the names wait for a later tick", "[mod][names]")
{
	World world;
	TempDir dir;
	const fs::path path = dir.path() / L"names-23765773.txt";
	mod::names::Recorder recorder(path, build_text);
	world.look_up();

	// The other instance's write holds the file as this one's does
	const HANDLE other = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	REQUIRE(other != INVALID_HANDLE_VALUE);
	CHECK_FALSE(recorder.flush());
	CloseHandle(other);

	CHECK(recorder.flush());
	CHECK(read(path)
		  == std::string("build\t") + build_text
				 + "\nproperty\t/Game/Heroes/BP_Hero.BP_Hero_C\tHealth\n"
				   "function\t/Game/Heroes/BP_Hero.BP_Hero_C\tAttack\n");
}

TEST_CASE("A line a write cut short is dropped before the next names", "[mod][names]")
{
	World world;
	TempDir dir;
	const fs::path path = dir.path() / L"names-23765773.txt";
	const std::string whole
		= std::string("build\t") + build_text + "\nproperty\t/Game/Heroes/BP_Hero.BP_Hero_C\tHealth\n";
	write(path, whole + "function\t/Game/Heroes/BP_Hero.BP_Hero_C\tAtt");

	mod::names::Recorder recorder(path, build_text);
	world.look_up();
	CHECK(recorder.flush());
	CHECK(read(path) == whole + "function\t/Game/Heroes/BP_Hero.BP_Hero_C\tAttack\n");
}

TEST_CASE("The names a write could not take go with the next tick's write", "[mod][names]")
{
	World world;
	TempDir dir;
	const fs::path path = dir.path() / L"names-23765773.txt";
	fs::create_directories(path);

	mod::names::Recorder recorder(path, build_text);
	world.look_up();
	CHECK_FALSE(recorder.flush());
	CHECK(recorder.count() == 2);

	fs::remove(path);
	// Written at the next tick, whether it adds a name or not
	CHECK(recorder.flush());
	CHECK(read(path)
		  == std::string("build\t") + build_text
				 + "\nproperty\t/Game/Heroes/BP_Hero.BP_Hero_C\tHealth\n"
				   "function\t/Game/Heroes/BP_Hero.BP_Hero_C\tAttack\n");
	CHECK(ue::reflection::find_class(L"/Game/Heroes/BP_Hero.BP_Hero_C") == world.hero);
	CHECK(recorder.flush());
	CHECK(read(path)
		  == std::string("build\t") + build_text
				 + "\nproperty\t/Game/Heroes/BP_Hero.BP_Hero_C\tHealth\n"
				   "function\t/Game/Heroes/BP_Hero.BP_Hero_C\tAttack\n"
				   "object\t/Game/Heroes/BP_Hero.BP_Hero_C\n");
	CHECK(recorder.count() == 3);
}
