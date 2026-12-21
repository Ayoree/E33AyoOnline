#include "build_check.hpp"

#include <e33/core/text.hpp>
#include <e33/ue/hooks.hpp>
#include <e33/ue/runtime.hpp>

#include <array>
#include <cwctype>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <utility>

namespace e33::mod::build_check
{

namespace fs = std::filesystem;
using ue::build_check::Status;
using ue::journal::Entry;
using ue::journal::Kind;

namespace
{

// The statuses of what did not resolve, in the report's order
constexpr std::array not_found{ Status::member_missing, Status::owner_missing, Status::owner_not_loadable };
constexpr std::array kinds{ Kind::object, Kind::function, Kind::property, Kind::prefix };

std::string_view to_string(Status status) noexcept
{
	switch (status)
	{
		case Status::found:
			return "found";
		case Status::member_missing:
			return "member missing";
		case Status::owner_missing:
			return "owner missing";
		case Status::owner_not_loadable:
			return "owner not loadable";
	}
	return "unknown";
}

std::string_view to_string(Kind kind) noexcept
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

std::wstring lower(std::wstring_view text)
{
	std::wstring out(text);
	for (wchar_t& c : out)
	{
		c = static_cast<wchar_t>(std::towlower(c));
	}
	return out;
}

std::optional<ue::journal::Text> read_journal(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	if (!in)
	{
		return std::nullopt;
	}
	const std::string text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	return ue::journal::read_text(text);
}

// Both game instances may have appended one name: each is checked once
Reference reference_of(fs::path path, ue::journal::Text text)
{
	Reference reference{ std::move(path), std::move(text.build), {} };
	std::set<Entry> seen;
	for (Entry& entry : text.entries)
	{
		if (seen.insert(entry).second)
		{
			reference.entries.push_back(std::move(entry));
		}
	}
	return reference;
}

template<typename... Args> void put(std::string& out, std::format_string<Args...> format, Args&&... args)
{
	std::format_to(std::back_inserter(out), format, std::forward<Args>(args)...);
}

struct Last
{
	std::string reference;
	Counts counts;
	std::string report;
};

struct State
{
	std::mutex mutex;
	std::optional<Context> context; // set once, never reset: a pointer to it stays valid
	bool running = false;
	std::optional<Last> last;
};

State& state()
{
	static State s;
	return s;
}

std::string refusal(const Context& context)
{
	if (ue::runtime::state() != ue::runtime::State::ready)
	{
		return "the UE layer is not ready";
	}
	if (context.in_session && context.in_session())
	{
		return "leave the session first: the check pauses the game for seconds";
	}
	return {};
}

void finish(std::optional<Last> last)
{
	State& s = state();
	std::scoped_lock lock(s.mutex);
	s.running = false;
	if (last)
	{
		s.last = std::move(last);
	}
}

// Game thread
void check(const Context& context)
{
	if (const std::string refused = refusal(context); !refused.empty())
	{
		core::log::info("build check: not run: {}", refused);
		finish(std::nullopt);
		return;
	}
	core::log::info("build check: started");
	const auto started = std::chrono::steady_clock::now();
	const std::string identity = names::identity(context.build);
	const std::optional<Reference> reference
		= pick_reference(context.directory, identity, names::file_name(context.build, context.known));
	const std::vector<ue::hooks::Registered> hooks = ue::hooks::registered();
	const ue::build_check::Result result
		= ue::build_check::run(reference ? std::span<const Entry>(reference->entries) : std::span<const Entry>(), hooks,
			&ue::build_check::load_blocking);

	const Header header{ context.mod, describe(identity, context.known_builds),
		reference_text(reference ? &*reference : nullptr, context.known_builds),
		std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started) };
	const Counts counts = count(context.signatures, result);
	const fs::path path = context.directory / report_name(context.build, context.known, core::log::now());
	std::error_code ignored;
	fs::create_directories(context.directory, ignored);
	std::ofstream file(path, std::ios::binary);
	file << report_text(header, context.signatures, result);
	file.close();
	const bool written = !file.fail();

	core::log::info("build check: signatures {}/{}, hooks {}/{}, names {}/{}, owners loaded {}, not loadable {}; {} ms",
		counts.signatures_found, counts.signatures, counts.hooks_found, counts.hooks, counts.names_found, counts.names,
		counts.owners_loaded, counts.owners_not_loadable, header.took.count());
	if (!written)
	{
		core::log::warn("build check: cannot write the report {}", core::text::to_utf8(path));
	}
	else if (counts.failed() > 0)
	{
		core::log::warn("build check: {} did not resolve; see {}", counts.failed(), core::text::to_utf8(path));
	}
	finish(Last{ header.reference, counts, written ? core::text::to_utf8(path.filename()) : std::string() });
}

} // namespace

