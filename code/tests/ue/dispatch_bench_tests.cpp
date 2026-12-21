#include "synthetic_ue.hpp"

#include <e33/ue/fname.hpp>
#include <e33/ue/hooks.hpp>
#include <e33/ue/layout.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/runtime.hpp>

#include <e33/core/perf.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <thread>
#include <vector>

using namespace e33;
using e33::tests::SyntheticUe;

namespace
{

using Clock = core::perf::Clock;

double per_call_ns(Clock::duration time, std::size_t calls)
{
	return static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(time).count())
		   / static_cast<double>(calls);
}

} // namespace

// The dispatcher's own cost on a Blueprint call, which no perf section measures: run by hand in Debug and Release
// (e33_ue_tests "[perf]"), it prints the figures.
TEST_CASE("The dispatcher's cost on a Blueprint call", "[.][perf]")
{
	SyntheticUe world;
	ue::names::init(world.pool());
	ue::objects::init(world.array());

	constexpr std::size_t function_count = 2000;
	ue::UObject* package = world.package(L"/Game/Bench");
	ue::UClass* klass = world.make_class(L"Bench_C", package);
	std::vector<ue::UObject*> functions;
	std::vector<std::array<std::byte, 0x100>> frames(function_count);
	for (std::size_t i = 0; i < function_count; ++i)
	{
		functions.push_back(world.make_function(klass, std::format(L"F{}", i)));
		std::memcpy(frames[i].data() + ue::layout::fframe::node, &functions.back(), sizeof(void*));
	}

	// About as many hooks as the game layer adds, on other functions
	std::vector<ue::Handle> hooks;
	for (int i = 0; i < 300; ++i)
	{
		auto hook = ue::hooks::add(std::format(L"/Game/Other{}.Other{}_C:Function", i, i), [](ue::Call&) {}, {},
			{ .game_thread_only = false, .whole_class = false, .name_suffixes = {}, .name_prefixes = {} });
		REQUIRE(hook);
		hooks.push_back(std::move(*hook));
	}
	ue::runtime::detail::set_game_thread(true);

	int context = 0;
	const auto run_all = [&]
	{
		for (std::size_t i = 0; i < function_count; ++i)
		{
			ue::hooks::detail::dispatch_script(&context, frames[i].data(), nullptr, [] {});
		}
	};

	Clock::time_point start = Clock::now();
	run_all();
	const Clock::duration first = Clock::now() - start;

	constexpr int rounds = 50;
	start = Clock::now();
	for (int round = 0; round < rounds; ++round)
	{
		run_all();
	}
	const Clock::duration decided = Clock::now() - start;

	// Four threads at once, as the engine's worker threads run Blueprint functions beside the game thread
	start = Clock::now();
	{
		std::vector<std::jthread> threads;
		for (int t = 0; t < 4; ++t)
		{
			threads.emplace_back(
				[&]
				{
					for (int round = 0; round < rounds; ++round)
					{
						run_all();
					}
				});
		}
	}
	const Clock::duration parallel = Clock::now() - start;

	std::printf("dispatch: %zu first calls %.0f us (%.0f ns each); decided %.0f ns a call alone, %.0f ns with 4 "
				"threads\n",
		function_count, per_call_ns(first, 1) / 1000.0, per_call_ns(first, function_count),
		per_call_ns(decided, rounds * function_count), per_call_ns(parallel, rounds * function_count));
	ue::runtime::detail::set_game_thread(false);
}

