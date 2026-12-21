#include <e33/ue/journal.hpp>

#include <e33/core/text.hpp>

#include <array>
#include <atomic>
#include <functional>
#include <mutex>
#include <unordered_set>
#include <utility>

namespace e33::ue::journal
{

namespace
{

constexpr std::array<std::string_view, 4> kind_names{ "object", "function", "property", "prefix" };
constexpr std::string_view build_prefix = "build\t";

// What a lookup is known by before any path is made: its owner's weak reference (the object's own for an object),
// its kind and the name it was given
struct KeyView
{
	std::uint64_t owner;
	Kind kind;
	std::wstring_view member;
};

struct Key
{
	std::uint64_t owner;
	Kind kind;
	std::wstring member;

	operator KeyView() const noexcept
	{
		return { owner, kind, member };
	}
};

struct KeyHash
{
	using is_transparent = void;

	std::size_t operator()(KeyView key) const noexcept
	{
		std::size_t hash = std::hash<std::wstring_view>{}(key.member);
		hash ^= std::hash<std::uint64_t>{}(key.owner) + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
		return hash ^ static_cast<std::size_t>(key.kind);
	}
};

struct KeyEqual
{
	using is_transparent = void;

	bool operator()(KeyView a, KeyView b) const noexcept
	{
		return a.owner == b.owner && a.kind == b.kind && a.member == b.member;
	}
};

struct State
{
	std::mutex mutex;
	std::unordered_set<Key, KeyHash, KeyEqual> asked;
	std::unordered_set<std::string> lines; // every entry's text, seeded or recorded
	std::vector<Entry> fresh;
};

State& state()
{
	static auto* const instance = new State;
	return *instance;
}

std::atomic<bool> g_enabled = false;
thread_local int t_paused = 0;

template<typename MakeEntry>
void record(Kind kind, const UObject* key_object, std::wstring_view member, MakeEntry&& make_entry)
{
	// Every struct is in the object array; one without a weak reference would make its path at every lookup
	const std::uint64_t weak = Weak::from(const_cast<UObject*>(key_object)).pack();
	State& journal = state();
	std::scoped_lock lock(journal.mutex);
	if (weak != 0 && journal.asked.contains(KeyView{ weak, kind, member }))
	{
		return;
	}
	Entry entry = make_entry();
	if (journal.lines.insert(to_text(entry)).second)
	{
		journal.fresh.push_back(std::move(entry));
	}
	if (weak != 0)
	{
		journal.asked.insert(Key{ weak, kind, std::wstring(member) });
	}
}

std::vector<std::string_view> split(std::string_view line, char separator)
{
	std::vector<std::string_view> fields;
	std::size_t start = 0;
	for (std::size_t i = 0; i <= line.size(); ++i)
	{
		if (i == line.size() || line[i] == separator)
		{
			fields.push_back(line.substr(start, i - start));
			start = i + 1;
		}
	}
	return fields;
}

} // namespace

std::string to_text(const Entry& entry)
{
	std::string text(kind_names[static_cast<std::size_t>(entry.kind)]);
	if (entry.kind != Kind::object)
	{
		text += '\t';
		text += core::text::to_utf8(entry.owner);
	}
	text += '\t';
	text += core::text::to_utf8(entry.member);
	return text;
}

std::optional<Entry> parse(std::string_view line)
{
	if (line.ends_with('\r'))
	{
		line.remove_suffix(1);
	}
	const std::vector<std::string_view> fields = split(line, '\t');
	Entry entry;
	std::size_t kind = 0;
	while (kind < kind_names.size() && kind_names[kind] != fields[0])
	{
		++kind;
	}
	if (kind == kind_names.size())
	{
		return std::nullopt;
	}
	entry.kind = static_cast<Kind>(kind);
	const std::size_t expected = entry.kind == Kind::object ? 2 : 3;
	if (fields.size() != expected)
	{
		return std::nullopt;
	}
	for (std::size_t i = 1; i < fields.size(); ++i)
	{
		if (fields[i].empty())
		{
			return std::nullopt;
		}
	}
	if (entry.kind != Kind::object)
	{
		entry.owner = core::text::to_wide(fields[1]);
	}
	entry.member = core::text::to_wide(fields.back());
	return entry;
}

std::string build_line(std::string_view build)
{
	return std::string(build_prefix) + std::string(build);
}

Text read_text(std::string_view text)
{
	// A journal copied or edited by hand may begin with a UTF-8 byte order mark (PowerShell 5.1, some editors)
	if (text.starts_with("\xEF\xBB\xBF"))
	{
		text.remove_prefix(3);
	}
	Text read;
	bool first = true;
	for (std::string_view line : split(text, '\n'))
	{
		if (line.ends_with('\r'))
		{
			line.remove_suffix(1);
		}
		if (line.empty())
		{
			continue;
		}
		const bool was_first = std::exchange(first, false);
		if (was_first && line.starts_with(build_prefix) && line.size() > build_prefix.size())
		{
			read.build = std::string(line.substr(build_prefix.size()));
			continue;
		}
		if (std::optional<Entry> entry = parse(line))
		{
			read.entries.push_back(std::move(*entry));
		}
		else
		{
			++read.bad_lines;
		}
	}
	return read;
}

void enable(bool on) noexcept
{
	g_enabled.store(on, std::memory_order_release);
}

bool enabled() noexcept
{
	return g_enabled.load(std::memory_order_acquire);
}

Pause::Pause() noexcept
{
	++t_paused;
}

Pause::~Pause()
{
	--t_paused;
}

void seed(std::span<const Entry> entries)
{
	State& journal = state();
	std::scoped_lock lock(journal.mutex);
	for (const Entry& entry : entries)
	{
		journal.lines.insert(to_text(entry));
	}
}

std::vector<Entry> take_new()
{
	State& journal = state();
	std::scoped_lock lock(journal.mutex);
	return std::exchange(journal.fresh, {});
}

void clear()
{
	State& journal = state();
	std::scoped_lock lock(journal.mutex);
	journal.asked.clear();
	journal.lines.clear();
	journal.fresh.clear();
}

void record_object(const UObject* object)
{
	if (!enabled() || t_paused > 0 || object == nullptr)
	{
		return;
	}
	record(Kind::object, object, {},
		[&]
		{
			return Entry{ Kind::object, {}, objects::path_of(object) };
		});
}

void record_member(Kind kind, const UStruct* owner, std::wstring_view member)
{
	if (!enabled() || t_paused > 0 || owner == nullptr)
	{
		return;
	}
	const auto* owner_object = reinterpret_cast<const UObject*>(owner);
	record(kind, owner_object, member,
		[&]
		{
			return Entry{ kind, objects::path_of(owner_object), std::wstring(member) };
		});
}

} // namespace e33::ue::journal
