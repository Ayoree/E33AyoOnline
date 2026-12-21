#include <e33/ue/hooks.hpp>

#include <e33/ue/layout.hpp>
#include <e33/ue/runtime.hpp>

#include <e33/core/hook.hpp>
#include <e33/core/log.hpp>
#include <e33/core/perf.hpp>
#include <e33/core/text.hpp>

#include "decision_table.hpp"
#include "mem.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cwctype>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <ranges>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace e33::ue
{

void* Call::address(const reflection::Property& property) const noexcept
{
	if ((property.flags & layout::cpf_out_parm) != 0)
	{
		for (void* out = m_out_parms; out != nullptr; out = mem::ptr(out, layout::out_parm::next_out_parm))
		{
			if (mem::ptr(out, layout::out_parm::property) == property.field)
			{
				return mem::ptr(out, layout::out_parm::prop_addr);
			}
		}
	}
	return static_cast<std::byte*>(m_locals) + property.offset;
}

std::uint64_t Call::layout_cpf_parm() noexcept
{
	return layout::cpf_parm;
}

std::string Call::describe(bool outputs) const
{
	if (m_locals == nullptr)
	{
		return outputs ? std::string() : std::string("parameters not available");
	}
	std::string text;
	for (const reflection::Parameter& parameter : reflection::function_parameters(m_function))
	{
		if ((parameter.is_out || parameter.is_return) != outputs)
		{
			continue;
		}
		text += (text.empty() ? "" : ", ") + core::text::to_utf8(parameter.property.name) + "="
				+ reflection::value_text(parameter.property, address(parameter.property));
	}
	return text;
}

namespace
{

// A function the game runs: context (this), FFrame*, and the result buffer for the return value.
using ScriptFn = void(__fastcall*)(void* context, void* frame, void* result);

struct Record
{
	std::uint64_t id = 0;
	std::wstring path; // normalized: lower case, ':' replaced with '.'
	std::wstring given;
	Pre pre;
	Post post;
	bool enabled = true;
	bool native = false;
	bool whole_class = false;
	bool game_thread_only = true;
	std::vector<std::wstring> suffixes; // normalized
	std::vector<std::wstring> prefixes; // normalized
	void* node = nullptr; // resolved UFunction*, once known
	// Nothing left to look up: a Blueprint function (matched by path when it runs), or a native one found or missing
	bool settled = false;
	std::atomic<std::uint64_t> pre_count{ 0 };
	std::atomic<std::uint64_t> post_count{ 0 };
	std::atomic<std::uint64_t> skipped_count{ 0 };
	std::atomic<std::int64_t> callback_ns{ 0 };
	// The game thread's: the frame its entry in g_frame_hooks is of, and the entry's index
	std::uint64_t frame_number = 0;
	std::size_t frame_index = 0;
};

std::mutex g_mutex;
std::vector<std::unique_ptr<Record>> g_records;
std::uint64_t g_next_id = 1;
// A record waits for its native function to be looked up, so the tick's resolve_pending() walks the records
std::atomic<bool> g_unsettled{ false };

// The hooks a function runs, in the order they were added. Shared by its decision and the calls in flight, so a call
// copies no list.
struct Hooked
{
	std::vector<Record*> records;
	bool any_thread = false; // one of them runs off the game thread too
};
using HookedPtr = std::shared_ptr<const Hooked>;

HookedPtr make_hooked(std::vector<Record*> records)
{
	if (records.empty())
	{
		return nullptr;
	}
	const bool any_thread = std::ranges::any_of(records,
		[](const Record* record)
		{
			return !record->game_thread_only;
		});
	return std::make_shared<const Hooked>(Hooked{ std::move(records), any_thread });
}

bool runs_here(const Record* record, bool game_thread) noexcept
{
	return game_thread || !record->game_thread_only;
}

// The names that make a function's path: its own, its class's, its package's. A function that takes the address of
// a collected one has other names, unless it is the same function loaded again.
struct PathNames
{
	FName function;
	FName owner;
	FName package;
	friend bool operator==(const PathNames&, const PathNames&) = default;
};

PathNames path_names(const UObject* function) noexcept
{
	const UObject* owner = objects::outer_of(function);
	const UObject* package = owner != nullptr ? objects::outer_of(owner) : nullptr;
	return { objects::name_of(function), owner != nullptr ? objects::name_of(owner) : FName{},
		package != nullptr ? objects::name_of(package) : FName{} };
}

struct Decision
{
	PathNames names;
	HookedPtr hooked; // null for none
};

// Blueprint dispatch: UFunction* -> the hooks that apply, decided once per function.
DecisionTable<Decision> g_script_cache;
std::atomic<void (*)()> g_on_decided{ nullptr }; // hooks::detail::on_decided

// The text after a normalized path's last '.': a function's name
std::wstring_view last_name(std::wstring_view path) noexcept
{
	const std::size_t dot = path.rfind(L'.');
	return dot == std::wstring_view::npos ? path : path.substr(dot + 1);
}

// The Blueprint hooks by what they match, rebuilt whenever one is added or removed: a function's (by its name, the
// last part of its path), or a whole class's (by the class's path). Under g_mutex.
struct Index
{
	std::unordered_map<std::wstring, std::vector<Record*>> functions;
	std::unordered_map<std::wstring, std::vector<Record*>> classes;
};
Index g_index;

// A class's whole-class hooks with its super classes', each class's path built once (UClass* -> its decision). Under
// g_mutex, cleared with the index.
struct ClassDecision
{
	PathNames names;
	std::vector<Record*> records;
};
std::unordered_map<const void*, ClassDecision> g_class_cache;

void reindex()
{
	g_index = {};
	for (const std::unique_ptr<Record>& record : g_records)
	{
		if (record->whole_class)
		{
			g_index.classes[record->path].push_back(record.get());
		}
		else
		{
			g_index.functions[std::wstring(last_name(record->path))].push_back(record.get());
		}
	}
	g_class_cache.clear();
}

// Native dispatch. A hooked native function's Func is the thunk of a slot of its own, which knows its function:
// the VM's EX_CallMath jumps to Func without setting FFrame::CurrentNativeFunction, so the frame cannot tell.
// A slot stays with its function once taken, so a call in flight on another thread always finds the original.
constexpr std::size_t native_slot_count = 64;
struct Native
{
	void* node = nullptr; // UFunction*; null for a free slot
	void* original = nullptr;
	std::vector<Record*> records; // under g_mutex
	HookedPtr hooked; // the records as the thunk reads them, under g_native_lock
};
std::array<Native, native_slot_count> g_native;
// Taken shared by every call of a hooked native, the engine's worker threads' too, and exclusive by a slot's change
std::shared_mutex g_native_lock;

core::hook::Hook g_plsf;

// Guards against a hook re-entering its own function on the same thread.
thread_local std::vector<void*> t_active;

// This thread's Blueprint calls through the dispatcher and its decisions, since it began
thread_local std::uint64_t t_script_calls = 0;
thread_local std::uint64_t t_decisions = 0;

// The game thread's figures of the frame so far: the hooks whose callbacks ran, by their records' ids
struct FrameEntry
{
	std::uint64_t id = 0;
	std::uint32_t calls = 0;
	std::chrono::nanoseconds time{};
};
std::vector<FrameEntry> g_frame_hooks;
std::uint64_t g_frame_number = 1;
std::uint64_t g_frame_script_calls = 0; // t_script_calls at the frame's start
std::uint64_t g_frame_decisions = 0;

bool is_active(void* node)
{
	// By index: this runs at every Blueprint call, and a Debug build's iterators take a process-wide lock
	for (std::size_t i = 0; i < t_active.size(); ++i)
	{
		if (t_active[i] == node)
		{
			return true;
		}
	}
	return false;
}

std::wstring normalize(std::wstring_view path)
{
	std::wstring result(path);
	for (wchar_t& c : result)
	{
		if (c == L':')
		{
			c = L'.';
		}
		else
		{
			c = static_cast<wchar_t>(std::towlower(c));
		}
	}
	return result;
}

core::perf::Section& hooks_section()
{
	static core::perf::Section& section
		= core::perf::section("hooks", core::perf::Kind::total, core::perf::Thread::game);
	return section;
}

core::perf::Section& decide_section()
{
	static core::perf::Section& section
		= core::perf::section("hooks.decide", core::perf::Kind::total, core::perf::Thread::game);
	return section;
}

void count_in_frame(Record* record, std::chrono::nanoseconds time)
{
	if (record->frame_number != g_frame_number)
	{
		record->frame_number = g_frame_number;
		record->frame_index = g_frame_hooks.size();
		g_frame_hooks.push_back({ .id = record->id });
	}
	FrameEntry& entry = g_frame_hooks[record->frame_index];
	++entry.calls;
	entry.time += time;
}

void run_callback(Call& call, std::move_only_function<void(Call&)>& callback, Record* record, bool game_thread)
{
	if (!callback)
	{
		return;
	}
	// The section is the game thread's: another thread's time goes into the record alone
	core::perf::Span span(game_thread ? &hooks_section() : nullptr);
	try
	{
		callback(call);
	}
	catch (const std::exception& exception)
	{
		record->enabled = false;
		g_script_cache.clear();
		core::log::error(
			"hook {}: disabled after an exception: {}", core::text::to_utf8(record->path), exception.what());
	}
	catch (...)
	{
		record->enabled = false;
		g_script_cache.clear();
		core::log::error("hook {}: disabled after an unknown exception", core::text::to_utf8(record->path));
	}
	const std::chrono::nanoseconds time = span.stop();
	record->callback_ns.fetch_add(time.count(), std::memory_order_relaxed);
	if (game_thread)
	{
		count_in_frame(record, time);
	}
}

} // namespace

// Builds the Call and drives the pre/original/post sequence. A friend of Call so it may set its fields.
class HookDispatch
{
public:
	static Call make(void* object, void* node, void* locals, void* out_parms, void* result)
	{
		Call call;
		call.m_object = static_cast<UObject*>(object);
		call.m_function = static_cast<UObject*>(node);
		call.m_locals = locals;
		call.m_out_parms = out_parms;
		call.m_result = result;
		return call;
	}

	static void set_caller(Call& call, const Call::Caller& caller)
	{
		call.m_caller = caller;
	}

	// Runs the records that run on this thread. By index, as is_active walks.
	template<typename Original>
	static void run(
		const Hooked& hooked, Call& call, void* node, Original&& original, bool allow_skip, bool game_thread)
	{
		const std::vector<Record*>& records = hooked.records;
		// Only the callbacks' own calls of the function skip its hooks: a call nested in the original runs them
		t_active.push_back(node);
		for (std::size_t i = 0; i < records.size(); ++i)
		{
			Record* record = records[i];
			if (record->enabled && record->pre && runs_here(record, game_thread))
			{
				record->pre_count.fetch_add(1, std::memory_order_relaxed);
				run_callback(call, record->pre, record, game_thread);
			}
		}
		t_active.pop_back();
		if (allow_skip && call.skipped())
		{
			for (std::size_t i = 0; i < records.size(); ++i)
			{
				if (runs_here(records[i], game_thread))
				{
					records[i]->skipped_count.fetch_add(1, std::memory_order_relaxed);
				}
			}
		}
		else
		{
			original();
		}
		t_active.push_back(node);
		for (std::size_t i = records.size(); i-- > 0;)
		{
			Record* record = records[i];
			if (record->enabled && record->post && runs_here(record, game_thread))
			{
				record->post_count.fetch_add(1, std::memory_order_relaxed);
				run_callback(call, record->post, record, game_thread);
			}
		}
		t_active.pop_back();
	}
};

namespace
{

// The function's class, or one of its super classes, is the one at `class_path` (normalized).
bool in_class(const UObject* function, std::wstring_view class_path)
{
	for (const auto* klass = reinterpret_cast<const UStruct*>(objects::outer_of(function)); klass != nullptr;
		klass = objects::super_struct(klass))
	{
		if (normalize(objects::path_of(reinterpret_cast<const UObject*>(klass))) == class_path)
		{
			return true;
		}
	}
	return false;
}

std::wstring normalized_name(const UObject* function)
{
	return normalize(names::to_string(objects::name_of(function)));
}

// `name` is the function's, normalized
bool named(std::wstring_view name, const std::vector<std::wstring>& suffixes, const std::vector<std::wstring>& prefixes)
{
	if (suffixes.empty() && prefixes.empty())
	{
		return true;
	}
	return std::ranges::any_of(suffixes,
			   [&](const std::wstring& suffix)
			   {
				   return name.ends_with(suffix);
			   })
		   || std::ranges::any_of(prefixes,
			   [&](const std::wstring& prefix)
			   {
				   return name.starts_with(prefix);
			   });
}

bool matches(const Record& record, const UObject* function, std::wstring_view path)
{
	return record.whole_class
			   ? named(normalized_name(function), record.suffixes, record.prefixes) && in_class(function, record.path)
			   : record.path == path;
}

// The whole-class hooks of a class and of its super classes. Under g_mutex; the reference holds until the next index.
const std::vector<Record*>& class_hooks(const UStruct* klass)
{
	static const std::vector<Record*> none;
	if (klass == nullptr)
	{
		return none;
	}
	const auto* object = reinterpret_cast<const UObject*>(klass);
	const PathNames names = path_names(object);
	if (const auto decided = g_class_cache.find(klass);
		decided != g_class_cache.end() && decided->second.names == names)
	{
		return decided->second.records;
	}
	std::vector<Record*> records = class_hooks(objects::super_struct(klass));
	if (const auto found = g_index.classes.find(normalize(objects::path_of(object))); found != g_index.classes.end())
	{
		records.insert(records.end(), found->second.begin(), found->second.end());
	}
	ClassDecision& decided = g_class_cache[klass];
	decided = { names, std::move(records) };
	return decided.records;
}

// The hooks that apply to a Blueprint function, in the order they were added: looked up by the function's name
// (`name`, normalized), and by its class's chain, each class's path built once. Under g_mutex.
std::vector<Record*> decide(const UObject* function, const std::wstring& name)
{
	std::vector<Record*> matched;
	if (const auto found = g_index.functions.find(std::wstring(last_name(name))); found != g_index.functions.end())
	{
		const std::wstring path = normalize(objects::path_of(function));
		std::ranges::copy_if(found->second, std::back_inserter(matched),
			[&](const Record* record)
			{
				return record->enabled && !record->native && record->path == path;
			});
	}
	if (!g_index.classes.empty())
	{
		std::ranges::copy_if(class_hooks(reinterpret_cast<const UStruct*>(objects::outer_of(function))),
			std::back_inserter(matched),
			[&](const Record* record)
			{
				return record->enabled && named(name, record->suffixes, record->prefixes);
			});
		std::ranges::sort(matched, {}, &Record::id);
	}
	return matched;
}

// The hooks that apply to a Blueprint function, decided at its first call; none for most functions
HookedPtr resolve_script(void* node)
{
	const auto* function = static_cast<const UObject*>(node);
	const PathNames names = path_names(function);
	HookedPtr hooked;
	if (g_script_cache.read(node,
			[&](const Decision& decided)
			{
				if (decided.names != names)
				{
					return false;
				}
				hooked = decided.hooked;
				return true;
			}))
	{
		return hooked;
	}

	++t_decisions;
	const core::perf::Span span(runtime::is_game_thread() ? &decide_section() : nullptr);
	const std::wstring name = normalized_name(function);
	// Kept under the lock it is made under: a worker thread's decision kept after a hook's change cleared the table
	// would miss the new hook, or keep a removed one's freed record
	const std::scoped_lock lock(g_mutex);
	hooked = make_hooked(decide(function, name));
	if (void (*const decided)() = g_on_decided.load(std::memory_order_acquire))
	{
		decided();
	}
	g_script_cache.insert(node, Decision{ names, hooked });
	return hooked;
}

template<typename Original> void run_script(void* context, void* frame, void* result, Original&& original)
{
	++t_script_calls;
	void* node = mem::ptr(frame, layout::fframe::node);
	if (node == nullptr || is_active(node))
	{
		original();
		return;
	}

	const HookedPtr hooked = resolve_script(node);
	const bool game_thread = runtime::is_game_thread();
	if (hooked == nullptr || (!game_thread && !hooked->any_thread))
	{
		original();
		return;
	}

	void* locals = mem::ptr(frame, layout::fframe::locals);
	Call call = HookDispatch::make(context, node, locals, mem::ptr(frame, layout::fframe::out_parms), result);
	HookDispatch::run(*hooked, call, node, original, true, game_thread);
}

void __fastcall plsf_detour(void* context, void* frame, void* result)
{
	const auto original = g_plsf.original<ScriptFn>();
	const auto call_original = [&]
	{
		original(context, frame, result);
	};
	if (runtime::state() != runtime::State::ready)
	{
		call_original();
		return;
	}
	run_script(context, frame, result, call_original);
}

void dispatch_native(std::size_t slot, void* context, void* frame, void* result)
{
	const bool game_thread = runtime::is_game_thread();
	void* node = nullptr;
	void* original = nullptr;
	HookedPtr hooked;
	{
		const std::shared_lock lock(g_native_lock);
		node = g_native[slot].node;
		original = g_native[slot].original;
		// A worker thread's call of a game-thread-only hook takes no reference
		if (const HookedPtr& current = g_native[slot].hooked;
			current != nullptr && (game_thread || current->any_thread))
		{
			hooked = current;
		}
	}
	const auto call_original = reinterpret_cast<ScriptFn>(original);
	if (original == nullptr || hooked == nullptr || runtime::state() != runtime::State::ready || is_active(node))
	{
		if (call_original != nullptr)
		{
			call_original(context, frame, result);
		}
		return;
	}

	// Parameters are only in a flat buffer on the ProcessEvent path (Code is null); from the VM they are still
	// bytecode, and the hook does not materialize them.
	const bool process_event_path = mem::ptr(frame, layout::fframe::code) == nullptr;
	void* locals = process_event_path ? mem::ptr(frame, layout::fframe::locals) : nullptr;

	Call call = HookDispatch::make(
		context, node, locals, process_event_path ? mem::ptr(frame, layout::fframe::out_parms) : nullptr, result);
	if (!process_event_path)
	{
		// The frame is the caller's: its Code points into its own bytecode, at this call's parameters
		void* caller = mem::ptr(frame, layout::fframe::node);
		const auto* code = static_cast<const std::byte*>(mem::ptr(frame, layout::fframe::code));
		const auto* script
			= caller != nullptr ? static_cast<const std::byte*>(mem::ptr(caller, layout::ustruct::script)) : nullptr;
		if (script != nullptr && code >= script)
		{
			HookDispatch::set_caller(
				call, { static_cast<UObject*>(caller), static_cast<UObject*>(mem::ptr(frame, layout::fframe::object)),
						  static_cast<std::uint32_t>(code - script) });
		}
	}
	HookDispatch::run(
		*hooked, call, node,
		[&]
		{
			call_original(context, frame, result);
		},
		process_event_path, game_thread);
}

template<std::size_t Slot> void __fastcall native_thunk(void* context, void* frame, void* result)
{
	dispatch_native(Slot, context, frame, result);
}

template<std::size_t... Slots>
constexpr std::array<ScriptFn, sizeof...(Slots)> make_thunks(std::index_sequence<Slots...>)
{
	return { &native_thunk<Slots>... };
}
constexpr std::array<ScriptFn, native_slot_count> g_thunks = make_thunks(std::make_index_sequence<native_slot_count>{});

Native* native_of(void* node)
{
	const auto found = std::ranges::find(g_native, node, &Native::node);
	return found != g_native.end() ? &*found : nullptr;
}

void remove_record(Record* record)
{
	if (record->native && record->node != nullptr)
	{
		if (Native* native = native_of(record->node))
		{
			std::erase(native->records, record);
			if (native->records.empty())
			{
				mem::write(record->node, layout::ufunction::func, native->original);
			}
			const std::scoped_lock lock(g_native_lock);
			native->hooked = make_hooked(native->records);
		}
	}
}

} // namespace

void Handle::reset() noexcept
{
	if (m_id == 0)
	{
		return;
	}
	std::scoped_lock lock(g_mutex);
	const auto found = std::ranges::find(g_records, m_id,
		[](const std::unique_ptr<Record>& r)
		{
			return r->id;
		});
	if (found != g_records.end())
	{
		remove_record(found->get());
		g_records.erase(found);
		reindex();
		g_script_cache.clear();
	}
	m_id = 0;
}

namespace hooks
{

std::expected<Handle, std::string> add(std::wstring_view function_path, Pre pre, Post post, Options options)
{
	std::scoped_lock lock(g_mutex);
	auto record = std::make_unique<Record>();
	record->id = g_next_id++;
	record->path = normalize(function_path);
	record->given = function_path;
	record->whole_class = options.whole_class;
	record->game_thread_only = options.game_thread_only;
	for (const std::wstring& suffix : options.name_suffixes)
	{
		record->suffixes.push_back(normalize(suffix));
	}
	for (const std::wstring& prefix : options.name_prefixes)
	{
		record->prefixes.push_back(normalize(prefix));
	}
	// Only native functions need their UFunction found; looking up one that is not loaded walks every object
	record->settled = options.whole_class || !record->path.starts_with(L"/script/");
	if (!record->settled)
	{
		g_unsettled.store(true, std::memory_order_release);
	}
	record->pre = std::move(pre);
	record->post = std::move(post);
	const std::uint64_t id = record->id;
	g_records.push_back(std::move(record));
	reindex();
	g_script_cache.clear();
	return Handle(id);
}

void remove_all() noexcept
{
	std::scoped_lock lock(g_mutex);
	for (Native& native : g_native)
	{
		if (native.node != nullptr && !native.records.empty())
		{
			mem::write(native.node, layout::ufunction::func, native.original);
		}
		native.records.clear();
		const std::scoped_lock native_lock(g_native_lock);
		native.hooked = nullptr;
	}
	g_records.clear();
	reindex();
	g_script_cache.clear();
}

std::vector<Stat> stats()
{
	std::scoped_lock lock(g_mutex);
	std::vector<Stat> out;
	out.reserve(g_records.size());
	for (const std::unique_ptr<Record>& record : g_records)
	{
		out.push_back(Stat{ record->path, record->pre_count.load(std::memory_order_relaxed),
			record->post_count.load(std::memory_order_relaxed), record->skipped_count.load(std::memory_order_relaxed),
			std::chrono::nanoseconds(record->callback_ns.load(std::memory_order_relaxed)), record->id });
	}
	return out;
}

std::vector<Registered> registered()
{
	std::scoped_lock lock(g_mutex);
	std::vector<Registered> out;
	out.reserve(g_records.size());
	for (const std::unique_ptr<Record>& record : g_records)
	{
		out.push_back(Registered{ record->given, record->whole_class });
	}
	return out;
}

namespace detail
{

std::expected<void, std::string> install_dispatcher(void* process_local_script_function)
{
	auto installed = core::hook::install(
		"ue.process_local_script_function", process_local_script_function, reinterpret_cast<void*>(&plsf_detour));
	if (!installed)
	{
		return std::unexpected(std::move(installed.error()));
	}
	g_plsf = *installed;
	return {};
}

bool applies(std::wstring_view path, const Options& options, const UObject* function)
{
	Record record;
	record.path = normalize(path);
	record.whole_class = options.whole_class;
	for (const std::wstring& suffix : options.name_suffixes)
	{
		record.suffixes.push_back(normalize(suffix));
	}
	for (const std::wstring& prefix : options.name_prefixes)
	{
		record.prefixes.push_back(normalize(prefix));
	}
	return matches(record, function, normalize(objects::path_of(function)));
}

void on_decided(void (*callback)()) noexcept
{
	g_on_decided.store(callback, std::memory_order_release);
}

std::size_t script_hooks(const UObject* function)
{
	const HookedPtr hooked = resolve_script(const_cast<UObject*>(function));
	return hooked != nullptr ? hooked->records.size() : 0;
}

void dispatch_script(void* context, void* frame, void* result, const std::function<void()>& original)
{
	run_script(context, frame, result, original);
}

void end_frame(Frame* out)
{
	if (out != nullptr)
	{
		out->script_calls = t_script_calls - g_frame_script_calls;
		out->decisions = t_decisions - g_frame_decisions;
		std::ranges::sort(g_frame_hooks, std::ranges::greater{}, &FrameEntry::time);
		const std::size_t shown = std::min<std::size_t>(g_frame_hooks.size(), 3);
		out->hooks.clear();
		std::scoped_lock lock(g_mutex);
		for (std::size_t i = 0; i < shown; ++i)
		{
			const auto found = std::ranges::find(g_records, g_frame_hooks[i].id,
				[](const std::unique_ptr<Record>& record)
				{
					return record->id;
				});
			// A hook removed since its callback ran is left out
			if (found != g_records.end())
			{
				out->hooks.push_back({ (*found)->path, g_frame_hooks[i].calls, g_frame_hooks[i].time });
			}
		}
	}
	g_frame_script_calls = t_script_calls;
	g_frame_decisions = t_decisions;
	g_frame_hooks.clear();
	++g_frame_number;
}

void resolve_pending()
{
	if (!g_unsettled.exchange(false, std::memory_order_acq_rel))
	{
		return;
	}
	std::scoped_lock lock(g_mutex);
	bool changed = false;
	for (const std::unique_ptr<Record>& record : g_records)
	{
		if (record->settled)
		{
			continue;
		}
		record->settled = true;
		UObject* function = objects::find_object(record->path);
		if (function == nullptr)
		{
			core::log::warn("hook {}: no such native function", core::text::to_utf8(record->path));
			continue;
		}
		if ((reflection::function_flags(function) & layout::func_native) != 0)
		{
			Native* native = native_of(function);
			if (native == nullptr)
			{
				native = native_of(nullptr);
				if (native == nullptr)
				{
					core::log::warn("hook {}: no free native hook slot ({} in use)", core::text::to_utf8(record->path),
						native_slot_count);
					continue;
				}
				const std::scoped_lock native_lock(g_native_lock);
				native->node = function;
				native->original = mem::ptr(function, layout::ufunction::func);
			}
			record->native = true;
			record->node = function;
			native->records.push_back(record.get());
			{
				const std::scoped_lock native_lock(g_native_lock);
				native->hooked = make_hooked(native->records);
			}
			if (native->records.size() == 1)
			{
				const auto slot = static_cast<std::size_t>(native - g_native.data());
				mem::write(function, layout::ufunction::func, reinterpret_cast<void*>(g_thunks[slot]));
			}
			changed = true;
		}
	}
	if (changed)
	{
		g_script_cache.clear();
	}
}

} // namespace detail

} // namespace hooks

} // namespace e33::ue
