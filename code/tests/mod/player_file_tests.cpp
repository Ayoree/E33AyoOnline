// Player.toml (mod/player_file.cpp, compiled in): the name and the "Settings" header's choices, read and written.
#include "player_file.hpp"
#include "temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

using namespace e33;
using e33::tests::TempDir;

namespace
{

mod::PlayerFile read(std::string_view text, std::vector<std::string>& warnings)
{
	core::config::Config config;
	config.load_text(text, "Player.toml");
	const mod::PlayerFile player = mod::read_player_file(config);
	warnings.assign(config.warnings().begin(), config.warnings().end());
	return player;
}

std::string contents(const std::filesystem::path& file)
{
	std::ifstream in(file, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

} // namespace

TEST_CASE("Player.toml: each key read, a missing one its default", "[mod][player]")
{
	std::vector<std::string> warnings;
	CHECK(read("", warnings) == mod::PlayerFile{});
	CHECK(warnings.empty());

	const mod::PlayerFile player = read("name = \"Ayo\"\nlanguage = \"ru\"\nsize = 1.25\nmenu_key = 0x40\n", warnings);
	CHECK(player.name == "Ayo");
	CHECK(player.choices == ui::Choices{ .language = ui::Language::russian, .size = 1.25, .menu_key = 0x40 });
	CHECK(warnings.empty());

	// A size written as an integer; the menu key by default the one right of "."
	CHECK(read("language = \"en\"\nsize = 2\n", warnings).choices
		  == ui::Choices{ .language = ui::Language::english, .size = 2.0, .menu_key = 0x35 });
	CHECK(warnings.empty());
	// An extended key
	CHECK(read("menu_key = 0xE052\n", warnings).choices.menu_key == 0xE052);
	CHECK(warnings.empty());
}

TEST_CASE(
	"Player.toml: an earlier version's virtual-key code, its default Insert read as the new default", "[mod][player]")
{
	std::vector<std::string> warnings;
	CHECK(read("hotkey = 0x2D\n", warnings).choices.menu_key == 0x35);
	CHECK(warnings.empty());
	// F6 and Insert's neighbour Delete, whatever the layout
	CHECK(read("hotkey = 0x75\n", warnings).choices.menu_key == 0x40);
	CHECK(read("hotkey = 0x2E\n", warnings).choices.menu_key == 0xE053);
	CHECK(warnings.empty());
	// A menu_key written since wins
	CHECK(read("hotkey = 0x75\nmenu_key = 0x3B\n", warnings).choices.menu_key == 0x3B);
	CHECK(warnings.empty());
	// Shift and the left mouse button, which have no key the menu can use
	CHECK(read("hotkey = 0x10\n", warnings) == mod::PlayerFile{});
	CHECK(read("hotkey = 0x01\n", warnings) == mod::PlayerFile{});
	CHECK(
		warnings
		== std::vector<std::string>{ "Player.toml: hotkey: 0x01 is not a key the menu can use; using menu_key 0x35" });
}

TEST_CASE(
	"Player.toml: an invalid value is its default, with a warning; so is a key the menu cannot use", "[mod][player]")
{
	std::vector<std::string> warnings;
	CHECK(read("name = \"Bea\"\nlanguage = \"de\"\nsize = 1.1\nmenu_key = 0x2A\nscale = 2\n", warnings)
		  == mod::PlayerFile{ .name = "Bea", .choices = {} });
	CHECK(warnings
		  == std::vector<std::string>{
			  "Player.toml: language: \"de\" is not one of \"auto\", \"en\", \"ru\"; using \"auto\"",
			  "Player.toml: size: 1.1 is not a step of 0.25; using 1",
			  "Player.toml: menu_key: 0x2A is not a key the menu can use; using 0x35",
			  "Player.toml: unknown key scale; ignored",
		  });

	// Outside the ranges, as the config reports it
	CHECK(read("size = 4.0\nmenu_key = 0\n", warnings) == mod::PlayerFile{});
	CHECK(warnings.size() == 2);
	CHECK(read("menu_key = 0x01\n", warnings) == mod::PlayerFile{}); // Escape
	CHECK(warnings.size() == 1);
	CHECK(read("menu_key = 0xE05B\n", warnings) == mod::PlayerFile{}); // the left Windows key
	CHECK(warnings.size() == 1);
	CHECK(read("menu_key = 0x80\n", warnings) == mod::PlayerFile{}); // no key's code
	CHECK(warnings.size() == 1);
}

TEST_CASE("Player.toml: the accept key, F8 by default, none when 0 or the menu key's", "[mod][player]")
{
	std::vector<std::string> warnings;
	CHECK(read("", warnings).choices.accept_key == 0x42);
	CHECK(read("accept_key = 0x3F\n", warnings).choices.accept_key == 0x3F);
	CHECK(read("accept_key = 0xE052\n", warnings).choices.accept_key == 0xE052);
	CHECK(read("accept_key = 0x00\n", warnings).choices.accept_key == 0);
	CHECK(warnings.empty());

	// A key the menu could not use: the default
	CHECK(read("accept_key = 0x2A\n", warnings).choices.accept_key == 0x42);
	CHECK(warnings
		  == std::vector<std::string>{ "Player.toml: accept_key: 0x2A is not a key the menu can use; using 0x42" });

	// The two keys never the same: a file that makes them so has no accept key, the menu key kept
	mod::PlayerFile player = read("menu_key = 0x3F\naccept_key = 0x3F\n", warnings);
	CHECK(player.choices.menu_key == 0x3F);
	CHECK(player.choices.accept_key == 0);
	CHECK(warnings == std::vector<std::string>{ "Player.toml: accept_key: 0x3F is the menu key; no accept key" });
	// A menu key chosen as F8 before the accept key existed
	player = read("menu_key = 0x42\n", warnings);
	CHECK(player.choices.menu_key == 0x42);
	CHECK(player.choices.accept_key == 0);
	CHECK(warnings.size() == 1);
}

TEST_CASE("Player.toml: rich presence, on by default", "[mod][player]")
{
	std::vector<std::string> warnings;
	CHECK(read("", warnings).choices.rich_presence);
	CHECK_FALSE(read("rich_presence = false\n", warnings).choices.rich_presence);
	CHECK(read("rich_presence = true\n", warnings).choices.rich_presence);
	CHECK(warnings.empty());

	CHECK(read("rich_presence = \"no\"\n", warnings).choices.rich_presence);
	CHECK(warnings.size() == 1);
}

TEST_CASE("Player.toml written whole and read back, the file replaced in one step", "[mod][player]")
{
	const TempDir directory;
	const std::filesystem::path file = directory.path() / L"Player.toml";
	CHECK(mod::load_player_file(file) == mod::PlayerFile{}); // no file yet

	mod::PlayerFile player{ .name = "Ayo \"the\" \\ one",
		.choices = { .language = ui::Language::russian,
			.size = 0.75,
			.menu_key = 0xE052,
			.accept_key = 0x43,
			.rich_presence = false } };
	mod::save_player_file(file, player);
	CHECK(mod::load_player_file(file) == player);
	CHECK(contents(file)
		  == "# The name and the settings chosen in the Co-op window; written by the mod.\r\n"
			 "name = \"Ayo \\\"the\\\" \\\\ one\"\r\n"
			 "language = \"ru\"\r\n"
			 "size = 0.75\r\n"
			 "menu_key = 0xE052\r\n"
			 "accept_key = 0x43\r\n"
			 "rich_presence = false\r\n");

	player = mod::PlayerFile{};
	mod::save_player_file(file, player);
	CHECK(mod::load_player_file(file) == player);
	CHECK(contents(file).contains("size = 1.00\r\nmenu_key = 0x35\r\naccept_key = 0x42\r\nrich_presence = true\r\n"));
	// No accept key is kept as none
	player.choices.accept_key = 0;
	mod::save_player_file(file, player);
	CHECK(contents(file).contains("accept_key = 0x00\r\n"));
	CHECK(mod::load_player_file(file) == player);
	CHECK_FALSE(std::filesystem::exists(directory.path() / L"Player.toml.tmp"));
}
