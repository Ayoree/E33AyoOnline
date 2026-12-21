#include "steam_transport.hpp"

#include "protocol.hpp"

#include <algorithm>

namespace e33::net
{

SteamTransport::SteamTransport(std::shared_ptr<steam::SteamApi> api, std::function<std::uint64_t()> clock)
	: m_api(std::move(api)), m_clock(std::move(clock))
{}

void SteamTransport::send(const Address& to, std::span<const std::byte> data)
{
	if (!to.is_steam() || !m_api->send(to.steam_id, data))
	{
		++m_send_failures;
	}
}

void SteamTransport::receive(std::uint64_t now, DatagramSink sink)
{
	// Steam stamps arrivals on its own microsecond clock; one sample per drain maps them onto ours.
	const std::int64_t offset = static_cast<std::int64_t>(now) - m_api->local_timestamp_us();
	m_api->receive(
		[&](std::uint64_t from, std::span<const std::byte> data, std::int64_t received_us)
		{
			if (data.size() > max_datagram)
			{
				return;
			}
			const std::int64_t arrival
				= std::clamp<std::int64_t>(received_us + offset, 0, static_cast<std::int64_t>(now));
			sink(Address::steam(from), data, static_cast<std::uint64_t>(arrival));
		});
}

std::optional<std::uint64_t> SteamTransport::next_deadline() const
{
	return m_clock() + protocol::steam_poll;
}

std::optional<Path> SteamTransport::path(const Address& peer)
{
	return peer.is_steam() ? m_api->path(peer.steam_id) : std::nullopt;
}

void SteamTransport::forget(const Address& peer)
{
	if (peer.is_steam())
	{
		m_api->close_session(peer.steam_id);
	}
}

} // namespace e33::net
