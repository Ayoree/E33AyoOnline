#pragma once

#include <e33/ue/hooks.hpp>
#include <e33/ue/journal.hpp>
#include <e33/ue/objects.hpp>

#include <cstdint>
#include <expected>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The build check: a reference journal's names and the registered hooks resolved against the running build, with the
// Blueprint assets they need loaded first.
namespace e33::ue::build_check
{

enum class Status : std::uint8_t
{
	found,
	member_missing, // the owner is there, its member is not; for a hook, its class is there, its function is not
	owner_missing, // not there after its asset's load, or a /Script/ path that is not there
	owner_not_loadable, // its asset's load gave nothing
};

struct EntryResult
{
	journal::Entry entry;
	Status status = Status::found;
};

struct HookResult
{
	std::wstring path; // as registered
	bool whole_class = false;
	Status status = Status::found;
};

// An asset the check loaded: "/Game/A/B.B_C", whether the load gave an object, and why it could not be made if not.
struct Asset
{
	std::wstring path;
	bool loaded = false;
	std::string error; // empty when the load ran and gave nothing
};

struct Result
{
	std::vector<EntryResult> entries; // the reference's, in its order
	std::vector<HookResult> hooks; // one per distinct path, in registration order
	std::vector<Asset> assets; // in the order they were loaded
};

// Loads the asset `asset` of the package `package` ("/Game/A/B", "B_C"), a class when `is_class`: what the load gave
// (nullptr for nothing), or why it could not be made.
using Loader = std::function<std::expected<UObject*, std::string>(
	std::wstring_view package, std::wstring_view asset, bool is_class)>;

// Resolves the reference's entries and the hooks: one walk of the object array for every path they name, by
// find_object's rule; each content path not there has its asset loaded once through `load` and is looked for again in
// a second walk; then each member is looked up on its owner. A hook's function is found by its own path, as the hook
// layer matches it. The check's own lookups are not journaled. Game thread only.
[[nodiscard]] Result run(
	std::span<const journal::Entry> reference, std::span<const hooks::Registered> hooks, const Loader& load);

// The engine's blocking loads, KismetSystemLibrary's LoadClassAsset_Blocking for a class and LoadAsset_Blocking for
// anything else, given the asset's soft path. Game thread only.
[[nodiscard]] std::expected<UObject*, std::string> load_blocking(
	std::wstring_view package, std::wstring_view asset, bool is_class);

} // namespace e33::ue::build_check
