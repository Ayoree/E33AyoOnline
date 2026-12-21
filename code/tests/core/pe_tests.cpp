#include <e33/core/pe.hpp>

#include "synthetic_image.hpp"

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

using e33::core::pe::Image;
using e33::core::pe::ImageError;
using namespace e33::tests;

namespace
{

constexpr std::array<std::uint8_t, 4> some_text{ 0x90, 0x90, 0x90, 0xC3 };

constexpr CodeViewSpec sample_code_view{
	{ 0xC3, 0xA7, 0xF4, 0x93, 0xC3, 0x19, 0x31, 0x0A, 0x38, 0x24, 0x1E, 0x46, 0x8A, 0x81, 0x0E, 0xEC },
	7,
};

} // namespace

TEST_CASE("Image parses sections and the time stamp", "[core][pe]")
{
	const SyntheticImage synthetic(some_text);
	const auto image = Image::parse(synthetic.data(), synthetic.size());

	REQUIRE(image);
	CHECK(image->size() == image_size);
	CHECK(image->time_date_stamp() == 0x12345678);
	REQUIRE(image->sections().size() == 2);

	const auto* text = image->find_section(".text");
	REQUIRE(text != nullptr);
	CHECK(text->rva == text_rva);
	CHECK(text->size == some_text.size());
	const auto bytes = image->section_bytes(*text);
	REQUIRE(bytes.size() == some_text.size());
	CHECK(static_cast<std::uint8_t>(bytes.back()) == 0xC3);

	CHECK(image->find_section(".rdata") != nullptr);
	CHECK(image->find_section(".missing") == nullptr);
}

TEST_CASE("Image reads the CodeView record", "[core][pe]")
{
	const SyntheticImage synthetic(some_text, sample_code_view);
	const auto image = Image::parse(synthetic.data(), synthetic.size());
	REQUIRE(image);

	const auto code_view = image->code_view();
	REQUIRE(code_view);
	CHECK(code_view->guid == sample_code_view.guid);
	CHECK(code_view->age == 7);
}

TEST_CASE("Image without a usable CodeView record reports none", "[core][pe]")
{
	SyntheticImage synthetic(some_text, sample_code_view);

	SECTION("no debug directory")
	{
		const SyntheticImage plain(some_text);
		const auto image = Image::parse(plain.data(), plain.size());
		REQUIRE(image);
		CHECK_FALSE(image->code_view());
	}

	SECTION("entry of another type")
	{
		synthetic.debug_entry()->Type = IMAGE_DEBUG_TYPE_MISC;
		const auto image = Image::parse(synthetic.data(), synthetic.size());
		REQUIRE(image);
		CHECK_FALSE(image->code_view());
	}

	SECTION("wrong signature")
	{
		std::memcpy(synthetic.at_rva(code_view_rva), "NB10", 4);
		const auto image = Image::parse(synthetic.data(), synthetic.size());
		REQUIRE(image);
		CHECK_FALSE(image->code_view());
	}

	SECTION("record cut short")
	{
		synthetic.debug_entry()->SizeOfData = 10;
		const auto image = Image::parse(synthetic.data(), synthetic.size());
		REQUIRE(image);
		CHECK_FALSE(image->code_view());
	}

	SECTION("record outside the image")
	{
		synthetic.debug_entry()->AddressOfRawData = image_size - 8;
		const auto image = Image::parse(synthetic.data(), synthetic.size());
		REQUIRE(image);
		CHECK_FALSE(image->code_view());
	}

	SECTION("directory outside the image")
	{
		synthetic.nt()->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG].VirtualAddress = image_size - 4;
		const auto image = Image::parse(synthetic.data(), synthetic.size());
		REQUIRE(image);
		CHECK_FALSE(image->code_view());
	}

	SECTION("directory size beyond the image")
	{
		synthetic.nt()->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG].Size = 0xFFFFFFFF;
		const auto image = Image::parse(synthetic.data(), synthetic.size());
		REQUIRE(image);
		CHECK_FALSE(image->code_view());
	}

	SECTION("image without the debug data directory slot")
	{
		synthetic.nt()->OptionalHeader.NumberOfRvaAndSizes = 3;
		const auto image = Image::parse(synthetic.data(), synthetic.size());
		REQUIRE(image);
		CHECK_FALSE(image->code_view());
	}
}

