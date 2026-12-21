#include "steam_hook.hpp"

#include <e33/core/log.hpp>
#include <e33/net/steam.hpp>

#include <windows.h>

#include <array>
#include <cstdint>
#include <format>

namespace e33::mod
{

namespace
{

using SteamCall = void (*)();

// The DLL is mapped by the time the game makes either call: it calls SteamAPI_Init through the same delay-load table
// first.
SteamCall real_export(const char* name)
{
	const HMODULE steam = GetModuleHandleW(L"steam_api64.dll");
	return steam != nullptr ? reinterpret_cast<SteamCall>(GetProcAddress(steam, name)) : nullptr;
}

void run_callbacks_hook()
{
	static const SteamCall real = real_export("SteamAPI_RunCallbacks");
	net::steam::on_dispatch();
	if (real != nullptr)
	{
		real();
	}
}

void shutdown_hook()
{
	static const SteamCall real = real_export("SteamAPI_Shutdown");
	net::steam::shut_down();
	if (real != nullptr)
	{
		real();
	}
}

struct Slot
{
	const char* name;
	SteamCall hook;
	std::uint32_t rva = 0;
};

} // namespace

std::expected<void, std::string> install_steam_hook(const core::pe::Image& exe)
{
	std::array slots{ Slot{ "SteamAPI_RunCallbacks", &run_callbacks_hook },
		Slot{ "SteamAPI_Shutdown", &shutdown_hook } };
	// Both or neither: Steam without the shutdown's slot would be called after the game shut it down
	for (Slot& slot : slots)
	{
		const auto rva = exe.delay_import_slot("steam_api64.dll", slot.name);
		if (!rva)
		{
			return std::unexpected(std::format("the game does not delay-load steam_api64.dll!{}", slot.name));
		}
		slot.rva = *rva;
	}
	for (const Slot& slot : slots)
	{
		auto* const target = static_cast<void**>(exe.address(slot.rva));
		DWORD old_protection = 0;
		if (!VirtualProtect(target, sizeof(void*), PAGE_READWRITE, &old_protection))
		{
			return std::unexpected(std::format("cannot write the import slot (error {})", GetLastError()));
		}
		*target = reinterpret_cast<void*>(slot.hook);
		DWORD ignored = 0;
		VirtualProtect(target, sizeof(void*), old_protection, &ignored);
		core::log::info("steam: {} slot at rva 0x{:X} goes through the mod", slot.name, slot.rva);
	}
	return {};
}

} // namespace e33::mod
