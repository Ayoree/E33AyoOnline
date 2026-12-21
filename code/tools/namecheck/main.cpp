// namecheck <journal> <dump directory>...
// Looks a name journal's entries up in a build's Dumper-7 dumps (each directory's GObjects-Dump-WithProperties.txt)
// before the build is launched. Prints the entries missing, ambiguous or in none of the dumps, by owner, then the
// counts, and exits with 1 if any is missing.
#include <e33/core/text.hpp>
#include <e33/ue/dump_index.hpp>
#include <e33/ue/journal.hpp>

#include <array>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace
{

using namespace e33;
namespace fs = std::filesystem;
using ue::dump_index::Result;
using ue::dump_index::Status;
using ue::journal::Entry;
using ue::journal::Kind;

// A dump's unreadable lines shown; a changed format would make every line one
constexpr std::size_t shown_bad_lines = 20;

std::optional<std::string> read_file(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in)
	{
		return std::nullopt;
	}
	std::string text(static_cast<std::size_t>(in.tellg()), '\0');
	in.seekg(0);
	if (!in.read(text.data(), static_cast<std::streamsize>(text.size())))
	{
		return std::nullopt;
	}
	return text;
}

void print(const std::string& line)
{
	std::fputs((line + "\n").c_str(), stdout);
}

std::string_view to_string(Kind kind)
{
	switch (kind)
	{
		case Kind::object:
			return "object";
		case Kind::function:
			return "function";
		case Kind::property:
			return "property";
		case Kind::prefix:
			return "prefix";
	}
	return "unknown";
}

std::string_view to_string(Status status)
{
	switch (status)
	{
		case Status::found:
			return "found";
		case Status::member_missing:
			return "member missing";
		case Status::owner_missing:
			return "owner missing";
		case Status::not_in_dumps:
			return "not in the dumps";
		case Status::ambiguous:
			return "ambiguous";
	}
	return "unknown";
}

// The entries of one status, each owner once in the order first met; an object has none. An owner in none of the
// dumps tells nothing of its members: only their number is shown
void print_status(const std::vector<Result>& results, Status status)
{
	std::vector<std::wstring_view> owners;
	std::map<std::wstring_view, std::vector<const Entry*>> by_owner;
	for (const Result& result : results)
	{
		if (result.status == status)
		{
			const auto [found, added] = by_owner.try_emplace(result.entry.owner);
			if (added)
			{
				owners.push_back(result.entry.owner);
			}
			found->second.push_back(&result.entry);
		}
	}
	if (owners.empty())
	{
		return;
	}
	print(std::format("{}:", to_string(status)));
	for (const std::wstring_view owner : owners)
	{
		const std::vector<const Entry*>& entries = by_owner[owner];
		if (!owner.empty() && status == Status::not_in_dumps)
		{
			print(std::format(
				"  {} ({} {})", core::text::to_utf8(owner), entries.size(), entries.size() == 1 ? "name" : "names"));
			continue;
		}
		if (!owner.empty())
		{
			print(std::format("  {}", core::text::to_utf8(owner)));
		}
		for (const Entry* entry : entries)
		{
			print(std::format(
				"{}{} {}", owner.empty() ? "  " : "    ", to_string(entry->kind), core::text::to_utf8(entry->member)));
		}
	}
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
	if (argc < 3)
	{
		std::fputs("usage: e33_namecheck <journal> <dump directory>...\n", stderr);
		return 2;
	}

	const fs::path journal_path = argv[1];
	const std::optional<std::string> journal_text = read_file(journal_path);
	if (!journal_text)
	{
		print(std::format("cannot read the journal '{}'", core::text::to_utf8(journal_path)));
		return 2;
	}
	const ue::journal::Text journal = ue::journal::read_text(*journal_text);
	print(std::format("journal {}: build {}, {} entries{}", core::text::to_utf8(journal_path),
		journal.build.empty() ? std::string("none") : journal.build, journal.entries.size(),
		journal.bad_lines > 0 ? std::format(", {} lines it cannot read", journal.bad_lines) : std::string()));

	ue::dump_index::Index index(journal.entries);
	for (int i = 2; i < argc; ++i)
	{
		const fs::path file = fs::path(argv[i]) / L"GObjects-Dump-WithProperties.txt";
		const std::optional<std::string> text = read_file(file);
		if (!text)
		{
			print(std::format("cannot read the dump '{}'", core::text::to_utf8(file)));
			return 2;
		}
		const std::vector<ue::dump_index::BadLine> bad = index.add(*text);
		print(std::format("dump {}: {} lines it cannot read", core::text::to_utf8(file), bad.size()));
		for (std::size_t n = 0; n < bad.size() && n < shown_bad_lines; ++n)
		{
			print(std::format("  line {}: {}", bad[n].number, bad[n].text));
		}
		if (bad.size() > shown_bad_lines)
		{
			print(std::format("  and {} more", bad.size() - shown_bad_lines));
		}
	}

	const std::vector<Result> results = index.match();
	constexpr std::array listed{ Status::member_missing, Status::owner_missing, Status::ambiguous,
		Status::not_in_dumps };
	std::array<std::size_t, 5> counts{};
	for (const Result& result : results)
	{
		++counts[static_cast<std::size_t>(result.status)];
	}
	print("");
	for (const Status status : listed)
	{
		print_status(results, status);
	}
	std::string summary
		= std::format("{} entries: {} found", results.size(), counts[static_cast<std::size_t>(Status::found)]);
	for (const Status status : listed)
	{
		summary += std::format(", {} {}", counts[static_cast<std::size_t>(status)], to_string(status));
	}
	print(summary);
	const std::size_t missing = counts[static_cast<std::size_t>(Status::member_missing)]
								+ counts[static_cast<std::size_t>(Status::owner_missing)];
	return missing > 0 ? 1 : 0;
}
