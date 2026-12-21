#include <e33/ue/runtime.hpp>

#include <e33/ue/addresses.hpp>
#include <e33/ue/call.hpp>
#include <e33/ue/fname.hpp>
#include <e33/ue/hooks.hpp>
#include <e33/ue/layout.hpp>
#include <e33/ue/memory.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>

#include <e33/core/hook.hpp>
#include <e33/core/log.hpp>
#include <e33/core/perf.hpp>
#include <e33/core/text.hpp>

#include "mem.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <format>
#include <optional>
#include <string>

namespace e33::ue::runtime
{

namespace
{

using TickFn = void(__fastcall*)(void* self);

std::atomic<State> g_state = State::waiting;
std::atomic<unsigned long> g_game_thread_id = 0;
core::hook::Hook g_tick;
std::atomic<bool> g_started = false;

// Reads the class name of an object: the name of its class's class is "Class" for every UClass.
std::wstring class_name_of(const UObject* object)
{
	return names::to_string(objects::name_of(object));
}

// Checks the field offsets against live objects before anything relies on them. Returns the first failing
// invariant, or nullopt when all pass.
std::optional<std::string> self_check()
{
	if (!names::is_ready() || !objects::is_ready() || objects::num() <= 0)
	{
		return "the name pool or object array is not ready";
	}

	const UObject* core_package = objects::find_object(L"/Script/CoreUObject");
	if (core_package == nullptr)
	{
		return "the /Script/CoreUObject package was not found";
	}

	const UClass* object_class = reflection::find_class(L"/Script/CoreUObject.Object");
	if (object_class == nullptr || class_name_of(reinterpret_cast<const UObject*>(object_class)) != L"Object")
	{
		return "the Object class was not found by path";
	}

	const UClass* class_class = reflection::find_class(L"/Script/CoreUObject.Class");
	if (class_class == nullptr)
	{
		return "the Class class was not found by path";
	}
	// The class of the Class object is itself named "Class"
	if (class_name_of(
			reinterpret_cast<const UObject*>(objects::class_of(reinterpret_cast<const UObject*>(class_class))))
		!= L"Class")
	{
		return "the class of UClass is not named Class";
	}

	// The class chain of Object ends at Object itself (its SuperStruct is null)
	if (objects::super_struct(reinterpret_cast<const UStruct*>(object_class)) != nullptr)
	{
		return "the Object class has a super struct";
	}

	// Object::ExecuteUbergraph has an int parameter EntryPoint at offset 0: checks the property layout
	const UObject* ubergraph = reflection::find_function(object_class, L"ExecuteUbergraph");
	if (ubergraph == nullptr)
	{
		return "Object::ExecuteUbergraph was not found";
	}
	const reflection::Property entry
		= reflection::find_property(reinterpret_cast<const UStruct*>(ubergraph), L"EntryPoint");
	if (!entry || entry.class_name != L"IntProperty" || entry.offset != 0)
	{
		return "the EntryPoint parameter does not have the expected layout";
	}
	// A native function has no bytecode: its Script array is empty
	if (mem::ptr(ubergraph, layout::ustruct::script) != nullptr
		|| mem::read<std::int32_t>(ubergraph, layout::ustruct::script + 8) != 0)
	{
		return "a native function's Script array is not empty";
	}

	return std::nullopt;
}

void start_layer()
{
	g_game_thread_id.store(GetCurrentThreadId(), std::memory_order_release);

	if (const std::optional<std::string> failure = self_check())
	{
		g_state.store(State::disabled, std::memory_order_release);
		core::log::error("ue: self-check failed, the UE layer is disabled: {}", *failure);
		if (GetEnvironmentVariableW(L"E33_SUPPRESS_UI", nullptr, 0) == 0)
		{
			const std::wstring text
				= core::text::to_wide("E33AyoOnline could not read the game's objects (" + *failure
									  + ").\n\nThe mod is loaded but inactive; the game will run normally.");
			MessageBoxW(nullptr, text.c_str(), L"E33AyoOnline", MB_OK | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND);
		}
		return;
	}

	g_state.store(State::ready, std::memory_order_release);
	core::log::info("ue: layer ready, {} objects", objects::num());
}

core::TaskQueue& queue()
{
	static core::TaskQueue* const instance = new core::TaskQueue;
	return *instance;
}

// Touched only on the game thread. A deque: a callback that adds another must not move the running one.
std::deque<std::function<void()>>& tick_callbacks()
{
	static auto* const instance = new std::deque<std::function<void()>>;
	return *instance;
}

template<typename F> void run_guarded(F&& task, std::string_view what)
{
	try
	{
		task();
	}
	catch (const std::exception& exception)
	{
		core::log::error("{} threw: {}", what, exception.what());
	}
	catch (...)
	{
		core::log::error("{} threw an unknown exception", what);
	}
}

// Ends the game thread's frame: this tick's work, then the hooks the engine's tick fired. A slow one is logged.
void end_game_frame()
{
	static std::optional<core::perf::Clock::time_point> last;
	static core::log::Written logged;
	const core::perf::Clock::time_point now = core::perf::Clock::now();
	if (!last || now - *last < core::perf::slow_frame)
	{
		core::perf::end_frame(core::perf::Thread::game, now);
		hooks::detail::end_frame(nullptr);
	}
	else
	{
		detail::SlowFrame frame;
		frame.time = now - *last;
		frame.mod = core::perf::end_frame(core::perf::Thread::game, now, &frame.sections);
		hooks::detail::end_frame(&frame.hooks);
		const core::log::Written written = core::log::written_here();
		frame.log_lines = written.lines - logged.lines;
		frame.log_time = written.time - logged.time;
		core::log::info("{}", detail::slow_frame_text(frame));
	}
	last = now;
	// After the slow frame's own line, which is not the next frame's
	logged = core::log::written_here();
}

void __fastcall tick_detour(void* self)
{
	if (!g_started.exchange(true))
	{
		start_layer();
	}

	if (g_state.load(std::memory_order_acquire) == State::ready)
	{
		end_game_frame();
		static core::perf::Section& ticks
			= core::perf::section("ticks", core::perf::Kind::total, core::perf::Thread::game);
		const core::perf::Span span(ticks);
		hooks::detail::resolve_pending();
		queue().drain(
			[](core::TaskQueue::Task& task)
			{
				run_guarded(task, "game-thread task");
			});
		// A callback may add another one: index, not iterate
		for (std::size_t i = 0; i < tick_callbacks().size(); ++i)
		{
			run_guarded(tick_callbacks()[i], "tick callback");
		}
	}

	g_tick.original<TickFn>()(self);
}

} // namespace

std::expected<void, std::string> install(const core::sig::Report& report, const core::pe::Image& image)
{
	const auto addresses = Addresses::resolve(report, image);
	if (!addresses)
	{
		return std::unexpected(addresses.error());
	}

	names::init(addresses->name_pool);
	memory::init(addresses->fmemory_malloc, addresses->fmemory_free);
	objects::init(addresses->object_array);
	call::init(addresses->process_event);

	if (const auto dispatcher = hooks::detail::install_dispatcher(addresses->process_local_script_function);
		!dispatcher)
	{
		return std::unexpected(dispatcher.error());
	}

	auto installed = core::hook::install(
		"ue.engine_loop_tick", addresses->engine_loop_tick, reinterpret_cast<void*>(&tick_detour));
	if (!installed)
	{
		return std::unexpected(std::move(installed.error()));
	}
	g_tick = *installed;
	return {};
}

void uninstall() noexcept
{
	g_state.store(State::disabled, std::memory_order_release);
}

State state() noexcept
{
	return g_state.load(std::memory_order_acquire);
}

bool is_game_thread() noexcept
{
	const unsigned long id = g_game_thread_id.load(std::memory_order_acquire);
	return id != 0 && GetCurrentThreadId() == id;
}

void post_to_game_thread(core::TaskQueue::Task task)
{
	queue().post(std::move(task));
}

void add_tick(std::function<void()> callback)
{
	tick_callbacks().push_back(std::move(callback));
}

void detail::set_game_thread(bool here) noexcept
{
	g_game_thread_id.store(here ? GetCurrentThreadId() : 0, std::memory_order_release);
}

void detail::set_ready(bool ready) noexcept
{
	g_state.store(ready ? State::ready : State::waiting, std::memory_order_release);
}

std::string detail::slow_frame_text(const SlowFrame& frame)
{
	const auto ms = [](std::chrono::nanoseconds time)
	{
		return std::chrono::duration<double, std::milli>(time).count();
	};
	constexpr std::size_t shown_sections = 5;
	std::string sections;
	for (std::size_t i = 0; i < std::min(frame.sections.size(), shown_sections); ++i)
	{
		sections += std::format("{}{} {:.1f}", i == 0 ? "" : ", ", frame.sections[i].name, ms(frame.sections[i].time));
	}
	std::string text
		= std::format("perf: a slow frame of {:.1f} ms: the mod's sections {:.1f} ms{}; {} Blueprint calls, "
					  "{} of them a function's first",
			ms(frame.time), ms(frame.mod), sections.empty() ? "" : " (" + sections + ")", frame.hooks.script_calls,
			frame.hooks.decisions);
	for (std::size_t i = 0; i < frame.hooks.hooks.size(); ++i)
	{
		const hooks::FrameHook& hook = frame.hooks.hooks[i];
		text += std::format("{}{} {:.1f} ms in {} calls", i == 0 ? "; the longest hooks: " : ", ",
			core::text::to_utf8(hook.path), ms(hook.time), hook.calls);
	}
	text += std::format("; the log {} lines in {:.1f} ms", frame.log_lines, ms(frame.log_time));
	return text;
}

} // namespace e33::ue::runtime
