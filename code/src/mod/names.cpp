#include "names.hpp"

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>
#include <e33/ue/runtime.hpp>

#include <windows.h>

#include <cstdint>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string_view>
#include <utility>

namespace e33::mod::names
{

namespace fs = std::filesystem;

namespace
{

struct CloseFile
{
	void operator()(HANDLE file) const noexcept
	{
		CloseHandle(file);
	}
};
using File = std::unique_ptr<void, CloseFile>;

bool seek(HANDLE file, std::uint64_t offset)
{
	LARGE_INTEGER position{};
	position.QuadPart = static_cast<LONGLONG>(offset);
	return SetFilePointerEx(file, position, nullptr, FILE_BEGIN) != FALSE;
}

// The file's bytes from `offset` to `end` into `text`. ERROR_SUCCESS or the Windows error.
DWORD read_range(HANDLE file, std::uint64_t offset, std::uint64_t end, std::string& text)
{
	text.assign(static_cast<std::size_t>(end - offset), '\0');
	DWORD read = 0;
	if (!seek(file, offset) || !ReadFile(file, text.data(), static_cast<DWORD>(text.size()), &read, nullptr))
	{
		return GetLastError();
	}
	return read == text.size() ? ERROR_SUCCESS : ERROR_HANDLE_EOF;
}

// `lines` written at the end of this build's journal. A file not known to be one is read whole, as another game
// instance may have started it since; if it is not, it is started over. ERROR_SUCCESS or the Windows error.
DWORD append(const fs::path& path, std::string_view identity, bool known_ours, std::string_view lines)
{
	std::error_code ignored;
	fs::create_directories(path.parent_path(), ignored);
	// Reads shared only: another game instance run from the same folder writes this file too, one at a time
	const HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	if (handle == INVALID_HANDLE_VALUE)
	{
		return GetLastError();
	}
	const File file(handle);
	LARGE_INTEGER size{};
	if (!GetFileSizeEx(handle, &size))
	{
		return GetLastError();
	}
	const auto end = static_cast<std::uint64_t>(size.QuadPart);
	std::string text;
	DWORD error = read_range(handle, known_ours && end > 0 ? end - 1 : 0, end, text);
	if (error == ERROR_SUCCESS && known_ours && !text.empty() && text.back() != '\n')
	{
		error = read_range(handle, 0, end, text);
	}
	if (error != ERROR_SUCCESS)
	{
		return error;
	}

	std::uint64_t keep = end;
	if (!known_ours && ue::journal::read_text(text).build != identity)
	{
		keep = 0;
	}
	else if (!text.empty() && text.back() != '\n')
	{
		// A line a write cut short is dropped: the reader would take what it holds for an entry
		keep = text.rfind('\n') + 1; // npos + 1 == 0: not one whole line
	}
	std::string out = keep == 0 ? ue::journal::build_line(identity) + '\n' : std::string();
	out += lines;
	DWORD written = 0;
	if (!seek(handle, keep) || !SetEndOfFile(handle)
		|| !WriteFile(handle, out.data(), static_cast<DWORD>(out.size()), &written, nullptr))
	{
		return GetLastError();
	}
	return written == out.size() ? ERROR_SUCCESS : ERROR_WRITE_FAULT;
}

} // namespace

std::wstring label(const core::BuildId& build, const core::KnownBuild* known)
{
	return known != nullptr ? std::format(L"{}", known->steam_build_id) : core::text::to_wide(identity(build));
}

std::wstring file_name(const core::BuildId& build, const core::KnownBuild* known)
{
	return L"names-" + label(build, known) + L".txt";
}

std::string identity(const core::BuildId& build)
{
	return std::format("{}-{}", build.guid, build.age);
}

Recorder::Recorder(fs::path path, std::string identity) : m_path(std::move(path)), m_identity(std::move(identity))
{
	const std::string file = core::text::to_utf8(m_path);
	std::ifstream in(m_path, std::ios::binary);
	if (in)
	{
		const std::string text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
		const ue::journal::Text read = ue::journal::read_text(text);
		if (read.build == m_identity)
		{
			m_ours = true;
			m_written = read.entries.size();
			ue::journal::seed(read.entries);
			if (read.bad_lines > 0)
			{
				core::log::warn("names: {} line(s) of {} could not be read, skipped", read.bad_lines, file);
			}
		}
		else
		{
			core::log::warn("names: {} is not this build's journal; it is started over", file);
		}
	}
	core::log::info("names: journal {}, {} entries", file, m_written);
	publish();
	ue::journal::enable(true);
}

void Recorder::publish() noexcept
{
	m_count.store(m_written + m_pending.size(), std::memory_order_relaxed);
}

bool Recorder::flush()
{
	std::vector<ue::journal::Entry> fresh = ue::journal::take_new();
	m_pending.insert(m_pending.end(), std::make_move_iterator(fresh.begin()), std::make_move_iterator(fresh.end()));
	if (m_pending.empty())
	{
		return true;
	}
	publish();
	std::string lines;
	for (const ue::journal::Entry& entry : m_pending)
	{
		lines += ue::journal::to_text(entry);
		lines += '\n';
	}
	if (const DWORD error = append(m_path, m_identity, m_ours, lines); error != ERROR_SUCCESS)
	{
		// A sharing violation is the other game instance writing: a later tick's write takes these too
		if (error != ERROR_SHARING_VIOLATION && !std::exchange(m_warned, true))
		{
			core::log::warn("names: cannot write {} (error {}); the names are kept until a write succeeds",
				core::text::to_utf8(m_path), error);
		}
		return false;
	}
	m_ours = true;
	m_written += m_pending.size();
	m_pending.clear();
	return true;
}

const Recorder& start(const fs::path& directory, const core::BuildId& build, const core::KnownBuild* known)
{
	// Lives as long as the process: a tick callback uses it
	auto* recorder = new Recorder(directory / file_name(build, known), identity(build));
	ue::runtime::post_to_game_thread(
		[recorder]
		{
			ue::runtime::add_tick(
				[recorder]
				{
					recorder->flush();
				});
		});
	return *recorder;
}

} // namespace e33::mod::names
