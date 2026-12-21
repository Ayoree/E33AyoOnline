#pragma once

#include "net_id.hpp"
#include "wire.hpp"

#include <e33/net/session.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace e33::game
{

// What a replicated system implements. Every call comes on the game thread.
class Subsystem
{
public:
	Subsystem() = default;
	Subsystem(const Subsystem&) = delete;
	Subsystem& operator=(const Subsystem&) = delete;
	virtual ~Subsystem() = default;

	[[nodiscard]] virtual std::uint8_t id() const noexcept = 0;
	[[nodiscard]] virtual std::string_view name() const noexcept = 0;

	// A client: one of the host's events, in host order, while it is in the host's game.
	virtual void on_event(const wire::Event&)
	{}
	// The host: a client's request.
	virtual void on_request(net::PlayerId, const wire::Request&)
	{}
	// A request type the host's network thread passes to the other clients as it arrives; asked once, at
	// Replicator::add. Its handling must need no host event emitted after the request reached the host.
	[[nodiscard]] virtual bool forwarded(std::uint8_t) const noexcept
	{
		return false;
	}
	// A client: another client's request of a forwarded type, in arrival order among the host's events.
	virtual void on_forwarded(net::PlayerId, const wire::Request&)
	{}
	// A new entry of a stream this subsystem declared, owned by another player.
	virtual void on_state(NetId, std::uint8_t, std::span<const std::byte>, std::uint64_t)
	{}
	// Every tick while this player replicates: the entries of the streams it owns.
	virtual void write_state(std::vector<wire::StateEntry>&)
	{}
	// The host: whether a stream entry goes to this client now. One held back is not sent, its value kept as that link
	// last sent it (Replicator::forget_sent and forget_received start it over).
	[[nodiscard]] virtual bool sends_to(NetId, std::uint8_t, net::PlayerId) const
	{
		return true;
	}
	// Replication started or stopped, or a client starts over from a snapshot: drop what was known.
	virtual void reset()
	{}
	// The host: a client left the session.
	virtual void player_left(net::PlayerId)
	{}
	// The host: this subsystem's state as the snapshot being made carries it to a joining client.
	virtual void write_cut(std::vector<std::byte>&) const
	{}
	// A client: the state the snapshot carried, after reset().
	virtual void read_cut(std::span<const std::byte>)
	{}
};

} // namespace e33::game
