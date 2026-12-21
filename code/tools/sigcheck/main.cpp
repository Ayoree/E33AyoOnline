// sigcheck <path to the game executable>
// Maps the executable the way the loader does, without running it, and scans it for every signature of the mod.
// Prints the build id, the RVA of each signature or why it failed, and exits with 1 if a required one is missing.
#include <e33/core/build.hpp>
#include <e33/core/pe.hpp>
#include <e33/core/sig.hpp>
#include <e33/core/text.hpp>
#include <e33/ue/signatures.hpp>

#include <windows.h>

#include <cstdio>
#include <format>
#include <string>

namespace
{

using namespace e33;

struct Mapping
{
	HANDLE file = INVALID_HANDLE_VALUE;
	HANDLE section = nullptr;
	void* view = nullptr;
	std::size_t size = 0;

	~Mapping()
	{
		if (view != nullptr)
		{
			UnmapViewOfFile(view);
		}
		if (section != nullptr)
		{
			CloseHandle(section);
		}
		if (file != INVALID_HANDLE_VALUE)
		{
			CloseHandle(file);
		}
	}
};

// SEC_IMAGE lays the sections out at their RVAs, as in a running process
bool map_image(const wchar_t* path, Mapping& mapping)
{
	mapping.file
		= CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (mapping.file == INVALID_HANDLE_VALUE)
	{
		return false;
	}
	mapping.section = CreateFileMappingW(mapping.file, nullptr, PAGE_READONLY | SEC_IMAGE, 0, 0, nullptr);
	if (mapping.section == nullptr)
	{
		return false;
	}
	mapping.view = MapViewOfFile(mapping.section, FILE_MAP_READ, 0, 0, 0);
	return mapping.view != nullptr;
}

void print(const std::string& line)
{
	std::fputs((line + "\n").c_str(), stdout);
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
	if (argc != 2)
	{
		std::fputs("usage: e33_sigcheck <game executable>\n", stderr);
		return 2;
	}

	Mapping mapping;
	if (!map_image(argv[1], mapping))
	{
		print(std::format("cannot map '{}' as an image: error {}", core::text::to_utf8(argv[1]), GetLastError()));
		return 2;
	}

	const auto image = core::pe::Image::from_loaded_module(mapping.view);
	if (!image)
	{
		print(std::format("not a usable image: {}", core::pe::describe(image.error())));
		return 2;
	}

	if (const auto build = core::read_build_id(*image))
	{
		print(std::format(
			"build id: {}, time stamp 0x{:08X}, image size 0x{:X}", *build, image->time_date_stamp(), image->size()));
	}
	else
	{
		print("build id: none (no CodeView record)");
	}

	const core::sig::Report report = core::sig::scan(*image, ue::signatures());
	for (const core::sig::Entry& entry : report.entries())
	{
		const char* need = entry.signature->need == core::sig::Need::required ? "required" : "optional";
		if (entry.outcome == core::sig::Outcome::found)
		{
			print(std::format("{:<28} {:<8} rva 0x{:X}", entry.signature->name, need, entry.rva));
			continue;
		}
		std::string hits;
		for (std::size_t i = 0; i < entry.hits; ++i)
		{
			hits += std::format(" 0x{:X}", entry.hit_rvas[i]);
		}
		print(std::format("{:<28} {:<8} {}{}", entry.signature->name, need, core::sig::to_string(entry.outcome), hits));
	}
	print(std::format("{} signatures in {} ms", report.entries().size(), report.elapsed().count() / 1000));
	return report.complete() ? 0 : 1;
}