std::optional<Reference> pick_reference(
	const fs::path& directory, std::string_view identity, std::wstring_view own_name)
{
	std::optional<Reference> newest;
	fs::file_time_type newest_time{};
	std::error_code error;
	for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
	{
		std::error_code ignored;
		const std::wstring name = lower(it->path().filename().native());
		if (!it->is_regular_file(ignored) || !name.starts_with(L"names-") || !name.ends_with(L".txt"))
		{
			continue;
		}
		const fs::file_time_type written = it->last_write_time(ignored);
		if (ignored || (newest && written <= newest_time))
		{
			continue;
		}
		std::optional<ue::journal::Text> text = read_journal(it->path());
		if (!text || text->build.empty() || text->build == identity)
		{
			continue;
		}
		newest = reference_of(it->path(), std::move(*text));
		newest_time = written;
	}
	if (newest)
	{
		return newest;
	}
	const fs::path own = directory / fs::path(own_name);
	if (std::optional<ue::journal::Text> text = read_journal(own); text && text->build == identity)
	{
		return reference_of(own, std::move(*text));
	}
	return std::nullopt;
}

std::string describe(std::string_view identity, std::span<const core::KnownBuild> known)
{
	for (const core::KnownBuild& build : known)
	{
		if (names::identity(build.id) == identity)
		{
			return std::format("Steam build {} ({})", build.steam_build_id, identity);
		}
	}
	return std::format("{}, not a known build", identity);
}

std::string reference_text(const Reference* reference, std::span<const core::KnownBuild> known)
{
	if (reference == nullptr)
	{
		return "none";
	}
	return std::format("{} ({}), {} names", core::text::to_utf8(reference->path.filename()),
		describe(reference->build, known), reference->entries.size());
}

std::size_t Counts::failed() const noexcept
{
	return signatures - signatures_found + hooks - hooks_found + names - names_found;
}

Counts count(const core::sig::Report& signatures, const ue::build_check::Result& result)
{
	Counts counts;
	for (const core::sig::Entry& entry : signatures.entries())
	{
		++counts.signatures;
		if (entry.outcome == core::sig::Outcome::found)
		{
			++counts.signatures_found;
		}
	}
	for (const ue::build_check::HookResult& hook : result.hooks)
	{
		++counts.hooks;
		if (hook.status == Status::found)
		{
			++counts.hooks_found;
		}
	}
	for (const ue::build_check::EntryResult& checked : result.entries)
	{
		++counts.names;
		if (checked.status == Status::found)
		{
			++counts.names_found;
		}
	}
	for (const ue::build_check::Asset& asset : result.assets)
	{
		if (asset.loaded)
		{
			++counts.owners_loaded;
		}
		else
		{
			++counts.owners_not_loadable;
		}
	}
	return counts;
}

