#include <e33/core/text.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>

namespace text = e33::core::text;

namespace
{

// "Привет" in UTF-8 and in UTF-16
constexpr std::string_view privet_utf8 = "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82";
constexpr std::wstring_view privet_wide = L"\u041F\u0440\u0438\u0432\u0435\u0442";

} // namespace

TEST_CASE("Wide strings convert to UTF-8 and back", "[core][text]")
{
	CHECK(text::to_utf8(privet_wide) == privet_utf8);
	CHECK(text::to_wide(privet_utf8) == privet_wide);
	CHECK(text::to_utf8(std::wstring_view(L"ascii")) == "ascii");
	CHECK(text::to_wide("ascii") == L"ascii");
}

TEST_CASE("Empty strings convert to empty strings", "[core][text]")
{
	CHECK(text::to_utf8(std::wstring_view()).empty());
	CHECK(text::to_wide(std::string_view()).empty());
}

TEST_CASE("A character outside the BMP survives the round trip", "[core][text]")
{
	// U+1F600 as a surrogate pair
	constexpr std::wstring_view wide = L"\xD83D\xDE00";
	const std::string utf8 = text::to_utf8(wide);
	CHECK(utf8 == "\xF0\x9F\x98\x80");
	CHECK(text::to_wide(utf8) == wide);
}

TEST_CASE("A literal converts as text, a path converts as a path", "[core][text]")
{
	// Both calls must compile and pick the right overload
	CHECK(text::to_utf8(L"C:\\game") == "C:\\game");
	CHECK(text::to_utf8(std::filesystem::path(L"C:\\Users\\\u0418\u0432\u0430\u043D\\logs"))
		  == "C:\\Users\\\xD0\x98\xD0\xB2\xD0\xB0\xD0\xBD\\logs");
}
