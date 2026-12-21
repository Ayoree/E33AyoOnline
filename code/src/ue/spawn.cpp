#include <e33/ue/spawn.hpp>

#include <e33/ue/frame.hpp>
#include <e33/ue/reflection.hpp>

#include <array>
#include <cmath>
#include <cstring>
#include <numbers>

namespace e33::ue::spawn
{

namespace
{

constexpr std::wstring_view gameplay_statics = L"/Script/Engine.GameplayStatics";

// ESpawnActorCollisionHandlingMethod and ESpawnActorScaleMethod, as the companion manager spawns
constexpr std::uint8_t adjust_but_always_spawn = 2;
constexpr std::uint8_t select_default_at_runtime = 2;
// EAttachmentRule
constexpr std::uint8_t snap_to_target = 2;

// FTransform with doubles: rotation (a quaternion), translation, scale, each 32 bytes.
std::array<std::byte, 0x60> transform_bytes(const Placement& placement)
{
	const double half = placement.yaw * std::numbers::pi / 360.0;
	const std::array<double, 12> values{ 0, 0, std::sin(half), std::cos(half), placement.x, placement.y, placement.z, 0,
		1, 1, 1, 0 };
	std::array<std::byte, 0x60> bytes{};
	std::memcpy(bytes.data(), values.data(), sizeof(values));
	return bytes;
}

std::expected<Frame, std::string> statics(std::wstring_view function)
{
	return Frame::resolve(reflection::find_class(gameplay_statics), function);
}

std::expected<UObject*, std::string> spawned(Frame& frame)
{
	if (const auto called = frame.invoke_static(); !called)
	{
		return std::unexpected(called.error());
	}
	UObject* actor = frame.get<UObject*>(L"ReturnValue").value_or(nullptr);
	if (actor == nullptr)
	{
		return std::unexpected("nothing was spawned");
	}
	return actor;
}

} // namespace

std::expected<UObject*, std::string> begin(UObject* world_context, UObject* actor_class, const Placement& placement)
{
	auto frame = statics(L"BeginDeferredActorSpawnFromClass");
	if (!frame)
	{
		return std::unexpected(frame.error());
	}
	const auto transform = transform_bytes(placement);
	frame->set<UObject*>(L"WorldContextObject", world_context)
		.set<UObject*>(L"ActorClass", actor_class)
		.set_struct(L"SpawnTransform", L"Transform", transform)
		.set_raw(L"CollisionHandlingOverride", std::as_bytes(std::span(&adjust_but_always_spawn, 1)))
		.set<UObject*>(L"Owner", nullptr)
		.set_raw(L"TransformScaleMethod", std::as_bytes(std::span(&select_default_at_runtime, 1)));
	return spawned(*frame);
}

std::expected<UObject*, std::string> finish(UObject* actor, const Placement& placement)
{
	auto frame = statics(L"FinishSpawningActor");
	if (!frame)
	{
		return std::unexpected(frame.error());
	}
	const auto transform = transform_bytes(placement);
	frame->set<UObject*>(L"Actor", actor)
		.set_struct(L"SpawnTransform", L"Transform", transform)
		.set_raw(L"TransformScaleMethod", std::as_bytes(std::span(&select_default_at_runtime, 1)));
	return spawned(*frame);
}

std::expected<UObject*, std::string> object(UObject* object_class, UObject* outer)
{
	auto frame = statics(L"SpawnObject");
	if (!frame)
	{
		return std::unexpected(frame.error());
	}
	frame->set<UObject*>(L"ObjectClass", object_class).set<UObject*>(L"Outer", outer);
	return spawned(*frame);
}

std::expected<void, std::string> attach(UObject* actor, UObject* component, FName socket)
{
	auto frame = Frame::resolve(objects::class_of(actor), L"K2_AttachToComponent");
	if (!frame)
	{
		return std::unexpected(frame.error());
	}
	const std::span rule = std::as_bytes(std::span(&snap_to_target, 1));
	frame->set<UObject*>(L"Parent", component)
		.set<FName>(L"SocketName", socket)
		.set_raw(L"LocationRule", rule)
		.set_raw(L"RotationRule", rule)
		.set_raw(L"ScaleRule", rule)
		.set<bool>(L"bWeldSimulatedBodies", true);
	return frame->invoke(actor);
}

void destroy(UObject* actor)
{
	if (actor == nullptr || objects::is_garbage(actor))
	{
		return;
	}
	if (auto frame = Frame::resolve(objects::class_of(actor), L"K2_DestroyActor"))
	{
		(void)frame->invoke(actor);
	}
}

} // namespace e33::ue::spawn
