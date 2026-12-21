#include <e33/ue/levels.hpp>

#include <e33/ue/layout.hpp>
#include <e33/ue/memory.hpp>
#include <e33/ue/reflection.hpp>
#include <e33/ue/runtime.hpp>

#include "mem.hpp"

#include <e33/core/hook.hpp>
#include <e33/core/log.hpp>

#include <atomic>
#include <exception>

namespace e33::ue::levels
{

namespace
{

// Both forward rax: the callers' use of a return value is not known
using AddFn = std::uint64_t(__fastcall*)(void* world, UObject* level, const void* transform, std::uint64_t time_limit,
	std::uint64_t transaction, void* owner);
using RemoveFn = std::uint64_t(__fastcall*)(
	void* world, UObject* level, std::uint64_t incremental, std::uint64_t transaction, void* owner);

constexpr std::int32_t max_actors = 1 << 20;

core::hook::Hook g_add;
core::hook::Hook g_remove;
std::atomic<bool> g_ready = false;
Listener g_listener; // game thread

void notify(const std::function<void(UObject*)>& callback, UObject* level) noexcept
{
	if (!callback)
	{
		return;
	}
	try
	{
		callback(level);
	}
	catch (const std::exception& exception)
	{
		core::log::error("levels: a listener threw: {}", exception.what());
	}
	catch (...)
	{
		core::log::error("levels: a listener threw");
	}
}

bool watching() noexcept
{
	return runtime::state() == runtime::State::ready && runtime::is_game_thread();
}

std::uint64_t __fastcall add_detour(void* world, UObject* level, const void* transform, std::uint64_t time_limit,
	std::uint64_t transaction, void* owner)
{
	const bool watch = watching();
	const bool was_visible = watch && is_visible(level);
	const std::uint64_t result = g_add.original<AddFn>()(world, level, transform, time_limit, transaction, owner);
	if (watch && !was_visible && is_visible(level))
	{
		notify(g_listener.shown, level);
	}
	return result;
}

std::uint64_t __fastcall remove_detour(
	void* world, UObject* level, std::uint64_t incremental, std::uint64_t transaction, void* owner)
{
	const bool watch = watching();
	const bool was_visible = watch && is_visible(level);
	const std::uint64_t result = g_remove.original<RemoveFn>()(world, level, incremental, transaction, owner);
	if (watch && was_visible && !is_visible(level))
	{
		notify(g_listener.hidden, level);
	}
	return result;
}

} // namespace

std::expected<void, std::string> install(const core::sig::Report& report, const core::pe::Image& image)
{
	const auto get = [&](const core::sig::Signature& signature) -> void*
	{
		const auto rva = report.rva(signature);
		return rva ? image.address(*rva) : nullptr;
	};
	void* const add_address = get(add_to_world);
	void* const remove_address = get(remove_from_world);
	if (add_address == nullptr)
	{
		return std::unexpected(std::string("not found: ") + std::string(add_to_world.name));
	}
	if (remove_address == nullptr)
	{
		return std::unexpected(std::string("not found: ") + std::string(remove_from_world.name));
	}
	auto add = core::hook::install(add_to_world.name, add_address, reinterpret_cast<void*>(&add_detour));
	if (!add)
	{
		return std::unexpected(add.error());
	}
	g_add = *add;
	auto remove = core::hook::install(remove_from_world.name, remove_address, reinterpret_cast<void*>(&remove_detour));
	if (!remove)
	{
		return std::unexpected(remove.error());
	}
	g_remove = *remove;
	g_ready.store(true, std::memory_order_release);
	return {};
}

bool is_ready() noexcept
{
	return g_ready.load(std::memory_order_acquire);
}

void set_listener(Listener listener)
{
	g_listener = std::move(listener);
}

std::span<UObject* const> actors(const UObject* level) noexcept
{
	if (level == nullptr)
	{
		return {};
	}
	const auto header = mem::read<ArrayHeader>(level, layout::ulevel::actors);
	if (header.data == nullptr || header.num <= 0 || header.num > header.max || header.num > max_actors)
	{
		return {};
	}
	return { static_cast<UObject* const*>(header.data), static_cast<std::size_t>(header.num) };
}

bool is_visible(const UObject* level)
{
	if (level == nullptr)
	{
		return false;
	}
	// ULevel is final: one class, one property
	static const reflection::Property property
		= reflection::find_property(reinterpret_cast<const UStruct*>(objects::class_of(level)), L"bIsVisible");
	if (!property || property.class_name != L"BoolProperty")
	{
		return false;
	}
	return (mem::read<std::uint8_t>(level, property.offset) & property.bool_mask) != 0;
}

} // namespace e33::ue::levels
