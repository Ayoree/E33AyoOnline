// The adapters' reflection helpers over the synthetic UE.
#include "reflected.hpp"
#include "synthetic_ue.hpp"
#include "ue_access.hpp"

#include <e33/ue/journal.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <vector>

using namespace e33;
using e33::tests::SyntheticUe;

TEST_CASE("access::is_a journals the class it matched by name", "[game][access]")
{
	SyntheticUe synthetic;
	ue::names::init(synthetic.pool());
	ue::objects::init(synthetic.array());
	ue::UObject* package = synthetic.package(L"/Game/Enemies/BP_Enemy");
	ue::UClass* base = synthetic.make_class(L"BP_EnemyBase_C", package);
	ue::UClass* enemy = synthetic.make_class(L"BP_Enemy_C", package, base);
	const ue::UObject* instance = synthetic.instance(enemy, L"BP_Enemy_C_0");

	ue::journal::clear();
	ue::journal::enable(true);
	CHECK(game::access::is_a(instance, L"BP_EnemyBase_C"));
	CHECK_FALSE(game::access::is_a(instance, L"BP_Boss_C"));
	const std::vector<ue::journal::Entry> expected{
		{ ue::journal::Kind::object, L"", L"/Game/Enemies/BP_Enemy.BP_EnemyBase_C" },
	};
	CHECK(ue::journal::take_new() == expected);
	ue::journal::enable(false);
	ue::journal::clear();
}

namespace
{

void put_int(ue::UObject* object, std::uint32_t offset, std::int32_t value)
{
	std::memcpy(reinterpret_cast<std::byte*>(object) + offset, &value, sizeof(value));
}

} // namespace

TEST_CASE("Reflected reads a property by its name on each class's own offset", "[game][access]")
{
	SyntheticUe synthetic;
	ue::names::init(synthetic.pool());
	ue::objects::init(synthetic.array());
	ue::UObject* package = synthetic.package(L"/Game/Enemies/BP_Enemy");
	ue::UClass* first = synthetic.make_class(L"BP_First_C", package);
	ue::UClass* second = synthetic.make_class(L"BP_Second_C", package);
	synthetic.add_property(first, L"CurrentAiStateIndex", L"IntProperty", 0x100, 4);
	synthetic.add_property(second, L"CurrentAiStateIndex", L"IntProperty", 0x140, 4);
	synthetic.add_property(second, L"CurrentAiStateIndexOld", L"IntProperty", 0x180, 4);
	ue::UObject* a = synthetic.instance(first, L"BP_First_C_0");
	ue::UObject* b = synthetic.instance(second, L"BP_Second_C_0");
	put_int(a, 0x100, 7);
	put_int(b, 0x140, 9);
	put_int(b, 0x180, 11);

	game::Reflected reflected;
	for (int pass = 0; pass < 2; ++pass)
	{
		CHECK(reflected.read<std::int32_t>(a, L"CurrentAiStateIndex") == 7);
		CHECK(reflected.read<std::int32_t>(b, L"CurrentAiStateIndex") == 9);
		CHECK(reflected.read<std::int32_t>(b, L"CurrentAiStateIndexOld") == 11);
		CHECK_FALSE(reflected.read<std::int32_t>(a, L"CurrentAiStateIndexOld"));
	}
	put_int(b, 0x140, 10);
	CHECK(reflected.read<std::int32_t>(b, L"CurrentAiStateIndex") == 10);
}

// A cached property read by name, as the adapters make a dozen of them per world enemy and avatar each tick: run by
// hand in Debug and Release (e33_game_tests "[perf]"), it prints the figures.
TEST_CASE("A cached reflected read's cost", "[.][perf]")
{
	SyntheticUe synthetic;
	ue::names::init(synthetic.pool());
	ue::objects::init(synthetic.array());
	ue::UObject* package = synthetic.package(L"/Game/Enemies/BP_Enemy");
	ue::UClass* klass = synthetic.make_class(L"BP_jRPG_Enemy_World_Base_C", package);
	constexpr std::array<std::wstring_view, 6> names{ L"CurrentAiState", L"CurrentIdleState", L"IsStunned",
		L"CharacterMovement", L"BP_RoamingAiComponent", L"CurrentIndex" };
	for (std::size_t i = 0; i < names.size(); ++i)
	{
		synthetic.add_property(klass, names[i], L"IntProperty", static_cast<std::uint32_t>(0x100 + 4 * i), 4);
	}
	ue::UObject* enemy = synthetic.instance(klass, L"BP_jRPG_Enemy_World_Base_C_0");
	game::Reflected reflected;

	constexpr int rounds = 50'000;
	std::int64_t sum = 0;
	const auto start = std::chrono::steady_clock::now();
	for (int round = 0; round < rounds; ++round)
	{
		for (const std::wstring_view name : names)
		{
			sum += reflected.read<std::int32_t>(enemy, name).value_or(0);
		}
	}
	const auto time = std::chrono::steady_clock::now() - start;
	std::printf("reflected: %.0f ns a cached read (%lld)\n",
		static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(time).count())
			/ (rounds * static_cast<double>(names.size())),
		static_cast<long long>(sum));
}
