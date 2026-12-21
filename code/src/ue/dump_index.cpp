#include <e33/core/text.hpp>
#include <e33/ue/dump_index.hpp>

#include <algorithm>
#include <cwctype>
#include <optional>
#include <set>

namespace e33::ue::dump_index
{

namespace
{

using journal::Entry;
using journal::Kind;

std::wstring lower(std::wstring_view text)
{
	std::wstring out(text);
	for (wchar_t& c : out)
	{
		c = static_cast<wchar_t>(std::towlower(c));
	}
	return out;
}

// A name as the dumps write it, lowercase: Dumper-7 keeps only what follows a name's last '/', so a package is its last
// segment and a function "A/DTrails" is "DTrails"
std::wstring dump_name(std::wstring_view name)
{
	const std::size_t slash = name.rfind(L'/');
	return lower(slash == std::wstring_view::npos ? name : name.substr(slash + 1));
}

// A dump path's package, its first segment
std::wstring_view short_name(std::wstring_view path)
{
	return path.substr(0, path.find(L'.'));
}

std::wstring owner_path(const Entry& entry)
{
	return dump_path(entry.kind == Kind::object ? entry.member : entry.owner);
}

std::wstring function_path(const Entry& entry)
{
	return dump_path(entry.owner) + L"." + dump_name(entry.member);
}

struct Line
{
	bool property = false;
	std::string_view type; // the object's class, or the property's
	std::string_view name; // the object's path, or the property's name; either may hold spaces
};

// Dumper-7 uses one space after the address for an object and five for its properties.
std::optional<Line> parse_line(std::string_view line)
{
	const std::size_t brace = line.find("] {0x");
	if (!line.starts_with('[') || brace == std::string_view::npos)
	{
		return std::nullopt;
	}
	const std::size_t close = line.find('}', brace);
	if (close == std::string_view::npos)
	{
		return std::nullopt;
	}
	const std::size_t type = line.find_first_not_of(' ', close + 1);
	if (type == std::string_view::npos || (type - close - 1 != 1 && type - close - 1 != 5))
	{
		return std::nullopt;
	}
	const std::size_t space = line.find(' ', type);
	if (space == std::string_view::npos || space + 1 == line.size())
	{
		return std::nullopt;
	}
	return Line{ type - close - 1 == 5, line.substr(type, space - type), line.substr(space + 1) };
}

} // namespace

std::wstring dump_path(std::wstring_view path)
{
	std::wstring out;
	for (std::size_t start = 0;;)
	{
		const std::size_t end = path.find_first_of(L".:", start);
		out += dump_name(path.substr(start, end - start));
		if (end == std::wstring_view::npos)
		{
			return out;
		}
		out += L'.';
		start = end + 1;
	}
}

Index::Index(std::span<const Entry> entries)
{
	std::set<Entry> seen;
	for (const Entry& entry : entries)
	{
		if (!seen.insert(entry).second)
		{
			continue;
		}
		m_entries.push_back(entry);
		const std::wstring owner = owner_path(entry);
		m_wanted_packages.emplace(short_name(owner));
		m_wanted.insert(owner);
		if (entry.kind == Kind::function)
		{
			m_wanted.insert(function_path(entry));
		}
	}
}

std::vector<BadLine> Index::add(std::string_view text)
{
	std::unordered_map<std::wstring, std::uint32_t> packages; // this dump's Package lines by short name
	std::vector<BadLine> bad;
	bool header = true;
	bool object_above = false;
	std::vector<std::wstring>* properties = nullptr; // the object above's, when it is kept
	std::size_t number = 0;
	for (std::size_t start = 0; start < text.size();)
	{
		const std::size_t end = std::min(text.find('\n', start), text.size());
		std::string_view line = text.substr(start, end - start);
		start = end + 1;
		++number;
		if (line.ends_with('\r'))
		{
			line.remove_suffix(1);
		}
		// The header ("Object dump by Dumper-7", the engine's version, the count) comes before the first object
		if (line.empty() || (header && !line.starts_with('[')))
		{
			continue;
		}
		header = false;
		const std::optional<Line> parsed = parse_line(line);
		if (!parsed || (parsed->property && !object_above))
		{
			// What follows may be an unreadable object's properties: none is taken for the object above's
			properties = nullptr;
			bad.push_back({ number, std::string(line) });
			continue;
		}
		if (parsed->property)
		{
			if (properties != nullptr)
			{
				properties->push_back(lower(core::text::to_wide(parsed->name)));
			}
			continue;
		}
		object_above = true;
		properties = nullptr;
		const std::wstring path = lower(core::text::to_wide(parsed->name));
		if (parsed->type == "Package" && m_wanted_packages.contains(path))
		{
			++packages[path];
		}
		if (m_wanted.contains(path))
		{
			// The map's nodes stay put, and this object's sightings grow only at a later object line
			properties = &m_objects[path].emplace_back(Sighting{ parsed->type.ends_with("Function"), {} }).properties;
		}
	}
	for (const auto& [name, count] : packages)
	{
		bool& shared = m_packages[name];
		shared = shared || count > 1;
	}
	return bad;
}

std::vector<Result> Index::match() const
{
	std::vector<Result> results;
	results.reserve(m_entries.size());
	for (const Entry& entry : m_entries)
	{
		results.push_back({ entry, status_of(entry) });
	}
	return results;
}

Status Index::status_of(const Entry& entry) const
{
	const std::wstring owner = owner_path(entry);
	const auto package = m_packages.find(std::wstring(short_name(owner)));
	if (package != m_packages.end() && package->second)
	{
		// Where one dump has two packages of this short name, an object of this path anywhere could be either's
		return Status::ambiguous;
	}
	const auto seen = m_objects.find(owner);
	if (seen == m_objects.end())
	{
		return package != m_packages.end() ? Status::owner_missing : Status::not_in_dumps;
	}

	if (entry.kind == Kind::object)
	{
		return Status::found;
	}
	if (entry.kind == Kind::function)
	{
		const auto function = m_objects.find(function_path(entry));
		return function != m_objects.end() && std::ranges::any_of(function->second, &Sighting::function)
				   ? Status::found
				   : Status::member_missing;
	}
	const std::wstring member = dump_name(entry.member);
	for (const Sighting& sighting : seen->second)
	{
		for (const std::wstring& property : sighting.properties)
		{
			if (entry.kind == Kind::property ? property == member : property.starts_with(member))
			{
				return Status::found;
			}
		}
	}
	return Status::member_missing;
}

} // namespace e33::ue::dump_index
