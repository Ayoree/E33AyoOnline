#pragma once

#include "net_id.hpp"

#include <e33/net/session.hpp>

#include <map>
#include <vector>

// Who owns what. The host owns every ID by default and a player ID belongs to its player; the table holds the
// exceptions. Only the host changes it; clients mirror it from its events.
namespace e33::game
{

struct Owner
{
	NetId id;
	net::PlayerId player = net::host_player;
	friend bool operator==(const Owner&, const Owner&) = default;
};

class Authority
{
public:
	[[nodiscard]] net::PlayerId owner(NetId id) const;
	[[nodiscard]] bool owns(net::PlayerId player, NetId id) const
	{
		return owner(id) == player;
	}

	// Giving an ID to the host removes its entry.
	void set(NetId id, net::PlayerId player);
	// The IDs `player` owned; they are the host's now.
	[[nodiscard]] std::vector<NetId> release(net::PlayerId player);
	void clear();

	[[nodiscard]] std::vector<Owner> entries() const;
	void load(const std::vector<Owner>& entries);

private:
	std::map<NetId, net::PlayerId> m_owners;
};

} // namespace e33::game
