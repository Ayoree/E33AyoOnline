#include <e33/core/hook.hpp>

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>

namespace hook = e33::core::hook;

namespace
{

using AddFn = int (*)(int, int);

[[clang::noinline]] int add_values(int a, int b)
{
	volatile int left = a;
	return left + b * 3 - 1;
}

[[clang::noinline]] int multiply_values(int a, int b)
{
	volatile int left = a;
	return left * b + 7;
}

AddFn g_original = nullptr;
std::atomic<int> g_detour_calls = 0;

int add_detour(int a, int b)
{
	++g_detour_calls;
	return g_original(a, b) + 1000;
}

int multiply_detour(int, int b)
{
	return b == 0 ? -1 : 0;
}

// Removes whatever a test case installed, even if a check failed
struct HookGuard
{
	~HookGuard()
	{
		hook::remove_all();
	}
};

} // namespace

TEST_CASE("A hooked function runs the detour, which can call the original", "[core][hook]")
{
	HookGuard guard;
	g_detour_calls = 0;
	REQUIRE(add_values(1, 2) == 6);

	const auto installed
		= hook::install("test.add", reinterpret_cast<void*>(&add_values), reinterpret_cast<void*>(&add_detour));
	REQUIRE(installed);
	g_original = installed->original<AddFn>();

	CHECK(add_values(1, 2) == 1006);
	CHECK(g_detour_calls == 1);
	CHECK(g_original(1, 2) == 6);

	hook::remove_all();
	CHECK(add_values(1, 2) == 6);
	CHECK(g_detour_calls == 1);
}

TEST_CASE("remove_all removes every hook", "[core][hook]")
{
	HookGuard guard;
	REQUIRE(hook::install("test.add", reinterpret_cast<void*>(&add_values), reinterpret_cast<void*>(&add_detour)));
	REQUIRE(hook::install(
		"test.multiply", reinterpret_cast<void*>(&multiply_values), reinterpret_cast<void*>(&multiply_detour)));
	CHECK(multiply_values(3, 4) == 0);

	hook::remove_all();
	CHECK(add_values(1, 2) == 6);
	CHECK(multiply_values(3, 4) == 19);
	// Nothing to remove the second time
	hook::remove_all();
}

TEST_CASE("A hook that cannot be installed says why and leaves the target alone", "[core][hook]")
{
	HookGuard guard;

	// Code that does not decode: 0x06 (push es) does not exist in 64-bit mode
	auto* code
		= static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	REQUIRE(code != nullptr);
	std::memset(code, 0x06, 64);

	const auto result = hook::install("test.invalid", code, reinterpret_cast<void*>(&add_detour));
	REQUIRE_FALSE(result);
	CHECK(result.error().starts_with("hook test.invalid: "));
	CHECK(result.error().contains("cannot decode"));
	CHECK(code[0] == 0x06);

	VirtualFree(code, 0, MEM_RELEASE);
	CHECK(add_values(1, 2) == 6);
}
