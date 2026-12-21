#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace e33::core::pe
{

struct Section
{
	std::string name;
	std::uint32_t rva;
	std::uint32_t size;
};

struct CodeView
{
	std::array<std::uint8_t, 16> guid;
	std::uint32_t age;
};

enum class ImageError
{
	too_small,
	bad_dos_header,
	bad_nt_headers,
	not_64_bit,
	bad_section_table,
};

[[nodiscard]] std::string_view describe(ImageError error) noexcept;

// A PE image laid out as the loader maps it (sections at their RVAs). Every read is bounds-checked
// against the image size, so it is safe on a damaged or synthetic image.
class Image
{
public:
	// `size` is the number of readable bytes at `base`; it must cover SizeOfImage.
	[[nodiscard]] static std::expected<Image, ImageError> parse(const void* base, std::size_t size);

	// For a module the loader has already mapped: only the first page is trusted to learn SizeOfImage.
	[[nodiscard]] static std::expected<Image, ImageError> from_loaded_module(const void* base);

	[[nodiscard]] const std::byte* base() const noexcept
	{
		return m_base;
	}

	[[nodiscard]] std::size_t size() const noexcept
	{
		return m_size;
	}

	// Address of an RVA in the mapped image, for code that hooks or calls what is there. The caller checks the RVA.
	[[nodiscard]] void* address(std::uint32_t rva) const noexcept
	{
		return const_cast<std::byte*>(m_base) + rva;
	}

	[[nodiscard]] std::uint32_t time_date_stamp() const noexcept
	{
		return m_time_date_stamp;
	}

	[[nodiscard]] std::span<const Section> sections() const noexcept
	{
		return m_sections;
	}

	[[nodiscard]] const Section* find_section(std::string_view name) const noexcept;
	[[nodiscard]] std::span<const std::byte> section_bytes(const Section& section) const noexcept;

	// The first CodeView (PDB) record of the debug directory.
	[[nodiscard]] std::optional<CodeView> code_view() const;

	// The RVA of the delay-load import address table slot of `function`, imported by name from `dll` (compared
	// without case). The loader's helper fills the slot on the first call; until then it points at a thunk.
	[[nodiscard]] std::optional<std::uint32_t> delay_import_slot(std::string_view dll, std::string_view function) const;

private:
	Image() = default;

	const std::byte* m_base = nullptr;
	std::size_t m_size = 0;
	std::uint32_t m_time_date_stamp = 0;
	std::uint32_t m_debug_rva = 0;
	std::uint32_t m_debug_size = 0;
	std::uint32_t m_delay_rva = 0;
	std::uint32_t m_delay_size = 0;
	std::vector<Section> m_sections;
};

} // namespace e33::core::pe
