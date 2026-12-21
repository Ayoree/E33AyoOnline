#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// A zip file of stored entries, no compression, written as it goes: UTF-8 names, no ZIP64, so at most 65,535 entries
// and 4 GiB in all.
namespace e33::core::zip
{

// The CRC-32 of zip (the IEEE polynomial, reflected), continued from `crc` for data that comes in parts.
[[nodiscard]] std::uint32_t crc32(std::span<const std::byte> data, std::uint32_t crc = 0) noexcept;

// The DOS date and time an entry carries.
struct DosTime
{
	std::uint16_t time = 0; // hours << 11 | minutes << 5 | seconds / 2
	std::uint16_t date = 0; // (year - 1980) << 9 | month << 5 | day
};
[[nodiscard]] DosTime dos_time(int year, int month, int day, int hour, int minute, int second) noexcept;

class Writer
{
public:
	[[nodiscard]] static std::expected<Writer, std::string> create(const std::filesystem::path& path, DosTime time);

	Writer(Writer&&) = default;
	Writer& operator=(Writer&&) = default;

	// One entry; `name` uses '/' between folders. False once the file cannot take more.
	bool add(std::string_view name, std::span<const std::byte> data);
	// The central directory and its end; the file is complete after it.
	[[nodiscard]] std::expected<void, std::string> finish();

private:
	struct Record
	{
		std::string name;
		std::uint32_t crc = 0;
		std::uint32_t size = 0;
		std::uint32_t offset = 0;
	};

	Writer(std::ofstream out, DosTime time);

	std::ofstream m_out;
	DosTime m_time;
	std::uint64_t m_offset = 0;
	std::vector<Record> m_records;
	bool m_failed = false;
};

} // namespace e33::core::zip