std::string report_text(
	const Header& header, const core::sig::Report& signatures, const ue::build_check::Result& result)
{
	const Counts counts = count(signatures, result);
	std::string out = "E33AyoOnline build check\n";
	put(out, "Mod: {}\nBuild: {}\nReference: {}\nTook: {} ms\n", header.mod, header.build, header.reference,
		header.took.count());

	put(out, "\nSignatures: {} of {} found\n", counts.signatures_found, counts.signatures);
	for (const core::sig::Entry& entry : signatures.entries())
	{
		const core::sig::Signature& signature = *entry.signature;
		const std::string_view need = signature.need == core::sig::Need::required ? "required" : "optional";
		if (entry.outcome == core::sig::Outcome::found)
		{
			put(out, "  {} ({}): rva 0x{:X}\n", signature.name, need, entry.rva);
			continue;
		}
		put(out, "  {} ({}): {}", signature.name, need, core::sig::to_string(entry.outcome));
		for (std::size_t i = 0; i < entry.hits; ++i)
		{
			put(out, "{} 0x{:X}", i == 0 ? ", hits at" : "", entry.hit_rvas[i]);
		}
		out += '\n';
	}

	out += "\nHooks\n";
	for (const ue::build_check::HookResult& hook : result.hooks)
	{
		if (hook.status != Status::found)
		{
			put(out, "  {}: {}{}\n", to_string(hook.status), core::text::to_utf8(hook.path),
				hook.whole_class ? " (whole class)" : "");
		}
	}
	put(out, "  {} of {} resolved\n", counts.hooks_found, counts.hooks);

	out += "\nNames\n";
	for (const Status status : not_found)
	{
		// Each owner once, in the order first met; an object has none
		std::vector<std::wstring_view> owners;
		std::map<std::wstring_view, std::vector<const Entry*>> by_owner;
		for (const ue::build_check::EntryResult& checked : result.entries)
		{
			if (checked.status == status)
			{
				const auto [found, added] = by_owner.try_emplace(checked.entry.owner);
				if (added)
				{
					owners.push_back(checked.entry.owner);
				}
				found->second.push_back(&checked.entry);
			}
		}
		if (owners.empty())
		{
			continue;
		}
		put(out, "  {}\n", to_string(status));
		for (const std::wstring_view owner : owners)
		{
			if (!owner.empty())
			{
				put(out, "    {}\n", core::text::to_utf8(owner));
			}
			for (const Entry* entry : by_owner[owner])
			{
				put(out, "{}{} {}\n", owner.empty() ? "    " : "      ", to_string(entry->kind),
					core::text::to_utf8(entry->member));
			}
		}
	}
	for (const Kind kind : kinds)
	{
		std::array<std::size_t, 4> per_status{};
		for (const ue::build_check::EntryResult& checked : result.entries)
		{
			if (checked.entry.kind == kind)
			{
				++per_status[static_cast<std::size_t>(checked.status)];
			}
		}
		const std::size_t total = per_status[0] + per_status[1] + per_status[2] + per_status[3];
		if (total == 0)
		{
			continue;
		}
		put(out, "  {}: {} found", to_string(kind), per_status[static_cast<std::size_t>(Status::found)]);
		for (const Status status : not_found)
		{
			if (const std::size_t n = per_status[static_cast<std::size_t>(status)]; n > 0)
			{
				put(out, ", {} {}", n, to_string(status));
			}
		}
		out += '\n';
	}
	put(out, "  {} of {} found\n", counts.names_found, counts.names);

	put(out, "\nOwners loaded: {}\n", counts.owners_loaded);
	for (const ue::build_check::Asset& asset : result.assets)
	{
		if (asset.loaded)
		{
			put(out, "  {}\n", core::text::to_utf8(asset.path));
		}
	}
	put(out, "\nOwners not loadable: {}\n", counts.owners_not_loadable);
	for (const ue::build_check::Asset& asset : result.assets)
	{
		if (!asset.loaded)
		{
			put(out, "  {}: {}\n", core::text::to_utf8(asset.path),
				asset.error.empty() ? std::string_view("the load gave nothing") : std::string_view(asset.error));
		}
	}
	return out;
}

std::wstring report_name(const core::BuildId& build, const core::KnownBuild* known, const core::log::Timestamp& time)
{
	return std::format(L"build-check-{}-{:04}{:02}{:02}-{:02}{:02}{:02}.txt", names::label(build, known), time.year,
		time.month, time.day, time.hour, time.minute, time.second);
}

void install(Context context)
{
	State& s = state();
	std::scoped_lock lock(s.mutex);
	s.context.emplace(std::move(context));
}

View view()
{
	State& s = state();
	View out;
	const Context* context = nullptr;
	{
		std::scoped_lock lock(s.mutex);
		if (!s.context)
		{
			out.refused = "the game's build cannot be identified";
			return out;
		}
		context = &*s.context;
		out.running = s.running;
		if (s.last)
		{
			out.done = true;
			out.reference = s.last->reference;
			out.counts = s.last->counts;
			out.report = s.last->report;
		}
	}
	// The session's own lock is not taken under this one
	if (!out.running)
	{
		out.refused = refusal(*context);
	}
	if (context->journal != nullptr)
	{
		out.journal = core::text::to_utf8(context->journal->path().filename());
		out.journal_entries = context->journal->count();
	}
	return out;
}

void request()
{
	State& s = state();
	std::unique_lock lock(s.mutex);
	if (!s.context || s.running)
	{
		return;
	}
	const Context& context = *s.context;
	lock.unlock();
	if (!refusal(context).empty())
	{
		return;
	}
	lock.lock();
	if (std::exchange(s.running, true))
	{
		return;
	}
	lock.unlock();
	ue::runtime::post_to_game_thread(
		[&context]
		{
			check(context);
		});
}

} // namespace e33::mod::build_check
