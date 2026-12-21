#include "registry.hpp"

#include <e33/core/log.hpp>
#include <e33/net/hash.hpp>

#include <algorithm>
#include <unordered_set>

namespace e33::game
{

Registry::Registry(Alive alive) : m_alive(std::move(alive))
{}

void Registry::level_shown(
	std::uint64_t level, std::string name, const std::vector<Actor>& actors, std::uint64_t walk_us)
{
	if (const auto known = m_levels.find(level); known != m_levels.end())
	{
		remove_level(known);
	}
	Level& entry = m_levels[level];
	entry.name = std::move(name);
	entry.walk_us = walk_us;
	entry.ids.reserve(actors.size());
	static std::unordered_set<NetId, NetIdHash> reported;
	for (const Actor& actor : actors)
	{
		std::vector<Entry>& entries = m_placed[actor.id];
		entries.push_back({ level, actor.ref });
		entry.ids.push_back(actor.id);
		if (entries.size() == 2)
		{
			++m_ambiguous;
		}
		if (entries.size() >= 2)
		{
			++entry.ambiguous;
			if (reported.insert(actor.id).second)
			{
				core::log::warn(
					"replication: two placed actors have the ID {} (level {})", to_string(actor.id), entry.name);
			}
		}
	}
	core::log::debug(
		"replication: level {} shown: {} placed actors in {} us", entry.name, actors.size(), entry.walk_us);
}

void Registry::remove_level(std::map<std::uint64_t, Level>::iterator level)
{
	for (const NetId& id : level->second.ids)
	{
		const auto found = m_placed.find(id);
		if (found == m_placed.end())
		{
			continue;
		}
		std::vector<Entry>& entries = found->second;
		const auto at = std::ranges::find(entries, level->first, &Entry::level);
		if (at == entries.end())
		{
			continue;
		}
		entries.erase(at);
		if (entries.size() == 1)
		{
			--m_ambiguous;
		}
		if (entries.empty())
		{
			m_placed.erase(found);
		}
	}
	m_levels.erase(level);
}

void Registry::level_hidden(std::uint64_t level)
{
	if (const auto known = m_levels.find(level); known != m_levels.end())
	{
		core::log::debug("replication: level {} hidden", known->second.name);
		remove_level(known);
	}
}

void Registry::world_changed()
{
	m_placed.clear();
	m_levels.clear();
	m_ambiguous = 0;
}

void Registry::set_off(std::string reason)
{
	m_off = std::move(reason);
	world_changed();
}

void Registry::bind(NetId id, Ref ref)
{
	m_bound[id] = ref;
}

void Registry::unbind(NetId id)
{
	m_bound.erase(id);
}

Registry::Ref Registry::resolve(NetId id) const
{
	if (id.kind != Kind::placed)
	{
		const auto found = m_bound.find(id);
		return found != m_bound.end() && m_alive(found->second) ? found->second : 0;
	}
	const auto found = m_placed.find(id);
	if (found == m_placed.end())
	{
		return 0;
	}
	Ref live = 0;
	for (const Entry& entry : found->second)
	{
		if (m_alive(entry.ref))
		{
			if (live != 0)
			{
				return 0;
			}
			live = entry.ref;
		}
	}
	return live;
}

std::vector<Registry::LevelDigest> Registry::digests() const
{
	std::vector<LevelDigest> out;
	out.reserve(m_levels.size());
	for (const auto& [id, level] : m_levels)
	{
		std::vector<std::uint64_t> values;
		values.reserve(level.ids.size());
		for (const NetId& actor : level.ids)
		{
			values.push_back(actor.value);
		}
		std::ranges::sort(values);
		net::Hasher hasher;
		for (const std::uint64_t value : values)
		{
			hasher.value(value);
		}
		out.push_back({ id, static_cast<std::uint32_t>(values.size()), hasher.digest() });
	}
	return out;
}

Registry::View Registry::view() const
{
	View view;
	view.levels.reserve(m_levels.size());
	for (const auto& [id, level] : m_levels)
	{
		view.levels.push_back({ id, level.name, level.ids.size(), level.ambiguous, level.walk_us });
		view.placed += level.ids.size();
	}
	view.bound = m_bound.size();
	view.ambiguous = m_ambiguous;
	view.off = m_off;
	return view;
}

} // namespace e33::game
