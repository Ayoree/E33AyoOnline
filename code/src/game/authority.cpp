#include "authority.hpp"

namespace e33::game
{

net::PlayerId Authority::owner(NetId id) const
{
	if (id.kind == Kind::player)
	{
		return static_cast<net::PlayerId>(id.value);
	}
	const auto found = m_owners.find(id);
	return found != m_owners.end() ? found->second : net::host_player;
}

void Authority::set(NetId id, net::PlayerId player)
{
	if (player == net::host_player)
	{
		m_owners.erase(id);
	}
	else
	{
		m_owners[id] = player;
	}
}

std::vector<NetId> Authority::release(net::PlayerId player)
{
	std::vector<NetId> released;
	for (auto it = m_owners.begin(); it != m_owners.end();)
	{
		if (it->second == player)
		{
			released.push_back(it->first);
			it = m_owners.erase(it);
		}
		else
		{
			++it;
		}
	}
	return released;
}

void Authority::clear()
{
	m_owners.clear();
}

std::vector<Owner> Authority::entries() const
{
	std::vector<Owner> out;
	out.reserve(m_owners.size());
	for (const auto& [id, player] : m_owners)
	{
		out.push_back({ id, player });
	}
	return out;
}

void Authority::load(const std::vector<Owner>& entries)
{
	m_owners.clear();
	for (const Owner& entry : entries)
	{
		set(entry.id, entry.player);
	}
}

} // namespace e33::game
