#pragma once

#include <e33/ue/journal.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// The offline name check: a journal's entries looked up in a build's Dumper-7 GObjects dumps
// (GObjects-Dump-WithProperties.txt) before the build is launched.
namespace e33::ue::dump_index
{

enum class Status : std::uint8_t
{
	found,
	member_missing, // the owner is in a dump, its member is not
	owner_missing, // not in a dump that has its package; for an object, the object itself
	not_in_dumps, // its package is in none of the dumps: a Blueprint class not loaded when they were taken
	ambiguous, // a dump has two packages of its package's short name, the only name the dumps give a package
};

struct Result
{
	journal::Entry entry;
	Status status = Status::found;
};

// A dump's line that is neither the header, an object, nor a property under one.
struct BadLine
{
	std::size_t number = 0; // from 1
	std::string text;
};

// A journal path in the dumps' form, lowercase: each name cut after its last '/', every separator '.'
// ("/Game/A/B.B_C:Fn" is "b.b_c.fn", "/Script/Engine.Actor" is "engine.actor", "/Game/B.B_C.A/Fn" is "b.b_c.fn").
[[nodiscard]] std::wstring dump_path(std::wstring_view path);

// One journal's entries against the dumps of one build: each dump's packages counted by their short names, the
// objects the entries name (owners, objects, functions) kept with their own properties. Names compare without case,
// as the lookups do.
class Index
{
public:
	// The entries each once, in their order: both game instances may have appended one name.
	explicit Index(std::span<const journal::Entry> entries);

	// One dump's text; the lines it could not read. An object in several dumps is one: they were taken in one game.
	std::vector<BadLine> add(std::string_view text);

	// Each entry's status, in the journal's order.
	[[nodiscard]] std::vector<Result> match() const;

private:
	struct Sighting
	{
		bool function = false;
		std::vector<std::wstring> properties; // lowercase
	};

	[[nodiscard]] Status status_of(const journal::Entry& entry) const;

	std::vector<journal::Entry> m_entries;
	std::unordered_set<std::wstring> m_wanted; // dump paths
	std::unordered_set<std::wstring> m_wanted_packages; // their packages' short names
	std::unordered_map<std::wstring, std::vector<Sighting>> m_objects; // by dump path, one per dump line
	// The packages seen, by short name: whether one dump has two of it
	std::unordered_map<std::wstring, bool> m_packages;
};

} // namespace e33::ue::dump_index
