#pragma once

#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace e33::ue
{

// What a hook sees and can change for one call of a hooked function.
//
// Parameters live in the call frame and the return value in a separate buffer; param<T>/result<T> check the type
// against reflection and return a pointer the hook may read and write, or nullptr on a mismatch. An out parameter of
// a Blueprint function lives in its caller: its pointer is the caller's variable, found through the frame's out
// parameters. For a native function called from the Blueprint VM the parameters are not materialized
// (params_available() is false); Blueprint functions and native functions called through ProcessEvent always have
// them.
class Call
{
public:
	[[nodiscard]] UObject* object() const noexcept
	{
		return m_object;
	}
	[[nodiscard]] UObject* function() const noexcept
	{
		return m_function;
	}
	[[nodiscard]] bool params_available() const noexcept
	{
		return m_locals != nullptr;
	}

	// A native function called from the Blueprint VM: the calling Blueprint function, its object, and the call's
	// offset in the caller's bytecode. Nullopt for any other call.
	struct Caller
	{
		UObject* function = nullptr;
		UObject* object = nullptr;
		std::uint32_t offset = 0;
	};
	[[nodiscard]] std::optional<Caller> caller() const noexcept
	{
		return m_caller;
	}

	template<typename T> [[nodiscard]] T* param(std::wstring_view name) const
	{
		if (m_locals == nullptr)
		{
			return nullptr;
		}
		const reflection::Property property
			= reflection::find_property(reinterpret_cast<const UStruct*>(m_function), name);
		if (!property || (property.flags & layout_cpf_parm()) == 0
			|| !reflection::type_matches(property, type_spec<T>()))
		{
			return nullptr;
		}
		return static_cast<T*>(address(property));
	}

	template<typename T> [[nodiscard]] T* result() const
	{
		if (m_result == nullptr)
		{
			return nullptr;
		}
		const auto parameters = reflection::function_parameters(m_function);
		for (const reflection::Parameter& parameter : parameters)
		{
			if (parameter.is_return && reflection::type_matches(parameter.property, type_spec<T>()))
			{
				return reinterpret_cast<T*>(m_result);
			}
		}
		return nullptr;
	}

	// The bytes of any parameter by name, for types param<T> does not cover (structs, strings); nullptr if there is
	// no such parameter or the parameters are not available.
	[[nodiscard]] void* param_address(std::wstring_view name) const
	{
		if (m_locals == nullptr)
		{
			return nullptr;
		}
		const reflection::Property property
			= reflection::find_property(reinterpret_cast<const UStruct*>(m_function), name);
		if (!property || (property.flags & layout_cpf_parm()) == 0)
		{
			return nullptr;
		}
		return address(property);
	}

	// The parameters as text for a log line, "Name=value, ...": the inputs, or the outputs and the return value.
	[[nodiscard]] std::string describe(bool outputs) const;

	// Pre hooks only: the original is not called. The hook fills the result and out parameters itself. Post hooks
	// still run. Ignored for a native function called from the VM.
	void skip() noexcept
	{
		m_skip = true;
	}
	[[nodiscard]] bool skipped() const noexcept
	{
		return m_skip;
	}

private:
	friend class HookDispatch;
	UObject* m_object = nullptr;
	UObject* m_function = nullptr;
	void* m_locals = nullptr;
	void* m_out_parms = nullptr; // FOutParmRec*
	void* m_result = nullptr;
	std::optional<Caller> m_caller;
	bool m_skip = false;

	// Defined in hooks.cpp to keep layout.hpp out of this public header.
	[[nodiscard]] static std::uint64_t layout_cpf_parm() noexcept;
	// The parameter's value: an out parameter's in the caller when the frame lists it, else in the locals.
	[[nodiscard]] void* address(const reflection::Property& property) const noexcept;
};

using Pre = std::move_only_function<void(Call&)>;
using Post = std::move_only_function<void(Call&)>;

struct Options
{
	// Called on another thread, the function runs without the hook.
	bool game_thread_only = true;
	// The path names a class ("/Script/LevelSequence.LevelSequenceDirector"): the hook applies to every Blueprint
	// function of that class and of its subclasses.
	bool whole_class = false;
	// With whole_class, only to the functions whose names end with one of these or start with one of the prefixes
	// (without case).
	std::vector<std::wstring> name_suffixes;
	std::vector<std::wstring> name_prefixes;
};

// RAII handle: destroying it removes the hook. Must be destroyed on the game thread.
class Handle
{
public:
	Handle() = default;
	explicit Handle(std::uint64_t id) noexcept : m_id(id)
	{}
	Handle(Handle&& other) noexcept : m_id(std::exchange(other.m_id, 0))
	{}
	Handle& operator=(Handle&& other) noexcept
	{
		if (this != &other)
		{
			reset();
			m_id = std::exchange(other.m_id, 0);
		}
		return *this;
	}
	~Handle()
	{
		reset();
	}

	Handle(const Handle&) = delete;
	Handle& operator=(const Handle&) = delete;

	void reset() noexcept;

private:
	std::uint64_t m_id = 0;
};

namespace hooks
{

// Registers a hook on the function at `function_path` (for example "/Game/UI/WBP_PauseMenu.WBP_PauseMenu_C:Construct").
// Either callback may be empty. A Blueprint function ("/Game/...") may not be loaded yet: its hook applies whenever
// it runs. A native one ("/Script/...") is looked up on the next tick; if it is not there, that is logged and the hook
// never applies. Game thread only.
[[nodiscard]] std::expected<Handle, std::string> add(
	std::wstring_view function_path, Pre pre, Post post, Options options = {});

// Removes every hook, in reverse order. For the startup failure path only; not safe once the game runs.
void remove_all() noexcept;

// A snapshot of the registered hooks with their per-call counters, for the dev stats window. Any thread.
struct Stat
{
	std::wstring path;
	std::uint64_t pre;
	std::uint64_t post;
	std::uint64_t skipped;
	std::chrono::nanoseconds time; // the callbacks', nested hooks' callbacks included
	std::uint64_t id; // one per add(), never reused: two hooks of one function have their own
};
[[nodiscard]] std::vector<Stat> stats();

// The registered hooks as the build check resolves them: each path as it was given, and whether it names a whole
// class. Any thread.
struct Registered
{
	std::wstring path;
	bool whole_class = false;
};
[[nodiscard]] std::vector<Registered> registered();

// The dispatcher on the game thread in one frame, for a slow frame's line in the log
struct FrameHook
{
	std::wstring path;
	std::uint32_t calls = 0; // its callbacks' runs
	std::chrono::nanoseconds time{}; // theirs, nested hooks' callbacks included
	friend bool operator==(const FrameHook&, const FrameHook&) = default;
};
struct Frame
{
	std::uint64_t script_calls = 0; // the Blueprint calls it saw
	std::uint64_t decisions = 0; // of them, a function's first, which decides its hooks
	std::vector<FrameHook> hooks; // those whose callbacks took longest, at most three, the longest first
};

namespace detail
{
// Installs the inline hook on ProcessLocalScriptFunction. Called once by the runtime at startup.
[[nodiscard]] std::expected<void, std::string> install_dispatcher(void* process_local_script_function);
// Resolves hooks whose function has since loaded: swaps Func for native functions. Called each tick.
void resolve_pending();
// Whether a Blueprint hook registered with `path` and these options applies to `function`.
[[nodiscard]] bool applies(std::wstring_view path, const Options& options, const UObject* function);
// How many registered hooks the dispatcher runs for this Blueprint function, as it decides on a call.
[[nodiscard]] std::size_t script_hooks(const UObject* function);
// Tests: `callback` runs once each decision is made, before the dispatcher keeps it; null for none
void on_decided(void (*callback)()) noexcept;
// The dispatcher's work on a call of the Blueprint function in `frame` (an FFrame) once the layer is ready, with
// `original` in place of the VM's.
void dispatch_script(void* context, void* frame, void* result, const std::function<void()>& original);
// Ends the game thread's frame of the dispatcher's figures, giving them in `out` when it is not null. On the game
// thread, by the runtime's tick.
void end_frame(Frame* out);
} // namespace detail

} // namespace hooks

} // namespace e33::ue
