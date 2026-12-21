#pragma once

#include <e33/ue/objects.hpp>

#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The name journal: what the lookups by name found, keyed by the struct that declares each member, so that a new game
// build can be checked against the names the mod depends on.
namespace e33::ue::journal
{

enum class Kind : std::uint8_t
{
	object, // objects::find_object found it, or access::is_a matched it as a class
	function, // reflection::find_function
	property, // reflection::find_property: a member of a class or struct, a function's parameter
	prefix, // reflection::find_property_prefix
};

struct Entry
{
	Kind kind = Kind::object;
	std::wstring owner; // objects::path_of the declaring struct; empty for an object
	std::wstring member; // the name the lookup was given; the object's path for an object

	friend auto operator<=>(const Entry&, const Entry&) = default;
};

// One line of the text form, tab-separated, UTF-8, without its line end: "property\t<owner>\t<name>",
// "object\t<path>".
[[nodiscard]] std::string to_text(const Entry& entry);
[[nodiscard]] std::optional<Entry> parse(std::string_view line);

// The first line of a journal's file: the exe's identity, "<GUID>-<age>".
[[nodiscard]] std::string build_line(std::string_view build);

// A journal's file read: its build line's identity (empty without one), its entries in order, the lines that did
// not parse. Empty lines are no entries and not counted.
struct Text
{
	std::string build;
	std::vector<Entry> entries;
	std::size_t bad_lines = 0;
};
[[nodiscard]] Text read_text(std::string_view text);

// Recording is off until enabled. Any thread.
void enable(bool on) noexcept;
[[nodiscard]] bool enabled() noexcept;
// Entries already in the file: never handed out as new.
void seed(std::span<const Entry> entries);
// The entries recorded since the last call, each once, in the order they were first found.
[[nodiscard]] std::vector<Entry> take_new();
// Forgets every entry, seeded or new; recording stays on or off.
void clear();

// While one lives, this thread's lookups are not recorded: the build check's own, which resolve another journal's
// names rather than the mod's. Other threads record as before.
class Pause
{
public:
	Pause() noexcept;
	~Pause();
	Pause(const Pause&) = delete;
	Pause& operator=(const Pause&) = delete;
};

// Called by the lookups when they find something; nothing while recording is off. Any thread: a lookup runs on any
// thread a hook does.
void record_object(const UObject* object);
void record_member(Kind kind, const UStruct* owner, std::wstring_view member);

} // namespace e33::ue::journal
