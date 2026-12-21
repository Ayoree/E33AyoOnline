#include <e33/core/text.hpp>
#include <e33/core/zip.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <limits>
#include <system_error>
#include <utility>

namespace e33::core::zip
{

namespace
{

constexpr std::uint32_t local_signature = 0x04034B50;
constexpr std::uint32_t central_signature = 0x02014B50;
constexpr std::uint32_t end_signature = 0x06054B50;
constexpr std::uint16_t version_needed = 20;
constexpr std::uint16_t utf8_names = 0x0800; // general purpose flag bit 11
constexpr std::uint16_t stored = 0;
constexpr std::uint64_t max_size = std::numeric_limits<std::uint32_t>::max();
constexpr std::size_t max_entries = std::numeric_limits<std::uint16_t>::max();

constexpr std::array<std::uint32_t, 256> crc_table = []
{
	std::array<std::uint32_t, 256> table{};
	for (std::uint32_t i = 0; i < table.size(); ++i)
	{
		std::uint32_t c = i;
		for (int bit = 0; bit < 8; ++bit)
		{
			c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
		}
		table[i] = c;
	}
	return table;
}();

// Little-endian fields, appended
class Bytes
{
public:
	void u16(std::uint16_t value)
	{
		m_bytes.push_back(static_cast<char>(value & 0xFF));
		m_bytes.push_back(static_cast<char>(value >> 8));
	}
	void u32(std::uint32_t value)
	{
		u16(static_cast<std::uint16_t>(value & 0xFFFF));
		u16(static_cast<std::uint16_t>(value >> 16));
	}
	void text(std::string_view value)
	{
		m_bytes.append(value);
	}
	[[nodiscard]] const std::string& bytes() const noexcept
	{
		return m_bytes;
	}

private:
	std::string m_bytes;
};

} // namespace

std::uint32_t crc32(std::span<const std::byte> data, std::uint32_t crc) noexcept
{
	crc = ~crc;
	for (const std::byte b : data)
	{
		crc = crc_table[(crc ^ std::to_integer<std::uint32_t>(b)) & 0xFF] ^ (crc >> 8);
	}
	return ~crc;
}

DosTime dos_time(int year, int month, int day, int hour, int minute, int second) noexcept
{
	// The format starts in 1980
	year = std::max(year, 1980);
	return DosTime{ static_cast<std::uint16_t>(hour << 11 | minute << 5 | second / 2),
		static_cast<std::uint16_t>((year - 1980) << 9 | month << 5 | day) };
}

std::expected<Writer, std::string> Writer::create(const std::filesystem::path& path, DosTime time)
{
	std::error_code error;
	std::filesystem::create_directories(path.parent_path(), error);
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	if (!out)
	{
		return std::unexpected(std::format("cannot create {}", core::text::to_utf8(path)));
	}
	return Writer(std::move(out), time);
}

Writer::Writer(std::ofstream out, DosTime time) : m_out(std::move(out)), m_time(time)
{}

bool Writer::add(std::string_view name, std::span<const std::byte> data)
{
	if (m_failed || m_records.size() >= max_entries || name.size() > std::numeric_limits<std::uint16_t>::max())
	{
		return false;
	}
	Bytes header;
	header.u32(local_signature);
	header.u16(version_needed);
	header.u16(utf8_names);
	header.u16(stored);
	header.u16(m_time.time);
	header.u16(m_time.date);
	const std::uint32_t crc = crc32(data);
	header.u32(crc);
	header.u32(static_cast<std::uint32_t>(data.size()));
	header.u32(static_cast<std::uint32_t>(data.size()));
	header.u16(static_cast<std::uint16_t>(name.size()));
	header.u16(0); // no extra field
	header.text(name);
	if (m_offset + header.bytes().size() + data.size() > max_size)
	{
		m_failed = true;
		return false;
	}
	m_out.write(header.bytes().data(), static_cast<std::streamsize>(header.bytes().size()));
	m_out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
	if (!m_out)
	{
		m_failed = true;
		return false;
	}
	m_records.push_back(Record{
		std::string(name), crc, static_cast<std::uint32_t>(data.size()), static_cast<std::uint32_t>(m_offset) });
	m_offset += header.bytes().size() + data.size();
	return true;
}

std::expected<void, std::string> Writer::finish()
{
	if (m_failed)
	{
		return std::unexpected(std::string("the zip could not be written"));
	}
	Bytes directory;
	for (const Record& record : m_records)
	{
		directory.u32(central_signature);
		directory.u16(version_needed); // made by: MS-DOS, version 2.0
		directory.u16(version_needed);
		directory.u16(utf8_names);
		directory.u16(stored);
		directory.u16(m_time.time);
		directory.u16(m_time.date);
		directory.u32(record.crc);
		directory.u32(record.size);
		directory.u32(record.size);
		directory.u16(static_cast<std::uint16_t>(record.name.size()));
		directory.u16(0); // extra
		directory.u16(0); // comment
		directory.u16(0); // the disk it starts on
		directory.u16(0); // internal attributes
		directory.u32(0); // external attributes
		directory.u32(record.offset);
		directory.text(record.name);
	}
	if (m_offset + directory.bytes().size() > max_size)
	{
		return std::unexpected(std::string("the zip would pass 4 GiB"));
	}
	Bytes end;
	end.u32(end_signature);
	end.u16(0); // this disk
	end.u16(0); // the disk the directory starts on
	end.u16(static_cast<std::uint16_t>(m_records.size()));
	end.u16(static_cast<std::uint16_t>(m_records.size()));
	end.u32(static_cast<std::uint32_t>(directory.bytes().size()));
	end.u32(static_cast<std::uint32_t>(m_offset));
	end.u16(0); // comment
	m_out.write(directory.bytes().data(), static_cast<std::streamsize>(directory.bytes().size()));
	m_out.write(end.bytes().data(), static_cast<std::streamsize>(end.bytes().size()));
	m_out.close();
	if (!m_out)
	{
		return std::unexpected(std::string("the zip could not be written"));
	}
	return {};
}

} // namespace e33::core::zip
