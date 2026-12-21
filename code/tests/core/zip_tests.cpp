#include <e33/core/zip.hpp>

#include "temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using e33::tests::TempDir;
namespace zip = e33::core::zip;

namespace
{

std::span<const std::byte> bytes(std::string_view text)
{
	return std::as_bytes(std::span(text.data(), text.size()));
}

std::vector<unsigned char> read(const std::filesystem::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

std::uint32_t u32(const std::vector<unsigned char>& file, std::size_t at)
{
	return file[at] | file[at + 1] << 8 | file[at + 2] << 16 | static_cast<std::uint32_t>(file[at + 3]) << 24;
}

std::uint16_t u16(const std::vector<unsigned char>& file, std::size_t at)
{
	return static_cast<std::uint16_t>(file[at] | file[at + 1] << 8);
}

std::string text(const std::vector<unsigned char>& file, std::size_t at, std::size_t size)
{
	return { reinterpret_cast<const char*>(file.data() + at), size };
}

} // namespace

TEST_CASE("zip's CRC-32 matches the standard check value, in one part or several", "[core][zip]")
{
	CHECK(zip::crc32(bytes("123456789")) == 0xCBF43926);
	CHECK(zip::crc32(bytes("6789"), zip::crc32(bytes("12345"))) == 0xCBF43926);
	CHECK(zip::crc32(bytes("")) == 0);
}

TEST_CASE("a stored zip: each entry's local header and data, the central directory, its end", "[core][zip]")
{
	TempDir dir;
	const auto path = dir.path() / L"reports" / L"test.zip";
	const zip::DosTime time = zip::dos_time(2026, 10, 20, 13, 45, 31);
	CHECK(time.time == (13 << 11 | 45 << 5 | 15));
	CHECK(time.date == ((2026 - 1980) << 9 | 10 << 5 | 20));

	auto writer = zip::Writer::create(path, time);
	REQUIRE(writer);
	REQUIRE(writer->add("report.txt", bytes("hello")));
	const std::string name = "logs/\xC3\xBC.log"; // "ü": a UTF-8 name
	REQUIRE(writer->add(name, bytes("line\r\n")));
	REQUIRE(writer->finish());

	const auto file = read(path);
	// The first entry at 0: its header, its name, its data
	CHECK(u32(file, 0) == 0x04034B50);
	CHECK(u16(file, 6) == 0x0800); // UTF-8 names
	CHECK(u16(file, 8) == 0); // stored
	CHECK(u16(file, 10) == time.time);
	CHECK(u16(file, 12) == time.date);
	CHECK(u32(file, 14) == zip::crc32(bytes("hello")));
	CHECK(u32(file, 18) == 5);
	CHECK(u32(file, 22) == 5);
	CHECK(u16(file, 26) == 10);
	CHECK(text(file, 30, 10) == "report.txt");
	CHECK(text(file, 40, 5) == "hello");
	const std::size_t second = 45;
	CHECK(u32(file, second) == 0x04034B50);
	CHECK(text(file, second + 30, name.size()) == name);

	// The end record names the directory and its two entries
	REQUIRE(file.size() >= 22);
	const std::size_t end = file.size() - 22;
	CHECK(u32(file, end) == 0x06054B50);
	CHECK(u16(file, end + 8) == 2);
	CHECK(u16(file, end + 10) == 2);
	const std::uint32_t directory = u32(file, end + 16);
	CHECK(directory == second + 30 + name.size() + 6);
	CHECK(u32(file, end + 12) == end - directory);
	CHECK(u32(file, directory) == 0x02014B50);
	CHECK(u32(file, directory + 42) == 0); // the first entry's offset
	const std::size_t next = directory + 46 + 10;
	CHECK(u32(file, next) == 0x02014B50);
	CHECK(u32(file, next + 42) == second);
	CHECK(text(file, next + 46, name.size()) == name);
}
