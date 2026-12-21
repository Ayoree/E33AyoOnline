#include <e33/core/files.hpp>

#include "temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <set>
#include <string>

using e33::core::files::remove_oldest;
using e33::tests::TempDir;

namespace
{

void touch(const std::filesystem::path& path)
{
	std::ofstream(path) << "x";
}

std::set<std::string> names_in(const std::filesystem::path& directory)
{
	std::set<std::string> names;
	for (const auto& entry : std::filesystem::directory_iterator(directory))
	{
		names.insert(entry.path().filename().string());
	}
	return names;
}

} // namespace

TEST_CASE("remove_oldest keeps the newest files by name", "[core][files]")
{
	TempDir dir;
	for (const char* name : { "E33AyoOnline-1.log", "E33AyoOnline-2.log", "E33AyoOnline-3.log", "E33AyoOnline-4.log" })
	{
		touch(dir.path() / name);
	}

	CHECK(remove_oldest(dir.path(), L"E33AyoOnline-", L".log", 2) == 2);
	CHECK(names_in(dir.path()) == std::set<std::string>{ "E33AyoOnline-3.log", "E33AyoOnline-4.log" });
}

TEST_CASE("remove_oldest leaves files that do not match", "[core][files]")
{
	TempDir dir;
	for (const char* name :
		{ "E33AyoOnline-1.log", "E33AyoOnline-2.log", "E33AyoOnline-1.dmp", "other.log", "E33AyoOnline-3.log.bak" })
	{
		touch(dir.path() / name);
	}
	std::filesystem::create_directory(dir.path() / "E33AyoOnline-0.log");

	CHECK(remove_oldest(dir.path(), L"E33AyoOnline-", L".log", 1) == 1);
	CHECK(names_in(dir.path())
		  == std::set<std::string>{ "E33AyoOnline-0.log", "E33AyoOnline-1.dmp", "E33AyoOnline-2.log",
			  "E33AyoOnline-3.log.bak", "other.log" });
}

TEST_CASE("remove_oldest does nothing when there are few files or no directory", "[core][files]")
{
	TempDir dir;
	touch(dir.path() / "E33AyoOnline-1.log");

	CHECK(remove_oldest(dir.path(), L"E33AyoOnline-", L".log", 1) == 0);
	CHECK(remove_oldest(dir.path(), L"E33AyoOnline-", L".log", 0) == 1);
	CHECK(remove_oldest(dir.path() / "missing", L"E33AyoOnline-", L".log", 0) == 0);
}
