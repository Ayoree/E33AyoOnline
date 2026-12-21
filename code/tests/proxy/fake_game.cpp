// Stands in for the game in proxy_tests.cpp: imports version.dll, then reports what the process looks like by the
// time main runs. The report goes to report.txt next to the executable.
#include <windows.h>

#include <psapi.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace
{

bool same_path(const std::filesystem::path& left, const std::filesystem::path& right)
{
	std::error_code error;
	return std::filesystem::equivalent(left, right, error);
}

std::filesystem::path module_path(HMODULE module)
{
	wchar_t path[MAX_PATH];
	const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
	return length > 0 && length < MAX_PATH ? std::filesystem::path(path) : std::filesystem::path();
}

} // namespace

int main()
{
	const std::filesystem::path exe = module_path(nullptr);
	const std::filesystem::path directory = exe.parent_path();

	wchar_t system_directory[MAX_PATH];
	GetSystemDirectoryW(system_directory, MAX_PATH);
	const std::filesystem::path system_version = std::filesystem::path(system_directory) / L"version.dll";

	// A real call through the imports of this executable
	DWORD ignored = 0;
	const DWORD version_size
		= GetFileVersionInfoSizeW((std::filesystem::path(system_directory) / L"kernel32.dll").c_str(), &ignored);

	bool system_version_loaded = false;
	std::vector<HMODULE> modules(1024);
	DWORD needed = 0;
	if (K32EnumProcessModules(
			GetCurrentProcess(), modules.data(), static_cast<DWORD>(modules.size() * sizeof(HMODULE)), &needed))
	{
		for (DWORD i = 0; i < needed / sizeof(HMODULE); ++i)
		{
			system_version_loaded = system_version_loaded || same_path(module_path(modules[i]), system_version);
		}
	}

	const HMODULE proxy = GetModuleHandleW(L"version.dll");
	std::ofstream report(directory / "report.txt");
	report << "marker_at_main=" << std::filesystem::exists(directory / "init.marker") << "\n";
	report << "mod_loaded=" << (GetModuleHandleW(L"E33AyoOnline.dll") != nullptr) << "\n";
	report << "version_call_works=" << (version_size > 0) << "\n";
	report << "proxy_loaded=" << (proxy != nullptr && same_path(module_path(proxy), directory / "version.dll")) << "\n";
	report << "system_version_loaded=" << system_version_loaded << "\n";
	return 0;
}
