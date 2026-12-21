#pragma once

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace e33::tests
{

inline constexpr std::uint32_t text_rva = 0x1000;
inline constexpr std::uint32_t rdata_rva = 0x2000;
inline constexpr std::uint32_t image_size = 0x4000;
inline constexpr std::uint32_t debug_entry_rva = rdata_rva;
inline constexpr std::uint32_t code_view_rva = rdata_rva + 0x100;
inline constexpr std::uint32_t nt_offset = 0x80;

struct CodeViewSpec
{
	std::array<std::uint8_t, 16> guid;
	std::uint32_t age;
};

// A minimal PE image as the loader would map it: headers, ".text" at 0x1000 holding `text`, and ".rdata" at
// 0x2000 holding a debug directory with one CodeView entry.
class SyntheticImage
{
public:
	explicit SyntheticImage(std::span<const std::uint8_t> text, std::optional<CodeViewSpec> code_view = std::nullopt,
		std::uint32_t time_date_stamp = 0x12345678)
		: m_bytes(image_size)
	{
		auto* dos = at<IMAGE_DOS_HEADER>(0);
		dos->e_magic = IMAGE_DOS_SIGNATURE;
		dos->e_lfanew = nt_offset;

		auto* nt = at<IMAGE_NT_HEADERS64>(nt_offset);
		nt->Signature = IMAGE_NT_SIGNATURE;
		nt->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
		nt->FileHeader.NumberOfSections = 2;
		nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
		nt->FileHeader.TimeDateStamp = time_date_stamp;
		nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
		nt->OptionalHeader.SizeOfImage = image_size;
		nt->OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;

		auto* sections = at<IMAGE_SECTION_HEADER>(nt_offset + sizeof(IMAGE_NT_HEADERS64));
		std::memcpy(sections[0].Name, ".text", 5);
		sections[0].VirtualAddress = text_rva;
		sections[0].Misc.VirtualSize = static_cast<DWORD>(text.size());
		std::memcpy(sections[1].Name, ".rdata", 6);
		sections[1].VirtualAddress = rdata_rva;
		sections[1].Misc.VirtualSize = 0x1000;

		std::memcpy(m_bytes.data() + text_rva, text.data(), text.size());

		if (code_view)
		{
			auto& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
			directory.VirtualAddress = debug_entry_rva;
			directory.Size = sizeof(IMAGE_DEBUG_DIRECTORY);

			auto* entry = at<IMAGE_DEBUG_DIRECTORY>(debug_entry_rva);
			entry->Type = IMAGE_DEBUG_TYPE_CODEVIEW;
			entry->SizeOfData = 24 + 8;
			entry->AddressOfRawData = code_view_rva;

			std::memcpy(m_bytes.data() + code_view_rva, "RSDS", 4);
			std::memcpy(m_bytes.data() + code_view_rva + 4, code_view->guid.data(), 16);
			std::memcpy(m_bytes.data() + code_view_rva + 20, &code_view->age, 4);
		}
	}

	[[nodiscard]] const std::byte* data() const noexcept
	{
		return m_bytes.data();
	}

	[[nodiscard]] std::size_t size() const noexcept
	{
		return m_bytes.size();
	}

	// For tests that damage the image
	[[nodiscard]] IMAGE_NT_HEADERS64* nt() noexcept
	{
		return at<IMAGE_NT_HEADERS64>(nt_offset);
	}

	[[nodiscard]] IMAGE_DOS_HEADER* dos() noexcept
	{
		return at<IMAGE_DOS_HEADER>(0);
	}

	[[nodiscard]] IMAGE_DEBUG_DIRECTORY* debug_entry() noexcept
	{
		return at<IMAGE_DEBUG_DIRECTORY>(debug_entry_rva);
	}

	[[nodiscard]] std::byte* at_rva(std::uint32_t rva) noexcept
	{
		return m_bytes.data() + rva;
	}

private:
	template<typename T> T* at(std::size_t offset) noexcept
	{
		return reinterpret_cast<T*>(m_bytes.data() + offset);
	}

	std::vector<std::byte> m_bytes;
};

} // namespace e33::tests
