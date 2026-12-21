#pragma once

#include <e33/ue/hooks.hpp>

#include <e33/core/pe.hpp>
#include <e33/core/perf.hpp>
#include <e33/core/sig.hpp>
#include <e33/core/task_queue.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <string>
#include <vector>

namespace e33::ue
{

struct Addresses;

namespace runtime
{

enum class State
{
	waiting, // installed, but the first tick has not run yet
	ready, // the self-check passed; the layer works
	disabled, // the self-check failed; the layer passes everything through and does nothing
};

// Called from E33Init (game thread not yet running): resolves addresses, points names/objects/call at them, and
// installs the tick and VM hooks. The layer starts working on the first tick.
[[nodiscard]] std::expected<void, std::string> install(const core::sig::Report& report, const core::pe::Image& image);
void uninstall() noexcept;

[[nodiscard]] State state() noexcept;

// True on the game thread. False before the first tick (the id is learned then).
[[nodiscard]] bool is_game_thread() noexcept;

// Runs `task` on the game thread at the next tick. Safe from any thread.
void post_to_game_thread(core::TaskQueue::Task task);

// Calls `callback` on every game-thread tick from now on, after the queued tasks. Game thread only.
void add_tick(std::function<void()> callback);

namespace detail
{
// Makes the calling thread the game thread, or no thread one, for tests that drive the layer without the engine
void set_game_thread(bool here) noexcept;
// Puts the layer in `ready`, or back in `waiting`, for tests that drive the native hooks' thunks without the engine
void set_ready(bool ready) noexcept;

// A game-thread frame of core::perf::slow_frame or longer, from one engine loop tick to the next, with what the mod
// did in it
struct SlowFrame
{
	std::chrono::nanoseconds time{};
	std::chrono::nanoseconds mod{}; // the mod's measured sections' total
	std::vector<core::perf::FrameSection> sections; // the longest first
	hooks::Frame hooks;
	std::uint64_t log_lines = 0; // the game thread's
	std::chrono::nanoseconds log_time{};
};
[[nodiscard]] std::string slow_frame_text(const SlowFrame& frame);
} // namespace detail

} // namespace runtime

} // namespace e33::ue
