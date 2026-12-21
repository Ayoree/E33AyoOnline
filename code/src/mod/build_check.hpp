#pragma once

#include "names.hpp"

#include <e33/core/build.hpp>
#include <e33/core/log.hpp>
#include <e33/core/sig.hpp>
#include <e33/ue/build_check.hpp>
#include <e33/ue/journal.hpp>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The build check's start, its reference and its report; ue::build_check resolves the names and the hooks.
namespace e33::mod::build_check
{

// The journal a check compares the running build against.
struct Reference
{
	std::filesystem::path path;
	std::string build; // its build line: "<GUID>-<age>"
	std::vector<ue::journal::Entry> entries; // each once, in the file's order
};

// Prefer the newest journal from another build to catch names that no longer resolve.
// Otherwise use `own_name` only if its recorded build matches `identity`.
[[nodiscard]] std::optional<Reference> pick_reference(
	const std::filesystem::path& directory, std::string_view identity, std::wstring_view own_name);

// Include the Steam build number when the executable's identity is known.
[[nodiscard]] std::string describe(std::string_view identity, std::span<const core::KnownBuild> known);
// Journal filename, build identity and name count, or "none" if no journal is available.
[[nodiscard]] std::string reference_text(const Reference* reference, std::span<const core::KnownBuild> known);

struct Counts
{
	std::size_t signatures = 0;
	std::size_t signatures_found = 0;
	std::size_t hooks = 0;
	std::size_t hooks_found = 0;
	std::size_t names = 0;
	std::size_t names_found = 0;
	std::size_t owners_loaded = 0;
	std::size_t owners_not_loadable = 0;

	// The signatures, hooks and names that did not resolve.
	[[nodiscard]] std::size_t failed() const noexcept;
};
[[nodiscard]] Counts count(const core::sig::Report& signatures, const ue::build_check::Result& result);

struct Header
{
	std::string mod; // the mod's version and configuration
	std::string build; // describe()'s
	std::string reference; // reference_text()'s
	std::chrono::milliseconds took{};
};

// The report: the header, every signature, the hooks and names that did not resolve with the counts, the owners
// loaded and those that could not be.
[[nodiscard]] std::string report_text(
	const Header& header, const core::sig::Report& signatures, const ue::build_check::Result& result);

// build-check-<label>-<YYYYMMDD-HHMMSS>.txt, the label as the journal's file has it.
[[nodiscard]] std::wstring report_name(
	const core::BuildId& build, const core::KnownBuild* known, const core::log::Timestamp& time);

struct Context
{
	std::filesystem::path directory; // the mod's debug folder: the journals and the reports
	std::string mod;
	core::BuildId build{};
	const core::KnownBuild* known = nullptr;
	std::span<const core::KnownBuild> known_builds;
	core::sig::Report signatures; // the startup scan's
	std::function<bool()> in_session; // a session hosted or joined, or being joined: the check is refused
	const names::Recorder* journal = nullptr; // a Debug build's journal
};

// Once, from E33Init, before the overlay reads the view.
void install(Context context);

// The check as the dev "Hooks" window shows it. Any thread.
struct View
{
	std::string refused; // why the check cannot start now; empty when it can
	bool running = false; // asked for and not finished
	bool done = false; // a check has run
	std::string reference;
	Counts counts;
	std::string report; // the last report's file name; empty when it could not be written
	std::string journal; // a Debug build's journal file; empty otherwise
	std::size_t journal_entries = 0;
};
[[nodiscard]] View view();

// Runs the check at the game thread's next tick, unless it is refused or already asked for. Any thread.
void request();

} // namespace e33::mod::build_check
