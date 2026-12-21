#pragma once

#include <e33/core/build.hpp>
#include <e33/ue/journal.hpp>

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

// The name journal's file, one per game build. Debug builds only.
namespace e33::mod::names
{

// How the debug folder's files name a build: its Steam buildid when known, else "<GUID>-<age>".
[[nodiscard]] std::wstring label(const core::BuildId& build, const core::KnownBuild* known);
// names-<label>.txt.
[[nodiscard]] std::wstring file_name(const core::BuildId& build, const core::KnownBuild* known);
// What a journal's build line holds: "<GUID>-<age>".
[[nodiscard]] std::string identity(const core::BuildId& build);

// One build's journal file: read and seeded into the UE layer's journal, which then records, and the journal's new
// entries appended at each flush.
class Recorder
{
public:
	// A file whose build line names another exe, or that has none, is not this build's journal: the first write
	// starts it over, unless another game instance has made it this build's journal by then.
	Recorder(std::filesystem::path path, std::string identity);

	// Writes the journal's new entries and those an earlier write could not take at the file's end, holding the file
	// alone meanwhile: another game instance run from the same folder writes it too. False when the write failed,
	// warned about once, but not when the other instance held the file.
	bool flush();

	[[nodiscard]] const std::filesystem::path& path() const noexcept
	{
		return m_path;
	}
	// The entries in the file and those waiting for it, as of the last flush. Any thread: the dev window reads it.
	[[nodiscard]] std::size_t count() const noexcept
	{
		return m_count.load(std::memory_order_relaxed);
	}

private:
	void publish() noexcept;

	std::filesystem::path m_path;
	std::string m_identity;
	bool m_ours = false; // the file is known to be this build's journal: a write only appends
	bool m_warned = false;
	std::size_t m_written = 0;
	std::vector<ue::journal::Entry> m_pending;
	std::atomic<std::size_t> m_count = 0;
};

// The build's file in `directory` read and seeded, recording on, the new entries appended once per game-thread
// tick. Called before the UE layer's first tick, so its own first lookups are journaled. The recorder lives as long
// as the process.
const Recorder& start(
	const std::filesystem::path& directory, const core::BuildId& build, const core::KnownBuild* known);

} // namespace e33::mod::names