TEST_CASE("Image rejects damaged headers", "[core][pe]")
{
	SyntheticImage synthetic(some_text);

	SECTION("buffer smaller than the DOS header")
	{
		const auto image = Image::parse(synthetic.data(), 16);
		REQUIRE_FALSE(image);
		CHECK(image.error() == ImageError::too_small);
	}

	SECTION("buffer smaller than SizeOfImage")
	{
		const auto image = Image::parse(synthetic.data(), image_size - 1);
		REQUIRE_FALSE(image);
		CHECK(image.error() == ImageError::too_small);
	}

	SECTION("no MZ")
	{
		synthetic.dos()->e_magic = 0;
		const auto image = Image::parse(synthetic.data(), synthetic.size());
		REQUIRE_FALSE(image);
		CHECK(image.error() == ImageError::bad_dos_header);
	}

	SECTION("NT headers beyond the buffer")
	{
		synthetic.dos()->e_lfanew = image_size - 8;
		const auto image = Image::parse(synthetic.data(), synthetic.size());
		REQUIRE_FALSE(image);
		CHECK(image.error() == ImageError::bad_nt_headers);
	}

	SECTION("negative e_lfanew")
	{
		synthetic.dos()->e_lfanew = -1;
		const auto image = Image::parse(synthetic.data(), synthetic.size());
		REQUIRE_FALSE(image);
		CHECK(image.error() == ImageError::bad_dos_header);
	}

	SECTION("no PE signature")
	{
		synthetic.nt()->Signature = 0;
		const auto image = Image::parse(synthetic.data(), synthetic.size());
		REQUIRE_FALSE(image);
		CHECK(image.error() == ImageError::bad_nt_headers);
	}

	SECTION("32-bit image")
	{
		synthetic.nt()->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
		const auto image = Image::parse(synthetic.data(), synthetic.size());
		REQUIRE_FALSE(image);
		CHECK(image.error() == ImageError::not_64_bit);
	}

	SECTION("section table beyond the image")
	{
		synthetic.nt()->FileHeader.NumberOfSections = 0xFFFF;
		const auto image = Image::parse(synthetic.data(), synthetic.size());
		REQUIRE_FALSE(image);
		CHECK(image.error() == ImageError::bad_section_table);
	}

	SECTION("section starting beyond the image")
	{
		auto* sections
			= reinterpret_cast<IMAGE_SECTION_HEADER*>(synthetic.at_rva(nt_offset + sizeof(IMAGE_NT_HEADERS64)));
		sections[0].VirtualAddress = image_size + 0x1000;
		const auto image = Image::parse(synthetic.data(), synthetic.size());
		REQUIRE_FALSE(image);
		CHECK(image.error() == ImageError::bad_section_table);
	}
}

TEST_CASE("Image clips a section that claims to extend past the image", "[core][pe]")
{
	SyntheticImage synthetic(some_text);
	auto* sections = reinterpret_cast<IMAGE_SECTION_HEADER*>(synthetic.at_rva(nt_offset + sizeof(IMAGE_NT_HEADERS64)));
	sections[1].Misc.VirtualSize = 0x100000;

	const auto image = Image::parse(synthetic.data(), synthetic.size());
	REQUIRE(image);
	const auto* rdata = image->find_section(".rdata");
	REQUIRE(rdata != nullptr);
	CHECK(rdata->rva + rdata->size == image_size);
}

TEST_CASE("The test executable itself is a readable image with a CodeView record", "[core][pe]")
{
	const auto image = Image::from_loaded_module(GetModuleHandleW(nullptr));
	REQUIRE(image);
	CHECK(image->find_section(".text") != nullptr);
	CHECK(image->code_view());
}

