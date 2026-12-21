#pragma once

#include <e33/ue/fname.hpp>
#include <e33/ue/objects.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

// Blueprint bytecode as the engine keeps it in memory (UStruct::Script, UE 5.4): statements decoded for their control
// flow and their calls, and walks of the flow from an entry. Game thread only.
namespace e33::ue::script
{

// Where a call runs.
enum class Target : std::uint8_t
{
	self, // the running function's object, no context
	own_field, // through a context on that object itself or one of its variables
	other, // through any other context
};

struct Call
{
	const UObject* function = nullptr; // a final call's UFunction
	std::optional<FName> name; // a virtual call's function name, resolved on the object's class
	Target target = Target::self;
	std::optional<std::int32_t> first_int; // the first argument, when it is an integer constant
	bool first_own = false; // the first argument is the running object itself or one of its variables
	const void* context = nullptr; // the local variable (its FProperty) a call through a context runs on
	const void* result = nullptr; // where a call through a context leaves its return value: the context's r-value
	friend bool operator==(const Call&, const Call&) = default;
};

// A struct constant: its UScriptStruct, and its first member when that is an integer or code offset constant.
struct StructConst
{
	const UObject* structure = nullptr;
	std::optional<std::int32_t> first_int;
	friend bool operator==(const StructConst&, const StructConst&) = default;
};

enum class Flow : std::uint8_t
{
	next,
	jump, // to `target`
	branch, // to `target`, or on to the next
	push, // pushes `target` on the flow stack, goes on to the next
	pop, // to the address on top of the flow stack; the end when it is empty
	pop_if_not, // pops, or goes on to the next
	end, // a return, the end of the script, a computed jump
};

struct Statement
{
	std::uint32_t offset = 0;
	std::uint32_t end = 0; // where the next one starts
	std::uint8_t token = 0;
	Flow flow = Flow::next;
	std::uint32_t target = 0;
	std::vector<Call> calls; // in the order they are written
	std::vector<StructConst> structs; // in the order they are written
};

// The statement that starts at `offset`.
[[nodiscard]] std::expected<Statement, std::string> statement_at(std::span<const std::byte> code, std::uint32_t offset);

// A whole function's statements, in order: they end exactly at the code's end, and every jump and push lands on one.
struct Decoded
{
	std::vector<Statement> statements;
	std::map<std::uint32_t, std::size_t> index; // a statement's offset to its place
	std::map<const void*, std::vector<Call>> results; // a variable to the calls here that leave their value in it
	[[nodiscard]] const Statement* at(std::uint32_t offset) const
	{
		const auto found = index.find(offset);
		return found != index.end() ? &statements[found->second] : nullptr;
	}
	// The calls here whose value a call through a local variable runs on, wherever they are written
	[[nodiscard]] std::span<const Call> sources(const Call& call) const
	{
		const auto found = call.context != nullptr ? results.find(call.context) : results.end();
		return found != results.end() ? std::span<const Call>(found->second) : std::span<const Call>();
	}
};
[[nodiscard]] std::expected<Decoded, std::string> decode(std::span<const std::byte> code);

// The entries an ubergraph's latent actions resume it at: the Linkage, its first member, of every FLatentActionInfo
// constant in it (told by `latent_info` from its struct); a negative one resumes nothing.
[[nodiscard]] std::set<std::uint32_t> latent_resumes(
	const Decoded& decoded, const std::function<bool(const UObject* structure)>& latent_info);

// Where the bytecode of functions comes from: the engine's by default.
struct Source
{
	std::function<std::span<const std::byte>(const UObject* function)> code;
	// An ubergraph is entered at its first argument (ExecuteUbergraph's EntryPoint), any other function at its start.
	std::function<bool(const UObject* function)> ubergraph;
	// Tells a function from one that takes its address after it is collected: the engine's weak reference.
	std::function<std::uint64_t(const UObject* function)> identity;
};
[[nodiscard]] Source engine_source();

// Functions decoded once each, again when another function has taken the address.
class Library
{
public:
	explicit Library(Source source = engine_source());
	[[nodiscard]] std::expected<const Decoded*, std::string> decoded(const UObject* function);
	[[nodiscard]] bool ubergraph(const UObject* function) const
	{
		return m_source.ubergraph(function);
	}
	[[nodiscard]] std::uint64_t identity(const UObject* function) const
	{
		return m_source.identity(function);
	}

private:
	struct Entry
	{
		std::uint64_t identity = 0;
		std::expected<Decoded, std::string> decoded;
	};
	Source m_source;
	std::map<const UObject*, Entry> m_decoded;
};

// What a walk looks for and where it goes.
struct Rules
{
	// The call the walk looks for, given the function it is written in.
	std::function<bool(const Call&, const Decoded&)> found;
	// The function a call runs, when the walk goes into it; null otherwise.
	std::function<const UObject*(const Call&)> follow;
};

// Whether flows from given entries reach a call the rules look for before they end, every branch and every followed
// call taken. A latent call returns at once, as in the engine: its resume is another entry. A function with no code,
// a native one, reaches nothing. Memoized by function and entry, errors too.
class Walk
{
public:
	static constexpr std::size_t max_states = 1 << 16;

	Walk(Library& library, Rules rules);
	[[nodiscard]] std::expected<bool, std::string> reaches(const UObject* function, std::uint32_t entry);
	// The followed functions that could not be decoded, with why; a walk takes them as reaching nothing.
	[[nodiscard]] const std::map<const UObject*, std::string>& unreadable() const noexcept
	{
		return m_unreadable;
	}

private:
	using Key = std::pair<const UObject*, std::uint32_t>;
	static constexpr std::size_t none = static_cast<std::size_t>(-1);
	struct Known
	{
		std::uint64_t identity = 0;
		std::expected<bool, std::string> result;
	};
	struct Visit
	{
		std::expected<bool, std::string> result;
		std::size_t open = none; // the shallowest walk still in progress that a miss leaned on
	};
	Visit visit(const UObject* function, std::uint32_t entry);

	Library& m_library;
	Rules m_rules;
	std::map<Key, Known> m_memo;
	std::map<Key, std::size_t> m_open; // the walks in progress, by depth
	std::map<const UObject*, std::string> m_unreadable;
};

} // namespace e33::ue::script
