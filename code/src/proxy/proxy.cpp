// version.dll stand-in. Forwards the whole export table to the system DLL, and in the game process
// loads the mod before the game's first instruction runs.
#include <strsafe.h>
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>

#ifdef E33_PROXY_TEST
HMODULE load_version_library(LPCWSTR path);
#define E33_EXPORT(name)
#else
#define load_version_library LoadLibraryW
#define E33_EXPORT(name) __pragma(comment(linker, "/export:" #name "=e33_forward_" #name))
#endif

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

HINSTANCE g_self = nullptr;
HMODULE g_system_version = nullptr;
INIT_ONCE g_system_version_once = INIT_ONCE_STATIC_INIT;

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

// Wine and Proton cannot resolve GLOBALROOT forwarders. Retry failed loads on the next call.
BOOL CALLBACK load_system_version(PINIT_ONCE, PVOID, PVOID*)
{
	wchar_t path[MAX_PATH];
	const UINT length = GetSystemDirectoryW(path, ARRAYSIZE(path));
	if (length == 0 || length >= ARRAYSIZE(path))
	{
		report(L"cannot find the system directory", GetLastError());
		return FALSE;
	}
	if (FAILED(StringCchCatW(path, ARRAYSIZE(path), L"\\version.dll")))
	{
		report(L"system version.dll path is too long", 0);
		return FALSE;
	}
	HMODULE module = load_version_library(path);
	if (module == nullptr)
	{
		report(path, GetLastError());
		return FALSE;
	}
	if (module == g_self)
	{
		FreeLibrary(module);
		report(L"system version.dll resolved back to the proxy", 0);
		return FALSE;
	}
	g_system_version = module;
	return TRUE;
}

