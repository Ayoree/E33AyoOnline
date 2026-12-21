// Player names: what survives the cleaning, the length limit, uniqueness (e33/net/player_name.hpp). Invisible and
// bidi characters are written as escapes, so this file shows what it tests.

#include <e33/net/player_name.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace e33::net;

TEST_CASE("a name keeps letters, digits and the allowed marks, Latin and Cyrillic alike", "[net][name]")
{
	CHECK(clean_player_name("Alex") == "Alex");
	CHECK(clean_player_name("Не Физик") == "Не Физик");
	CHECK(clean_player_name("Zoë_42 [FR] (x)") == "Zoë_42 [FR] (x)");
	CHECK(clean_player_name("a-b.c,d!e?f+g=h~i`j") == "a-b.c,d!e?f+g=h~i`j");
}

TEST_CASE("a name loses what could forge a log line, hide text, reverse it, or stack marks", "[net][name]")
{
	CHECK(clean_player_name("line\nbreak\r\x1B[31m") == "linebreak[31m");
	CHECK(clean_player_name("zero\U0000200Bwidth\U0000FEFF\U00002060") == "zerowidth");
	CHECK(clean_player_name("\U0000202Eevil\U0000202C\U00002066x\U00002069") == "evilx");
	CHECK(clean_player_name("Z\U00000301\U00000302\U00000303a\U00000483\U00000489lgo") == "Zalgo");
	CHECK(clean_player_name("##id###label%s%n") == "idlabelsn");
	CHECK(clean_player_name(R"(quote"back\slash'<tag>|;:@&*/^$)") == "quotebackslashtag");
	CHECK(clean_player_name("emoji \U0001F600 \U00006F22\U00005B57") == "emoji");
	CHECK(clean_player_name("2\U000000D73\U000000F7") == "23");
}

TEST_CASE("invalid UTF-8 is dropped, never passed on", "[net][name]")
{
	CHECK(clean_player_name("a\xFF\xFE"
							"b")
		  == "ab");
	CHECK(clean_player_name("a\xC0\xAF"
							"b")
		  == "ab"); // an overlong '/'
	CHECK(clean_player_name("a\xED\xA0\x80"
							"b")
		  == "ab"); // a surrogate
	CHECK(clean_player_name("a\xD0") == "a"); // cut in the middle of a character
}

TEST_CASE("spaces are trimmed and collapsed, and nothing usable becomes Unnamed", "[net][name]")
{
	CHECK(clean_player_name("  two   words\t\U000000A0here  ") == "two words here");
	CHECK(clean_player_name("") == "Unnamed");
	CHECK(clean_player_name("   \n\U0000200B ") == "Unnamed");
	CHECK(clean_player_name("\U0001F600\U0001F600") == "Unnamed");
}

TEST_CASE("a name is at most 20 characters and 40 bytes, cut on a character, never ending in a space", "[net][name]")
{
	CHECK(clean_player_name(std::string(30, 'x')) == std::string(20, 'x'));
	const std::string cyrillic = clean_player_name("ЖЖЖЖЖЖЖЖЖЖЖЖЖЖЖЖЖЖЖЖЖЖЖЖЖЖ");
	CHECK(cyrillic.size() == 40);
	CHECK(cyrillic.size() <= max_name_bytes);
	CHECK(clean_player_name(std::string(19, 'x') + " yz") == std::string(19, 'x'));
}

TEST_CASE("a taken name gets a number, case-insensitive for Latin and Cyrillic, still within 20", "[net][name]")
{
	CHECK(unique_player_name("Alex", { "Host" }) == "Alex");
	CHECK(unique_player_name("host", { "Host" }) == "host (2)");
	CHECK(unique_player_name("Физик", { "ФИЗИК", "физик (2)" }) == "Физик (3)");
	CHECK(unique_player_name("Ёж", { "ёж" }) == "Ёж (2)");
	const std::string long_name(20, 'x');
	CHECK(unique_player_name(long_name, { long_name }) == std::string(16, 'x') + " (2)");
	CHECK(unique_player_name("a b", { "a b" }) == "a b (2)");
}

TEST_CASE("the allowed characters are the ones the overlay's font draws", "[net][name]")
{
	CHECK(name_char_allowed(U'A'));
	CHECK(name_char_allowed(U'ж'));
	CHECK(name_char_allowed(U'ё'));
	CHECK(name_char_allowed(U'é'));
	CHECK_FALSE(name_char_allowed(U'#'));
	CHECK_FALSE(name_char_allowed(U'%'));
	CHECK_FALSE(name_char_allowed(U'\n'));
	CHECK_FALSE(name_char_allowed(0x202E));
	CHECK_FALSE(name_char_allowed(0x0483));
	CHECK_FALSE(name_char_allowed(0x1F600));
}
