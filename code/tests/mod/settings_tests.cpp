// Config.toml's keys (mod/settings.cpp, compiled in).
#include "settings.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <string>
#include <string_view>
#include <vector>

using namespace e33;
using Catch::Matchers::ContainsSubstring;

namespace
{

mod::Settings read(std::string_view text, std::vector<std::string>& warnings)
{
	core::config::Config config;
	config.load_text(text, "Config.toml");
	const mod::Settings settings = mod::read_settings(config);
	warnings.assign(config.warnings().begin(), config.warnings().end());
	return settings;
}

} // namespace

TEST_CASE("Config.toml: the player limit is 3 by default, 2 to 6", "[mod][settings]")
{
	std::vector<std::string> warnings;
	CHECK(read("", warnings).net.max_players == 3);
	CHECK(warnings.empty());

	CHECK(read("[net]\nmax_players = 2\n", warnings).net.max_players == 2);
	CHECK(warnings.empty());
	CHECK(read("[net]\nmax_players = 6\n", warnings).net.max_players == 6);
	CHECK(warnings.empty());

	CHECK(read("[net]\nmax_players = 1\n", warnings).net.max_players == 3);
	REQUIRE(warnings.size() == 1);
	CHECK_THAT(warnings.front(), ContainsSubstring("net.max_players: 1 is outside 2..6; using 3"));
	CHECK(read("[net]\nmax_players = 7\n", warnings).net.max_players == 3);
	REQUIRE(warnings.size() == 1);
	CHECK_THAT(warnings.front(), ContainsSubstring("net.max_players: 7 is outside 2..6; using 3"));
}