namespace
{

std::atomic<std::uint64_t> g_random_calls{ 0 };

void __fastcall bench_random(void*, void*, void*)
{
	g_random_calls.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

// The hooks the game layer has at a hit: whole-class hooks with name filters (decided at a function's first call), a
// hooked Blueprint function's call, and a hooked native function's thunk, which the game's random functions are and
// the engine's worker threads call too (e33_ue_tests "[perf]").
TEST_CASE("The dispatcher's cost with the game layer's kinds of hooks", "[.][perf]")
{
	SyntheticUe world;
	ue::names::init(world.pool());
	ue::objects::init(world.array());

	// A Blueprint class six classes deep, as a battle character's is
	ue::UObject* package = world.package(L"/Game/Bench");
	ue::UClass* klass = nullptr;
	for (int depth = 0; depth < 6; ++depth)
	{
		klass = world.make_class(std::format(L"Bench{}_C", depth), package, klass);
	}
	constexpr std::size_t function_count = 1500;
	constexpr std::size_t hooked_count = 20;
	std::vector<std::array<std::byte, 0x100>> frames(function_count);
	for (std::size_t i = 0; i < function_count; ++i)
	{
		ue::UObject* function
			= world.make_function(klass, i < hooked_count ? std::format(L"Hooked{}", i) : std::format(L"F{}", i));
		std::memcpy(frames[i].data() + ue::layout::fframe::node, &function, sizeof function);
	}

	std::vector<ue::Handle> hooks;
	const auto add = [&](std::wstring_view path, ue::Options options)
	{
		auto hook = ue::hooks::add(path, [](ue::Call&) {}, [](ue::Call&) {}, std::move(options));
		REQUIRE(hook);
		hooks.push_back(std::move(*hook));
	};
	for (int i = 0; i < 300; ++i)
	{
		add(std::format(L"/Game/Other{}.Other{}_C:Function", i, i), {});
	}
	// Whole classes elsewhere: three of every function, six limited to ten names each, as the battle's trace has
	for (int i = 0; i < 9; ++i)
	{
		ue::Options options{ .game_thread_only = true, .whole_class = true, .name_suffixes = {}, .name_prefixes = {} };
		if (i >= 3)
		{
			for (int name = 0; name < 10; ++name)
			{
				options.name_suffixes.push_back(std::format(L"Traced{}", name));
			}
		}
		add(std::format(L"/Game/Class{}.Class{}_C", i, i), std::move(options));
	}
	// One whole class this one derives from, limited to the hooked functions
	add(L"/Game/Bench.Bench2_C",
		{ .game_thread_only = true, .whole_class = true, .name_suffixes = {}, .name_prefixes = { L"Hooked" } });

	ue::UClass* math = world.make_class(L"Math", world.package(L"/Script/Bench"));
	ue::UObject* random = world.make_function(math, L"Random", ue::layout::func_native);
	const auto original = &bench_random;
	std::memcpy(reinterpret_cast<std::byte*>(random) + ue::layout::ufunction::func, &original, sizeof original);
	add(L"/Script/Bench.Math:Random", {});
	ue::hooks::detail::resolve_pending();
	using Thunk = void(__fastcall*)(void*, void*, void*);
	Thunk thunk = nullptr;
	std::memcpy(&thunk, reinterpret_cast<std::byte*>(random) + ue::layout::ufunction::func, sizeof thunk);
	REQUIRE(thunk != original);

	ue::runtime::detail::set_game_thread(true);
	ue::runtime::detail::set_ready(true);
	int context = 0;
	const auto run = [&](std::size_t from, std::size_t to)
	{
		for (std::size_t i = from; i < to; ++i)
		{
			ue::hooks::detail::dispatch_script(&context, frames[i].data(), nullptr, [] {});
		}
	};

	Clock::time_point start = Clock::now();
	run(0, function_count);
	const Clock::duration first = Clock::now() - start;

	constexpr int rounds = 50;
	start = Clock::now();
	for (int round = 0; round < rounds; ++round)
	{
		run(hooked_count, function_count);
	}
	const Clock::duration unhooked = Clock::now() - start;

	constexpr int hooked_rounds = 2000;
	start = Clock::now();
	for (int round = 0; round < hooked_rounds; ++round)
	{
		run(0, hooked_count);
	}
	const Clock::duration hooked = Clock::now() - start;

	// A native's frame from ProcessEvent: no bytecode
	std::array<std::byte, 0x100> native_frame{};
	std::memcpy(native_frame.data() + ue::layout::fframe::node, &random, sizeof random);
	constexpr std::size_t native_calls = 40'000;
	start = Clock::now();
	for (std::size_t i = 0; i < native_calls; ++i)
	{
		thunk(&context, native_frame.data(), nullptr);
	}
	const Clock::duration native_game = Clock::now() - start;

	// The engine's worker threads, where the hook does not run
	start = Clock::now();
	{
		std::vector<std::jthread> threads;
		for (int t = 0; t < 4; ++t)
		{
			threads.emplace_back(
				[&]
				{
					for (std::size_t i = 0; i < native_calls; ++i)
					{
						thunk(&context, native_frame.data(), nullptr);
					}
				});
		}
	}
	const Clock::duration native_workers = Clock::now() - start;
	CHECK(g_random_calls.load() == 5 * native_calls);

	std::printf("dispatch with whole-class hooks: %zu first calls %.0f us (%.0f ns each); decided %.0f ns a call; a "
				"hooked Blueprint call %.0f ns; a hooked native %.0f ns on the game thread, %.0f ns a call on 4 other "
				"threads\n",
		function_count, per_call_ns(first, 1) / 1000.0, per_call_ns(first, function_count),
		per_call_ns(unhooked, rounds * (function_count - hooked_count)),
		per_call_ns(hooked, hooked_rounds * hooked_count), per_call_ns(native_game, native_calls),
		per_call_ns(native_workers, 4 * native_calls));
	ue::runtime::detail::set_ready(false);
	ue::runtime::detail::set_game_thread(false);
}