namespace
{

// A delay-load table in .rdata: "steam_api64.dll" importing SteamAPI_Init, an ordinal, then SteamAPI_RunCallbacks;
// and "other.dll" importing SteamAPI_RunCallbacks too, to check the DLL name decides.
void add_delay_imports(SyntheticImage& synthetic)
{
	constexpr std::uint32_t table = rdata_rva + 0x400;
	constexpr std::uint32_t names = rdata_rva + 0x500;
	constexpr std::uint32_t name_tables = rdata_rva + 0x600;
	constexpr std::uint32_t address_tables = rdata_rva + 0x700;

	const auto put_string = [&](std::uint32_t rva, std::string_view text)
	{
		std::memcpy(synthetic.at_rva(rva), text.data(), text.size());
		return rva;
	};
	const std::uint32_t steam_name = put_string(names, "STEAM_API64.dll");
	const std::uint32_t other_name = put_string(names + 0x20, "other.dll");
	const std::uint32_t init = put_string(names + 0x40 + 2, "SteamAPI_Init") - 2; // after the u16 hint
	const std::uint32_t run = put_string(names + 0x60 + 2, "SteamAPI_RunCallbacks") - 2;

	const std::uint64_t steam_thunks[] = { init, IMAGE_ORDINAL_FLAG64 | 7, run, 0 };
	std::memcpy(synthetic.at_rva(name_tables), steam_thunks, sizeof(steam_thunks));
	const std::uint64_t other_thunks[] = { run, 0 };
	std::memcpy(synthetic.at_rva(name_tables + 0x40), other_thunks, sizeof(other_thunks));

	IMAGE_DELAYLOAD_DESCRIPTOR descriptors[3]{};
	descriptors[0].Attributes.RvaBased = 1;
	descriptors[0].DllNameRVA = other_name;
	descriptors[0].ImportNameTableRVA = name_tables + 0x40;
	descriptors[0].ImportAddressTableRVA = address_tables + 0x40;
	descriptors[1].Attributes.RvaBased = 1;
	descriptors[1].DllNameRVA = steam_name;
	descriptors[1].ImportNameTableRVA = name_tables;
	descriptors[1].ImportAddressTableRVA = address_tables;
	std::memcpy(synthetic.at_rva(table), descriptors, sizeof(descriptors));

	auto& directory = synthetic.nt()->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
	directory.VirtualAddress = table;
	directory.Size = sizeof(descriptors);
}

} // namespace

TEST_CASE("Image finds a delay-load import slot by DLL and function name", "[core][pe]")
{
	SyntheticImage synthetic(some_text);
	add_delay_imports(synthetic);
	const auto image = Image::parse(synthetic.data(), synthetic.size());
	REQUIRE(image);

	CHECK(image->delay_import_slot("steam_api64.dll", "SteamAPI_RunCallbacks") == rdata_rva + 0x700 + 2 * 8);
	CHECK(image->delay_import_slot("steam_api64.dll", "SteamAPI_Init") == rdata_rva + 0x700);
	CHECK(image->delay_import_slot("other.dll", "SteamAPI_RunCallbacks") == rdata_rva + 0x700 + 0x40);
	CHECK_FALSE(image->delay_import_slot("steam_api64.dll", "SteamAPI_Shutdown"));
	CHECK_FALSE(image->delay_import_slot("missing.dll", "SteamAPI_Init"));
}

TEST_CASE("Image has no delay-load slot where the table is absent or out of bounds", "[core][pe]")
{
	SyntheticImage synthetic(some_text);
	CHECK_FALSE(Image::parse(synthetic.data(), synthetic.size())->delay_import_slot("a.dll", "f"));

	add_delay_imports(synthetic);
	synthetic.nt()->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT].VirtualAddress = image_size - 4;
	CHECK_FALSE(
		Image::parse(synthetic.data(), synthetic.size())->delay_import_slot("steam_api64.dll", "SteamAPI_Init"));

	// The test executable delay-loads nothing.
	CHECK_FALSE(Image::from_loaded_module(GetModuleHandleW(nullptr))->delay_import_slot("steam_api64.dll", "x"));
}
