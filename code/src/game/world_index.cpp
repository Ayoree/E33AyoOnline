#include "world_index.hpp"

namespace e33::game
{

WorldIndex::WorldIndex(Alive alive) : m_alive(std::move(alive))
{}

void WorldIndex::record(Container container, std::uint64_t key, Object object)
{
	if (object.ref != 0)
	{
		m_objects[{ container, key }] = object;
	}
}

std::optional<WorldIndex::Object> WorldIndex::find(Container container, std::uint64_t key)
{
	const auto found = m_objects.find({ container, key });
	if (found == m_objects.end())
	{
		return std::nullopt;
	}
	if (!m_alive(found->second.ref))
	{
		m_objects.erase(found);
		return std::nullopt;
	}
	return found->second;
}

void WorldIndex::prune()
{
	std::erase_if(m_objects,
		[&](const auto& entry)
		{
			return !m_alive(entry.second.ref);
		});
}

std::string_view to_string(WorldIndex::Kind kind) noexcept
{
	switch (kind)
	{
		case WorldIndex::Kind::old_base:
			return "interaction object";
		case WorldIndex::Kind::interaction:
			return "interaction component";
		case WorldIndex::Kind::level_sequence:
			return "level sequence";
		case WorldIndex::Kind::gpe:
			return "gameplay element";
		case WorldIndex::Kind::destructible:
			return "destructible";
		case WorldIndex::Kind::flip_flop:
			return "flip-flop";
		case WorldIndex::Kind::platform:
			return "moving platform";
		case WorldIndex::Kind::enviro:
			return "breakable";
	}
	return "unknown";
}

AppliedMoves::AppliedMoves(WorldIndex::Alive alive) : m_alive(std::move(alive))
{}

void AppliedMoves::begun(Ref platform)
{
	if (platform != 0)
	{
		m_platforms[platform].begun = true;
	}
}

void AppliedMoves::started(Ref platform, bool applied)
{
	if (applied && platform != 0)
	{
		m_platforms[platform].applied = true;
		return;
	}
	const auto found = m_platforms.find(platform);
	if (found == m_platforms.end())
	{
		return;
	}
	found->second.applied = false;
	if (!found->second.begun)
	{
		m_platforms.erase(found);
	}
}

bool AppliedMoves::ended(Ref platform)
{
	const auto found = m_platforms.find(platform);
	if (found == m_platforms.end())
	{
		return false;
	}
	const bool applied = found->second.applied && !found->second.begun;
	m_platforms.erase(found);
	return applied;
}

void AppliedMoves::prune()
{
	std::erase_if(m_platforms,
		[&](const auto& entry)
		{
			return !m_alive(entry.first);
		});
}

} // namespace e33::game
