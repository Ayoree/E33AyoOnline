#include <e33/core/config.hpp>

#include "temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <fstream>
#include <string>

using Catch::Matchers::ContainsSubstring;
using e33::core::config::Config;
using e33::tests::TempDir;

namespace
{

constexpr std::array<std::string_view, 3> levels{ "debug", "info", "warn" };

std::string joined(std::span<const std::string> warnings)
{
	std::string text;
	for (const std::string& warning : warnings)
	{
		text += warning + "\n";
	}
	return text;
}

} // namespace

TEST_CASE("Values come from the file", "[core][config]")
{
	Config config;
	REQUIRE(
		config.load_text("[log]\nlevel = \"warn\"\nconsole = true\nkeep_files = 7\n[player]\nname = \"x\"\n", "t.toml")
		== Config::Source::file);

	CHECK(config.get_choice("log.level", levels, 1) == 2);
	CHECK(config.get_bool("log.console", false));
	CHECK(config.get_int("log.keep_files", 20, 1, 1000) == 7);
	CHECK(config.get_string("player.name", "none") == "x");
	config.finish();
	CHECK(config.warnings().empty());
}

TEST_CASE("Dotted keys address the same settings as tables", "[core][config]")
{
	Config config;
	config.load_text("log.keep_files = 3\nlog.console = true\n", "t.toml");

	CHECK(config.get_int("log.keep_files", 20, 1, 1000) == 3);
	CHECK(config.get_bool("log.console", false));
	config.finish();
	CHECK(config.warnings().empty());
}

TEST_CASE("Missing keys give the fallback without a warning", "[core][config]")
{
	Config config;
	config.load_text("", "t.toml");

	CHECK(config.get_bool("log.console", true));
	CHECK(config.get_int("log.keep_files", 20, 1, 1000) == 20);
	CHECK(config.get_string("player.name", "none") == "none");
	CHECK(config.get_choice("log.level", levels, 1) == 1);
	config.finish();
	CHECK(config.warnings().empty());
}

TEST_CASE("A value of the wrong type gives the fallback and a warning", "[core][config]")
{
	Config config;
	config.load_text("[log]\nlevel = 3\nconsole = \"yes\"\nkeep_files = \"many\"\n", "t.toml");

	CHECK(config.get_choice("log.level", levels, 1) == 1);
	CHECK(config.get_bool("log.console", false) == false);
	CHECK(config.get_int("log.keep_files", 20, 1, 1000) == 20);

	const std::string text = joined(config.warnings());
	REQUIRE(config.warnings().size() == 3);
	CHECK_THAT(text, ContainsSubstring("t.toml: log.level: expected a string, found an integer; using \"info\""));
	CHECK_THAT(text, ContainsSubstring("log.console: expected a boolean, found a string; using false"));
	CHECK_THAT(text, ContainsSubstring("log.keep_files: expected an integer, found a string; using 20"));
}

TEST_CASE("An integer outside its range gives the fallback and a warning", "[core][config]")
{
	Config config;
	config.load_text("a = 0\nb = 1001\nc = -5\nd = 1000\ne = 1\n", "t.toml");

	CHECK(config.get_int("a", 20, 1, 1000) == 20);
	CHECK(config.get_int("b", 20, 1, 1000) == 20);
	CHECK(config.get_int("c", 20, 1, 1000) == 20);
	CHECK(config.get_int("d", 20, 1, 1000) == 1000);
	CHECK(config.get_int("e", 20, 1, 1000) == 1);
	CHECK(config.warnings().size() == 3);
	CHECK_THAT(joined(config.warnings()), ContainsSubstring("b: 1001 is outside 1..1000; using 20"));
}

TEST_CASE("A string that is not one of the choices gives the fallback and lists them", "[core][config]")
{
	Config config;
	config.load_text("level = \"verbose\"\n", "t.toml");

	CHECK(config.get_choice("level", levels, 0) == 0);
	REQUIRE(config.warnings().size() == 1);
	CHECK_THAT(config.warnings()[0],
		ContainsSubstring("\"verbose\" is not one of \"debug\", \"info\", \"warn\"; using \"debug\""));
}

TEST_CASE("Keys nobody asked for are reported by finish", "[core][config]")
{
	Config config;
	config.load_text(
		"[log]\nlevel = \"info\"\nlevell = \"info\"\n[extra]\nvalue = 1\n[extra.deeper]\nvalue = 2\n", "t.toml");
	CHECK(config.get_choice("log.level", levels, 1) == 1);
	config.finish();

	const std::string text = joined(config.warnings());
	CHECK(config.warnings().size() == 3);
	CHECK_THAT(text, ContainsSubstring("unknown key log.levell"));
	CHECK_THAT(text, ContainsSubstring("unknown key extra.value"));
	CHECK_THAT(text, ContainsSubstring("unknown key extra.deeper.value"));
}

TEST_CASE("A broken file is reported with its position and everything is default", "[core][config]")
{
	Config config;
	CHECK(config.load_text("[log\nlevel = 1\n", "Config.toml") == Config::Source::defaults);

	REQUIRE(config.warnings().size() == 1);
	CHECK_THAT(config.warnings()[0], ContainsSubstring("Config.toml:1:"));
	CHECK_THAT(config.warnings()[0], ContainsSubstring("using defaults"));
	CHECK(config.get_int("log.keep_files", 20, 1, 1000) == 20);
	config.finish();
	CHECK(config.warnings().size() == 1);
}

TEST_CASE("Files: missing is quiet, present is read, unreadable is reported", "[core][config]")
{
	TempDir dir;

	SECTION("missing")
	{
		Config config;
		CHECK(config.load(dir.path() / "none.toml") == Config::Source::defaults);
		CHECK(config.warnings().empty());
	}

	SECTION("present, with a byte order mark")
	{
		const auto path = dir.path() / "Config.toml";
		std::ofstream(path, std::ios::binary) << "\xEF\xBB\xBF" << "[log]\nkeep_files = 4\n";

		Config config;
		CHECK(config.load(path) == Config::Source::file);
		CHECK(config.get_int("log.keep_files", 20, 1, 1000) == 4);
		CHECK(config.warnings().empty());
	}

	SECTION("a directory where the file should be")
	{
		std::filesystem::create_directory(dir.path() / "Config.toml");

		Config config;
		CHECK(config.load(dir.path() / "Config.toml") == Config::Source::defaults);
		CHECK(config.warnings().size() == 1);
	}
}
