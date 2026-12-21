#include <e33/ue/crt.hpp>

#include <windows.h>

namespace e33::ue::crt
{

namespace
{

using Srand = void(__cdecl*)(unsigned int);

Srand resolve() noexcept
{
	const HMODULE ucrt = GetModuleHandleW(L"ucrtbase.dll");
	return ucrt != nullptr ? reinterpret_cast<Srand>(GetProcAddress(ucrt, "srand")) : nullptr;
}

} // namespace

bool seed(std::uint32_t value) noexcept
{
	static const Srand srand_of_game = resolve();
	if (srand_of_game == nullptr)
	{
		return false;
	}
	srand_of_game(value);
	return true;
}

} // namespace e33::ue::crt
