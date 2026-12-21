// version.dll stand-in. Forwards the whole export table to the system DLL, and in the game process
// loads the mod before the game's first instruction runs.
#include <strsafe.h>
#include <windows.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>

// The loader resolves each forwarder itself, so there is no code behind these exports. GLOBALROOT keeps the path
// independent of where Windows is installed.
#define E33_FORWARD(name)                                                                                              \
	__pragma(comment(linker, "/export:" #name "=\\\\.\\GLOBALROOT\\SystemRoot\\System32\\version.dll." #name))

E33_FORWARD(GetFileVersionInfoA)
E33_FORWARD(GetFileVersionInfoByHandle)
E33_FORWARD(GetFileVersionInfoExA)
E33_FORWARD(GetFileVersionInfoExW)
E33_FORWARD(GetFileVersionInfoSizeA)
E33_FORWARD(GetFileVersionInfoSizeExA)
E33_FORWARD(GetFileVersionInfoSizeExW)
E33_FORWARD(GetFileVersionInfoSizeW)
E33_FORWARD(GetFileVersionInfoW)
E33_FORWARD(VerFindFileA)
E33_FORWARD(VerFindFileW)
E33_FORWARD(VerInstallFileA)
E33_FORWARD(VerInstallFileW)
E33_FORWARD(VerLanguageNameA)
E33_FORWARD(VerLanguageNameW)
E33_FORWARD(VerQueryValueA)
E33_FORWARD(VerQueryValueW)

namespace
{

constexpr wchar_t game_exe_name[] = L"SandFall-Win64-Shipping.exe";
constexpr wchar_t mod_relative_path[] = L"E33AyoOnline\\E33AyoOnline.dll";
constexpr char mod_init_export[] = "E33Init";

// jmp [rip+0] followed by the 8-byte address it jumps to
constexpr std::size_t patch_size = 14;

std::uint8_t g_entry_bytes[patch_size];
void* g_entry = nullptr;
wchar_t g_proxy_directory[MAX_PATH];

void report(const wchar_t* what, DWORD error)
{
	wchar_t code[11]{};
	_ultow_s(error, code, 10);
	wchar_t message[MAX_PATH + 128] = L"E33AyoOnline proxy: ";
	StringCchCatW(message, ARRAYSIZE(message), what);
	StringCchCatW(message, ARRAYSIZE(message), L" (error ");
	StringCchCatW(message, ARRAYSIZE(message), code);
	StringCchCatW(message, ARRAYSIZE(message), L")\n");
	OutputDebugStringW(message);
}

void restore_entry()
{
	DWORD old_protection = 0;
	if (VirtualProtect(g_entry, patch_size, PAGE_EXECUTE_READWRITE, &old_protection))
	{
		std::memcpy(g_entry, g_entry_bytes, patch_size);
		VirtualProtect(g_entry, patch_size, old_protection, &old_protection);
		FlushInstructionCache(GetCurrentProcess(), g_entry, patch_size);
	}
	else
	{
		report(L"cannot restore the entry point", GetLastError());
	}
}

void load_mod()
{
	wchar_t path[MAX_PATH];
	if (FAILED(StringCchCopyW(path, ARRAYSIZE(path), g_proxy_directory))
		|| FAILED(StringCchCatW(path, ARRAYSIZE(path), mod_relative_path)))
	{
		report(L"mod path is too long", 0);
		return;
	}

	HMODULE mod = LoadLibraryW(path);
	if (mod == nullptr)
	{
		report(path, GetLastError());
		return;
	}

	using InitFn = bool (*)();
	const auto init = reinterpret_cast<InitFn>(GetProcAddress(mod, mod_init_export));
	if (init == nullptr)
	{
		report(L"mod has no E33Init", GetLastError());
		FreeLibrary(mod);
		return;
	}
	if (!init())
	{
		FreeLibrary(mod);
	}
}

// Runs in place of the game's entry point, on the main thread, after every DLL is initialized
DWORD WINAPI entry_stub(void* parameter)
{
	restore_entry();
	load_mod();
	return reinterpret_cast<DWORD(WINAPI*)(void*)>(g_entry)(parameter);
}

bool is_game_process()
{
	wchar_t path[MAX_PATH];
	const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
	if (length == 0 || length >= MAX_PATH)
	{
		return false;
	}
	const wchar_t* name = std::wcsrchr(path, L'\\');
	return CompareStringOrdinal(name != nullptr ? name + 1 : path, -1, game_exe_name, -1, TRUE) == CSTR_EQUAL;
}

bool patch_entry()
{
	auto* exe = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr));
	const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe);
	const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(exe + dos->e_lfanew);
	g_entry = exe + nt->OptionalHeader.AddressOfEntryPoint;

	DWORD old_protection = 0;
	if (!VirtualProtect(g_entry, patch_size, PAGE_EXECUTE_READWRITE, &old_protection))
	{
		report(L"cannot patch the entry point", GetLastError());
		return false;
	}

	std::memcpy(g_entry_bytes, g_entry, patch_size);
	std::uint8_t patch[patch_size] = { 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 };
	const auto stub = reinterpret_cast<std::uintptr_t>(&entry_stub);
	std::memcpy(patch + 6, &stub, sizeof(stub));
	std::memcpy(g_entry, patch, patch_size);

	VirtualProtect(g_entry, patch_size, old_protection, &old_protection);
	FlushInstructionCache(GetCurrentProcess(), g_entry, patch_size);
	return true;
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
	if (reason != DLL_PROCESS_ATTACH)
	{
		return TRUE;
	}

	DisableThreadLibraryCalls(instance);
	if (!is_game_process())
	{
		return TRUE;
	}

	wchar_t* directory_end = nullptr;
	const DWORD length = GetModuleFileNameW(instance, g_proxy_directory, MAX_PATH);
	if (length > 0 && length < MAX_PATH)
	{
		directory_end = std::wcsrchr(g_proxy_directory, L'\\');
	}
	if (directory_end == nullptr)
	{
		report(L"cannot find the proxy directory", GetLastError());
		return TRUE;
	}
	directory_end[1] = L'\0';

	patch_entry();
	return TRUE;
}