template<typename Fn> Fn resolve_export(std::atomic<FARPROC>& cache, const char* name)
{
	FARPROC target = cache.load(std::memory_order_acquire);
	if (target == nullptr)
	{
		if (!InitOnceExecuteOnce(&g_system_version_once, &load_system_version, nullptr, nullptr))
		{
			return nullptr;
		}
		target = GetProcAddress(g_system_version, name);
		if (target != nullptr)
		{
			cache.store(target, std::memory_order_release);
		}
	}
	return reinterpret_cast<Fn>(target);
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

extern "C"
{

E33_EXPORT(GetFileVersionInfoA)
BOOL WINAPI e33_forward_GetFileVersionInfoA(LPCSTR filename, DWORD handle, DWORD len, LPVOID data)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = BOOL(WINAPI*)(LPCSTR, DWORD, DWORD, LPVOID);
	if (const auto fn = resolve_export<Fn>(cache, "GetFileVersionInfoA"))
	{
		return fn(filename, handle, len, data);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return FALSE;
}

E33_EXPORT(GetFileVersionInfoByHandle)
BOOL WINAPI e33_forward_GetFileVersionInfoByHandle(DWORD flags, HANDLE file, LPVOID* data, LPDWORD size)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = BOOL(WINAPI*)(DWORD, HANDLE, LPVOID*, LPDWORD);
	if (const auto fn = resolve_export<Fn>(cache, "GetFileVersionInfoByHandle"))
	{
		return fn(flags, file, data, size);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return FALSE;
}

E33_EXPORT(GetFileVersionInfoExA)
BOOL WINAPI e33_forward_GetFileVersionInfoExA(DWORD flags, LPCSTR filename, DWORD handle, DWORD len, LPVOID data)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = BOOL(WINAPI*)(DWORD, LPCSTR, DWORD, DWORD, LPVOID);
	if (const auto fn = resolve_export<Fn>(cache, "GetFileVersionInfoExA"))
	{
		return fn(flags, filename, handle, len, data);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return FALSE;
}

E33_EXPORT(GetFileVersionInfoExW)
BOOL WINAPI e33_forward_GetFileVersionInfoExW(DWORD flags, LPCWSTR filename, DWORD handle, DWORD len, LPVOID data)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = BOOL(WINAPI*)(DWORD, LPCWSTR, DWORD, DWORD, LPVOID);
	if (const auto fn = resolve_export<Fn>(cache, "GetFileVersionInfoExW"))
	{
		return fn(flags, filename, handle, len, data);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return FALSE;
}

E33_EXPORT(GetFileVersionInfoSizeA)
DWORD WINAPI e33_forward_GetFileVersionInfoSizeA(LPCSTR filename, LPDWORD handle)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = DWORD(WINAPI*)(LPCSTR, LPDWORD);
	if (const auto fn = resolve_export<Fn>(cache, "GetFileVersionInfoSizeA"))
	{
		return fn(filename, handle);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return 0;
}

E33_EXPORT(GetFileVersionInfoSizeExA)
DWORD WINAPI e33_forward_GetFileVersionInfoSizeExA(DWORD flags, LPCSTR filename, LPDWORD handle)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = DWORD(WINAPI*)(DWORD, LPCSTR, LPDWORD);
	if (const auto fn = resolve_export<Fn>(cache, "GetFileVersionInfoSizeExA"))
	{
		return fn(flags, filename, handle);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return 0;
}

E33_EXPORT(GetFileVersionInfoSizeExW)
DWORD WINAPI e33_forward_GetFileVersionInfoSizeExW(DWORD flags, LPCWSTR filename, LPDWORD handle)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = DWORD(WINAPI*)(DWORD, LPCWSTR, LPDWORD);
	if (const auto fn = resolve_export<Fn>(cache, "GetFileVersionInfoSizeExW"))
	{
		return fn(flags, filename, handle);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return 0;
}

E33_EXPORT(GetFileVersionInfoSizeW)
DWORD WINAPI e33_forward_GetFileVersionInfoSizeW(LPCWSTR filename, LPDWORD handle)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = DWORD(WINAPI*)(LPCWSTR, LPDWORD);
	if (const auto fn = resolve_export<Fn>(cache, "GetFileVersionInfoSizeW"))
	{
		return fn(filename, handle);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return 0;
}

E33_EXPORT(GetFileVersionInfoW)
BOOL WINAPI e33_forward_GetFileVersionInfoW(LPCWSTR filename, DWORD handle, DWORD len, LPVOID data)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD, LPVOID);
	if (const auto fn = resolve_export<Fn>(cache, "GetFileVersionInfoW"))
	{
		return fn(filename, handle, len, data);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return FALSE;
}

E33_EXPORT(VerFindFileA)
DWORD WINAPI e33_forward_VerFindFileA(DWORD flags, LPCSTR file_name, LPCSTR win_dir, LPCSTR app_dir, LPSTR cur_dir,
	PUINT cur_dir_len, LPSTR dest_dir, PUINT dest_dir_len)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = DWORD(WINAPI*)(DWORD, LPCSTR, LPCSTR, LPCSTR, LPSTR, PUINT, LPSTR, PUINT);
	if (const auto fn = resolve_export<Fn>(cache, "VerFindFileA"))
	{
		return fn(flags, file_name, win_dir, app_dir, cur_dir, cur_dir_len, dest_dir, dest_dir_len);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return 0;
}

E33_EXPORT(VerFindFileW)
DWORD WINAPI e33_forward_VerFindFileW(DWORD flags, LPCWSTR file_name, LPCWSTR win_dir, LPCWSTR app_dir, LPWSTR cur_dir,
	PUINT cur_dir_len, LPWSTR dest_dir, PUINT dest_dir_len)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = DWORD(WINAPI*)(DWORD, LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, PUINT, LPWSTR, PUINT);
	if (const auto fn = resolve_export<Fn>(cache, "VerFindFileW"))
	{
		return fn(flags, file_name, win_dir, app_dir, cur_dir, cur_dir_len, dest_dir, dest_dir_len);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return 0;
}

E33_EXPORT(VerInstallFileA)
DWORD WINAPI e33_forward_VerInstallFileA(DWORD flags, LPCSTR src_file_name, LPCSTR dest_file_name, LPCSTR src_dir,
	LPCSTR dest_dir, LPCSTR cur_dir, LPSTR tmp_file, PUINT tmp_file_len)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = DWORD(WINAPI*)(DWORD, LPCSTR, LPCSTR, LPCSTR, LPCSTR, LPCSTR, LPSTR, PUINT);
	if (const auto fn = resolve_export<Fn>(cache, "VerInstallFileA"))
	{
		return fn(flags, src_file_name, dest_file_name, src_dir, dest_dir, cur_dir, tmp_file, tmp_file_len);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return VIF_CANNOTREADSRC;
}

E33_EXPORT(VerInstallFileW)
DWORD WINAPI e33_forward_VerInstallFileW(DWORD flags, LPCWSTR src_file_name, LPCWSTR dest_file_name, LPCWSTR src_dir,
	LPCWSTR dest_dir, LPCWSTR cur_dir, LPWSTR tmp_file, PUINT tmp_file_len)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = DWORD(WINAPI*)(DWORD, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPWSTR, PUINT);
	if (const auto fn = resolve_export<Fn>(cache, "VerInstallFileW"))
	{
		return fn(flags, src_file_name, dest_file_name, src_dir, dest_dir, cur_dir, tmp_file, tmp_file_len);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return VIF_CANNOTREADSRC;
}

E33_EXPORT(VerLanguageNameA)
DWORD WINAPI e33_forward_VerLanguageNameA(DWORD lang, LPSTR out_lang, DWORD out_len)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = DWORD(WINAPI*)(DWORD, LPSTR, DWORD);
	if (const auto fn = resolve_export<Fn>(cache, "VerLanguageNameA"))
	{
		return fn(lang, out_lang, out_len);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return 0;
}

E33_EXPORT(VerLanguageNameW)
DWORD WINAPI e33_forward_VerLanguageNameW(DWORD lang, LPWSTR out_lang, DWORD out_len)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = DWORD(WINAPI*)(DWORD, LPWSTR, DWORD);
	if (const auto fn = resolve_export<Fn>(cache, "VerLanguageNameW"))
	{
		return fn(lang, out_lang, out_len);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return 0;
}

E33_EXPORT(VerQueryValueA)
BOOL WINAPI e33_forward_VerQueryValueA(LPCVOID block, LPCSTR sub_block, LPVOID* buffer, PUINT len)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = BOOL(WINAPI*)(LPCVOID, LPCSTR, LPVOID*, PUINT);
	if (const auto fn = resolve_export<Fn>(cache, "VerQueryValueA"))
	{
		return fn(block, sub_block, buffer, len);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return FALSE;
}

E33_EXPORT(VerQueryValueW)
BOOL WINAPI e33_forward_VerQueryValueW(LPCVOID block, LPCWSTR sub_block, LPVOID* buffer, PUINT len)
{
	static std::atomic<FARPROC> cache{ nullptr };
	using Fn = BOOL(WINAPI*)(LPCVOID, LPCWSTR, LPVOID*, PUINT);
	if (const auto fn = resolve_export<Fn>(cache, "VerQueryValueW"))
	{
		return fn(block, sub_block, buffer, len);
	}
	SetLastError(ERROR_PROC_NOT_FOUND);
	return FALSE;
}

} // extern "C"

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
	if (reason != DLL_PROCESS_ATTACH)
	{
		return TRUE;
	}

	g_self = instance;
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
