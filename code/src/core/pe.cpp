#include <e33/core/pe.hpp>

#include <windows.h>

#include <algorithm>
#include <cstring>

namespace e33::core::pe
{

namespace
{

constexpr std::size_t header_page = 0x1000;

template<typename T> bool read_at(const std::byte* base, std::size_t size, std::size_t offset, T& out) noexcept
{
	if (offset > size || size - offset < sizeof(T))
	{
		return false;
	}
	std::memcpy(&out, base + offset, sizeof(T));
	return true;
}

struct Headers
{
	IMAGE_NT_HEADERS64 nt;
	std::size_t section_table;
};

std::expected<Headers, ImageError> read_headers(const std::byte* base, std::size_t size) noexcept
{
	IMAGE_DOS_HEADER dos;
	if (!read_at(base, size, 0, dos))
	{
		return std::unexpected(ImageError::too_small);
	}
	if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < static_cast<LONG>(sizeof(dos)))
	{
		return std::unexpected(ImageError::bad_dos_header);
	}

	Headers headers{};
	const auto nt_offset = static_cast<std::size_t>(dos.e_lfanew);
	if (!read_at(base, size, nt_offset, headers.nt) || headers.nt.Signature != IMAGE_NT_SIGNATURE)
	{
		return std::unexpected(ImageError::bad_nt_headers);
	}
	if (headers.nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64
		|| headers.nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
	{
		return std::unexpected(ImageError::not_64_bit);
	}

	headers.section_table
		= nt_offset + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + headers.nt.FileHeader.SizeOfOptionalHeader;
	return headers;
}

} // namespace

std::string_view describe(ImageError error) noexcept
{
	switch (error)
	{
		case ImageError::too_small:
			return "image is smaller than its headers";
		case ImageError::bad_dos_header:
			return "bad DOS header";
		case ImageError::bad_nt_headers:
			return "bad NT headers";
		case ImageError::not_64_bit:
			return "not a 64-bit image";
		case ImageError::bad_section_table:
			return "bad section table";
	}
	return "unknown error";
}

std::expected<Image, ImageError> Image::parse(const void* base, std::size_t size)
{
	const auto* bytes = static_cast<const std::byte*>(base);
	const auto headers = read_headers(bytes, size);
	if (!headers)
	{
		return std::unexpected(headers.error());
	}

	const auto& nt = headers->nt;
	const std::size_t image_size = nt.OptionalHeader.SizeOfImage;
	if (image_size > size)
	{
		return std::unexpected(ImageError::too_small);
	}

	Image image;
	image.m_base = bytes;
	image.m_size = image_size;
	image.m_time_date_stamp = nt.FileHeader.TimeDateStamp;

	if (nt.OptionalHeader.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_DEBUG)
	{
		const auto& debug = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
		image.m_debug_rva = debug.VirtualAddress;
		image.m_debug_size = debug.Size;
	}
	if (nt.OptionalHeader.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT)
	{
		const auto& delay = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
		image.m_delay_rva = delay.VirtualAddress;
		image.m_delay_size = delay.Size;
	}

	image.m_sections.reserve(nt.FileHeader.NumberOfSections);
	for (std::size_t i = 0; i < nt.FileHeader.NumberOfSections; ++i)
	{
		IMAGE_SECTION_HEADER header;
		if (!read_at(bytes, image_size, headers->section_table + i * sizeof(header), header)
			|| header.VirtualAddress > image_size)
		{
			return std::unexpected(ImageError::bad_section_table);
		}

		const std::size_t name_length = strnlen(reinterpret_cast<const char*>(header.Name), sizeof(header.Name));
		const std::uint32_t declared = header.Misc.VirtualSize != 0 ? header.Misc.VirtualSize : header.SizeOfRawData;
		const auto available = static_cast<std::uint32_t>(image_size - header.VirtualAddress);
		image.m_sections.push_back({
			.name = std::string(reinterpret_cast<const char*>(header.Name), name_length),
			.rva = header.VirtualAddress,
			.size = std::min(declared, available),
		});
	}
	return image;
}

std::expected<Image, ImageError> Image::from_loaded_module(const void* base)
{
	const auto headers = read_headers(static_cast<const std::byte*>(base), header_page);
	if (!headers)
	{
		return std::unexpected(headers.error());
	}
	return parse(base, headers->nt.OptionalHeader.SizeOfImage);
}

const Section* Image::find_section(std::string_view name) const noexcept
{
	const auto found = std::ranges::find(m_sections, name, &Section::name);
	return found == m_sections.end() ? nullptr : &*found;
}

std::span<const std::byte> Image::section_bytes(const Section& section) const noexcept
{
	return { m_base + section.rva, section.size };
}

std::optional<CodeView> Image::code_view() const
{
	if (m_debug_rva == 0 || m_debug_size > m_size || m_debug_rva > m_size - m_debug_size)
	{
		return std::nullopt;
	}

	for (std::size_t offset = 0; offset + sizeof(IMAGE_DEBUG_DIRECTORY) <= m_debug_size;
		offset += sizeof(IMAGE_DEBUG_DIRECTORY))
	{
		IMAGE_DEBUG_DIRECTORY entry;
		if (!read_at(m_base, m_size, m_debug_rva + offset, entry) || entry.Type != IMAGE_DEBUG_TYPE_CODEVIEW)
		{
			continue;
		}

		// "RSDS", GUID, age, then the PDB path
		struct Record
		{
			char signature[4];
			std::array<std::uint8_t, 16> guid;
			std::uint32_t age;
		} record;
		if (entry.SizeOfData < sizeof(record) || !read_at(m_base, m_size, entry.AddressOfRawData, record)
			|| std::memcmp(record.signature, "RSDS", 4) != 0)
		{
			continue;
		}
		return CodeView{ record.guid, record.age };
	}
	return std::nullopt;
}

std::optional<std::uint32_t> Image::delay_import_slot(std::string_view dll, std::string_view function) const
{
	const auto read_string = [&](std::uint32_t rva) -> std::optional<std::string_view>
	{
		if (rva == 0 || rva >= m_size)
		{
			return std::nullopt;
		}
		const auto* text = reinterpret_cast<const char*>(m_base + rva);
		const std::size_t length = strnlen(text, m_size - rva);
		if (length == m_size - rva)
		{
			return std::nullopt; // no terminator inside the image
		}
		return std::string_view(text, length);
	};
	const auto same_name = [](std::string_view a, std::string_view b)
	{
		return std::ranges::equal(a, b,
			[](char x, char y)
			{
				const auto lower = [](char c)
				{
					return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
				};
				return lower(x) == lower(y);
			});
	};

	if (m_delay_rva == 0 || m_delay_size > m_size || m_delay_rva > m_size - m_delay_size)
	{
		return std::nullopt;
	}
	for (std::size_t offset = 0; offset + sizeof(IMAGE_DELAYLOAD_DESCRIPTOR) <= m_delay_size;
		offset += sizeof(IMAGE_DELAYLOAD_DESCRIPTOR))
	{
		IMAGE_DELAYLOAD_DESCRIPTOR descriptor;
		if (!read_at(m_base, m_size, m_delay_rva + offset, descriptor) || descriptor.DllNameRVA == 0)
		{
			break; // the table ends with a zeroed descriptor
		}
		const auto name = read_string(descriptor.DllNameRVA);
		if (!name || !same_name(*name, dll) || descriptor.Attributes.RvaBased == 0)
		{
			continue;
		}
		for (std::uint32_t index = 0;; ++index)
		{
			std::uint64_t thunk = 0;
			if (!read_at(m_base, m_size, descriptor.ImportNameTableRVA + std::size_t{ index } * sizeof(thunk), thunk)
				|| thunk == 0)
			{
				break;
			}
			if ((thunk & IMAGE_ORDINAL_FLAG64) != 0)
			{
				continue; // imported by ordinal
			}
			// IMAGE_IMPORT_BY_NAME: a u16 hint, then the name
			const auto imported = read_string(static_cast<std::uint32_t>(thunk) + 2);
			if (imported && *imported == function)
			{
				return descriptor.ImportAddressTableRVA + index * static_cast<std::uint32_t>(sizeof(thunk));
			}
		}
	}
	return std::nullopt;
}

} // namespace e33::core::pe
