#include "session_core.hpp"

#include <e33/core/log.hpp>
#include <e33/net/hash.hpp>
#include <e33/net/player_name.hpp>

#include <algorithm>
#include <format>
#include <limits>

namespace e33::net
{

namespace
{

using namespace protocol;

constexpr std::uint64_t never = std::numeric_limits<std::uint64_t>::max();

ChannelId wire_channel(Channel channel) noexcept
{
	return channel == Channel::reliable ? ChannelId::reliable : ChannelId::state;
}

DisconnectReason wire_reason(EndReason reason) noexcept
{
	switch (reason)
	{
		case EndReason::protocol_error:
			return DisconnectReason::protocol_error;
		case EndReason::receive_overflow:
			return DisconnectReason::receive_overflow;
		case EndReason::timeout:
			return DisconnectReason::timeout;
		case EndReason::no_free_character:
			return DisconnectReason::no_free_character;
		default:
			return DisconnectReason::left;
	}
}

std::string mismatch(std::string_view local, std::string_view host)
{
	return std::format("you {}, host {}", local, host);
}

// Text the other side sent that is not a name (the host's versions in a reject) reaches our log and window:
// printable ASCII only, so it cannot break a log line or hide text.
std::string printable(std::string_view text)
{
	std::string out;
	for (const char c : text)
	{
		if (c >= 0x20 && c <= 0x7E)
		{
			out.push_back(c);
		}
	}
	return out;
}

std::string_view path_text(const Path& path) noexcept
{
	return path.relayed ? "relayed" : "direct";
}

} // namespace

std::string_view to_string(EndReason reason) noexcept
{
	switch (reason)
	{
		case EndReason::none:
			return "none";
		case EndReason::left:
			return "left";
		case EndReason::host_closed:
			return "host_closed";
		case EndReason::timeout:
			return "timeout";
		case EndReason::unreachable:
			return "unreachable";
		case EndReason::address_invalid:
			return "address_invalid";
		case EndReason::address_not_found:
			return "address_not_found";
		case EndReason::bind_failed:
			return "bind_failed";
		case EndReason::rejected_protocol:
			return "rejected_protocol";
		case EndReason::rejected_mod_version:
			return "rejected_mod_version";
		case EndReason::rejected_game_build:
			return "rejected_game_build";
		case EndReason::rejected_full:
			return "rejected_full";
		case EndReason::protocol_error:
			return "protocol_error";
		case EndReason::receive_overflow:
			return "receive_overflow";
		case EndReason::declined:
			return "declined";
		case EndReason::host_busy:
			return "host_busy";
		case EndReason::no_free_character:
			return "no_free_character";
		case EndReason::steam_unavailable:
			return "steam_unavailable";
		case EndReason::lobby_create_failed:
			return "lobby_create_failed";
		case EndReason::lobby_join_failed:
			return "lobby_join_failed";
		case EndReason::reconnect_failed:
			return "reconnect_failed";
	}
	return "?";
}

std::string_view to_string(Status status) noexcept
{
	switch (status)
	{
		case Status::idle:
			return "idle";
		case Status::resolving:
			return "resolving";
		case Status::connecting:
			return "connecting";
		case Status::awaiting_approval:
			return "awaiting_approval";
		case Status::connected:
			return "connected";
		case Status::reconnecting:
			return "reconnecting";
		case Status::hosting:
			return "hosting";
		case Status::ended:
			return "ended";
	}
	return "?";
}

std::uint16_t protocol_version() noexcept
{
	return protocol::version;
}

namespace
{

// A name from Steam (a friend, a lobby owner) for the view and the log; empty stays empty.
std::string clean_steam_name(std::string_view name)
{
	return name.empty() ? std::string() : clean_player_name(name);
}

} // namespace

SessionCore::SessionCore(Identity identity, Options options, Environment environment)
	: m_identity(std::move(identity)), m_options(options), m_env(std::move(environment))
{
	m_view = build_view();
}

SessionCore::~SessionCore() = default;

std::string SessionCore::local_name() const
{
	return clean_player_name(m_identity.player_name ? m_identity.player_name() : std::string());
}

// ---------------------------------------------------------------------------------------------------------------
// Commands

bool SessionCore::active() const noexcept
{
	return m_status == Status::hosting || m_status == Status::connected || m_status == Status::connecting
		   || m_status == Status::awaiting_approval || m_status == Status::resolving
		   || m_status == Status::reconnecting;
}

void SessionCore::begin(std::uint64_t now)
{
	if (active())
	{
		end(EndReason::left, {}, now);
	}
	m_end_reason = EndReason::none;
	m_end_detail.clear();
	m_waiting_lobby = 0;
	m_name = local_name();
}

void SessionCore::host(std::uint16_t port, std::uint64_t now)
{
	begin(now);
	std::erase_if(m_lingering,
		[&](const Lingering& lingering)
		{
			return lingering.transport->local_port() == port;
		});

	auto transport = m_env.open_transport(port);
	if (!transport)
	{
		core::log::warn("net: cannot host: {}", transport.error());
		end(EndReason::bind_failed, transport.error(), now);
		publish_if_dirty();
		return;
	}
	start_hosting(std::move(*transport), TransportKind::ip, now);
	core::log::info("net: hosting on UDP port {}", m_port);

	if (m_env.start_public_ip_lookup)
	{
		m_public_ip.state = PublicIp::State::pending;
		m_public_ip_deadline = now + public_ip_timeout;
		m_env.start_public_ip_lookup(++m_public_ip_generation);
	}
	publish_clock();
	publish_if_dirty();
}

void SessionCore::host_steam(std::uint64_t now)
{
	begin(now);
	if (m_steam.state != SteamState::State::ready || !m_env.open_steam_transport || !m_env.create_lobby)
	{
		end(EndReason::steam_unavailable, m_steam.reason.empty() ? "Steam is not ready yet" : m_steam.reason, now);
		publish_if_dirty();
		return;
	}
	auto transport = open_for(Address::steam(0));
	if (!transport)
	{
		core::log::warn("net: cannot host on Steam: {}", transport.error());
		end(EndReason::steam_unavailable, transport.error(), now);
		publish_if_dirty();
		return;
	}
	start_hosting(std::move(*transport), TransportKind::steam, now);
	core::log::info("net: hosting on Steam");
	m_lobby_state = SteamLobby::State::pending;
	m_env.create_lobby(++m_lobby_generation, m_options.max_players);
	publish_clock();
	publish_if_dirty();
}

void SessionCore::start_hosting(std::unique_ptr<Transport> transport, TransportKind kind, std::uint64_t now)
{
	m_transport = std::move(transport);
	m_kind = kind;
	m_role = Role::host;
	m_port = m_transport->local_port();
	m_secret[0] = m_env.random();
	m_secret[1] = m_env.random();
	m_session_id = m_env.random();
	m_host_start = now;
	m_next_roster_stats = now + roster_stats_interval;
	m_clients.clear();
	m_requests.clear();
	m_declined.clear();
	m_forget.clear();
	m_kept.clear();
	m_public_ip = {};
	set_status(Status::hosting, now);
}

std::expected<std::unique_ptr<Transport>, std::string> SessionCore::open_for(const Address& address)
{
	if (!address.is_steam())
	{
		return m_env.open_transport(0);
	}
	if (!m_env.open_steam_transport)
	{
		return std::unexpected(std::string("Steam is not available"));
	}
	// A retired Steam transport would read the new session's messages: they share the channel.
	std::erase_if(m_lingering,
		[](const Lingering& lingering)
		{
			return lingering.kind == TransportKind::steam;
		});
	return m_env.open_steam_transport();
}

void SessionCore::join(const std::string& address, std::uint64_t now)
{
	begin(now);
	m_role = Role::client;

	const auto parsed = parse_host_port(address, default_port);
	if (!parsed)
	{
		core::log::warn("net: cannot join '{}': {}", address, parsed.error());
		end(EndReason::address_invalid, parsed.error(), now);
		publish_if_dirty();
		return;
	}
	core::log::info("net: joining {}", address);
	m_host_label = address;
	if (const auto literal = parse_ip(parsed->host, parsed->port))
	{
		connect_to(*literal, literal->to_string(), now);
	}
	else if (m_env.resolver != nullptr)
	{
		m_kind = TransportKind::ip;
		m_env.resolver->start(parsed->host, parsed->port);
		m_handshake_started = now;
		set_status(Status::resolving, now);
	}
	else
	{
		end(EndReason::address_not_found, "name lookup is not available", now);
	}
	publish_if_dirty();
}

void SessionCore::join_steam_lobby(std::uint64_t lobby, std::uint64_t now)
{
	std::string from = std::move(m_join_from);
	begin(now);
	if (m_steam.state == SteamState::State::waiting)
	{
		m_waiting_lobby = lobby;
		core::log::info("net: joining Steam lobby {} once Steam is ready", lobby);
		return;
	}
	if (m_steam.state != SteamState::State::ready || !m_env.join_lobby)
	{
		end(EndReason::steam_unavailable, m_steam.reason, now);
		publish_if_dirty();
		return;
	}
	core::log::info("net: joining Steam lobby {}", lobby);
	m_role = Role::client;
	m_kind = TransportKind::steam;
	m_lobby_state = SteamLobby::State::pending;
	m_host_label = from.empty() ? std::string("a friend") : clean_steam_name(from);
	m_handshake_started = now;
	set_status(Status::resolving, now);
	m_env.join_lobby(++m_lobby_generation, lobby);
	publish_if_dirty();
}

void SessionCore::connect_to(const Address& address, std::string label, std::uint64_t now)
{
	auto transport = open_for(address);
	if (!transport)
	{
		end(address.is_steam() ? EndReason::steam_unavailable : EndReason::bind_failed, transport.error(), now);
		return;
	}
	m_transport = std::move(*transport);
	m_kind = address.is_steam() ? TransportKind::steam : TransportKind::ip;
	m_host_address = address;
	m_host_label = std::move(label);
	m_client_nonce = m_env.random();
	m_cookie = 0;
	m_phase = Phase::requesting;
	m_handshake_started = now;
	m_host.reset();
	m_roster.clear();
	m_roster_current = false;
	m_roster_stats.clear();
	m_clock.reset();
	m_rejoin_token = 0;
	m_session_id = 0;
	m_reconnect_started = 0;
	m_reconnect_until = 0;
	m_reconnect_attempt = 0;
	set_status(Status::connecting, now);
	send_handshake(now);
}

void SessionCore::leave(std::uint64_t now)
{
	m_waiting_lobby = 0;
	if (!active())
	{
		return;
	}
	end(EndReason::left, {}, now);
	publish_if_dirty();
}

void SessionCore::invite_friends()
{
	if (m_role == Role::host && m_kind == TransportKind::steam && m_lobby_state == SteamLobby::State::ready
		&& m_env.invite_friends)
	{
		m_env.invite_friends(m_lobby);
	}
}

bool SessionCore::accept(std::uint32_t request, std::uint64_t now)
{
	const auto it = std::ranges::find(m_requests, request, &JoinRequest::id);
	if (m_status != Status::hosting || it == m_requests.end() || full())
	{
		return false;
	}
	const JoinRequest accepted = *it;
	m_requests.erase(it);
	core::log::info("net: join request from '{}' accepted", accepted.name);
	admit(accepted.address, accepted.client_nonce, accepted.name, now);
	publish_if_dirty();
	return true;
}

void SessionCore::decline(std::uint32_t request, EndReason reason, std::uint64_t now)
{
	const auto it = std::ranges::find(m_requests, request, &JoinRequest::id);
	if (m_status != Status::hosting || it == m_requests.end())
	{
		return;
	}
	const JoinRequest declined = *it;
	m_requests.erase(it);
	const RejectReason wire
		= reason == EndReason::no_free_character ? RejectReason::no_free_character : RejectReason::declined;
	core::log::info("net: join request from '{}' declined ({})", declined.name, to_string(reason));
	send_reject_copies(declined.address, declined.client_nonce, wire);
	m_declined.push_back(Declined{ declined.address, declined.client_nonce, now + declined_memory, wire });
	if (declined.address.is_steam())
	{
		m_forget.push_back(Forget{ declined.address, now + declined_memory });
	}
	m_dirty = true;
	publish_if_dirty();
}

bool SessionCore::send(PlayerId to, Channel channel, std::span<const std::byte> data, std::uint64_t now)
{
	static_cast<void>(now);
	if (m_status == Status::connected && m_host)
	{
		return m_host->connection->queue(wire_channel(channel), data);
	}
	if (m_status != Status::hosting)
	{
		return false;
	}
	bool ok = true;
	for (Peer& peer : m_clients)
	{
		if (to == to_all || to == peer.id)
		{
			ok = peer.connection->queue(wire_channel(channel), data) && ok;
		}
	}
	return ok;
}

void SessionCore::set_forward(Forward forward)
{
	m_forward = std::move(forward);
}

bool SessionCore::send_blob(
	PlayerId to, BlobId id, std::uint32_t tag, std::shared_ptr<const std::vector<std::byte>> data, std::uint64_t now)
{
	static_cast<void>(now);
	if (data->size() > max_blob)
	{
		return false;
	}
	const auto add = [&](Peer& peer)
	{
		auto done = std::make_shared<std::atomic<std::uint64_t>>(0);
		m_blobs.push_back(BlobView{ .id = id, .peer = peer.id, .outgoing = true, .total = data->size(), .done = done });
		peer.blobs_out.add(id, tag, data, done);
		m_dirty = true;
	};
	if (m_status == Status::connected && m_host)
	{
		add(*m_host);
	}
	else if (m_status == Status::hosting)
	{
		for (Peer& peer : m_clients)
		{
			if (to == to_all || to == peer.id)
			{
				add(peer);
			}
		}
	}
	else
	{
		return false;
	}
	publish_if_dirty();
	return true;
}

void SessionCore::on_public_ip(std::uint64_t generation, PublicIpResult address, std::uint64_t now)
{
	static_cast<void>(now);
	if (m_role != Role::host || generation != m_public_ip_generation || m_public_ip.state != PublicIp::State::pending)
	{
		return;
	}
	if (address)
	{
		m_public_ip = PublicIp{ PublicIp::State::found, address->address, address->service };
		core::log::info("net: public IP {} ({})", address->address, address->service);
	}
	else
	{
		m_public_ip = PublicIp{ PublicIp::State::failed, {}, {} };
		core::log::warn("net: public IP lookup failed ({}), showing the LAN addresses", address.error());
	}
	m_dirty = true;
	publish_if_dirty();
}

// ---------------------------------------------------------------------------------------------------------------
// Steam

void SessionCore::on_steam_state(SteamState state, std::uint64_t now)
{
	m_steam = std::move(state);
	m_dirty = true;
	if (m_waiting_lobby != 0 && m_steam.state != SteamState::State::waiting)
	{
		const std::uint64_t lobby = m_waiting_lobby;
		m_waiting_lobby = 0;
		join_steam_lobby(lobby, now);
	}
	publish_if_dirty();
}

void SessionCore::on_lobby_created(
	std::uint64_t generation, std::expected<std::uint64_t, std::string> lobby, std::uint64_t now)
{
	if (generation != m_lobby_generation || m_role != Role::host || m_kind != TransportKind::steam
		|| m_lobby_state != SteamLobby::State::pending)
	{
		if (lobby && m_env.leave_lobby)
		{
			m_env.leave_lobby(*lobby); // a lobby the session no longer wants
		}
		return;
	}
	if (!lobby)
	{
		core::log::warn("net: Steam lobby failed: {}", lobby.error());
		end(EndReason::lobby_create_failed, lobby.error(), now);
		publish_if_dirty();
		return;
	}
	m_lobby = *lobby;
	m_lobby_state = SteamLobby::State::ready;
	core::log::info("net: Steam lobby {} ready", m_lobby);
	m_dirty = true;
	publish_if_dirty();
}

void SessionCore::on_lobby_entered(
	std::uint64_t generation, std::expected<LobbyEntered, LobbyJoinError> result, std::uint64_t now)
{
	if (generation != m_lobby_generation || m_role != Role::client || m_status != Status::resolving
		|| m_kind != TransportKind::steam)
	{
		if (result && m_env.leave_lobby)
		{
			m_env.leave_lobby(result->lobby);
		}
		return;
	}
	if (!result)
	{
		core::log::warn("net: cannot join the Steam lobby: {}", result.error().detail);
		end(result.error().full ? EndReason::rejected_full : EndReason::lobby_join_failed, result.error().detail, now);
		publish_if_dirty();
		return;
	}
	m_lobby = result->lobby;
	m_lobby_state = SteamLobby::State::ready;
	if (!result->ours)
	{
		core::log::warn("net: Steam lobby {} is not a co-op session", m_lobby);
		end(EndReason::lobby_join_failed, "not a co-op session", now);
		publish_if_dirty();
		return;
	}
	const std::string owner = clean_steam_name(result->owner_name);
	core::log::info("net: entered Steam lobby {}, host '{}'", m_lobby, owner);
	connect_to(Address::steam(result->owner), owner.empty() ? m_host_label : owner, now);
	publish_if_dirty();
}

void SessionCore::on_lobby_members(std::uint64_t lobby, std::vector<std::uint64_t> members)
{
	if (lobby == m_lobby)
	{
		m_lobby_members = std::move(members);
	}
}

void SessionCore::on_steam_join_request(std::uint64_t lobby, std::string from, std::uint64_t now)
{
	from = clean_steam_name(from);
	core::log::info("net: Steam join request for lobby {} from '{}'", lobby, from);
	if (active())
	{
		core::log::info("net: Steam join request ignored: already in a session");
		return;
	}
	m_join_from = std::move(from);
	join_steam_lobby(lobby, now);
}

void SessionCore::on_steam_user(std::uint64_t steam_id, std::string name, bool is_friend)
{
	for (JoinRequest& request : m_requests)
	{
		if (request.address.is_steam() && request.address.steam_id == steam_id)
		{
			request.steam_name = clean_steam_name(name);
			request.on_friends_list = is_friend;
			m_dirty = true;
		}
	}
	publish_if_dirty();
}

// ---------------------------------------------------------------------------------------------------------------
// Datagrams

void SessionCore::receive(std::uint64_t now)
{
	m_wake = now;
	if (m_transport)
	{
		// The handler may end the session and move the transport away; the sink checks for that.
		Transport* const transport = m_transport.get();
		transport->receive(now,
			[&](const Address& from, std::span<const std::byte> data, std::uint64_t arrival)
			{
				if (m_transport.get() == transport)
				{
					on_datagram(from, data, std::min(arrival, now));
				}
			});
	}
	for (Lingering& lingering : m_lingering)
	{
		lingering.transport->receive(now, [](const Address&, std::span<const std::byte>, std::uint64_t) {});
	}
	check_overflow(now);
	publish_if_dirty();
}

void SessionCore::on_datagram(const Address& from, std::span<const std::byte> data, std::uint64_t now)
{
	Reader reader(data);
	const auto header = read_header(reader);
	if (!header)
	{
		return;
	}
	if (m_role == Role::host && m_status == Status::hosting)
	{
		host_datagram(from, *header, reader, data.size(), now);
	}
	else if (m_role == Role::client
			 && (m_status == Status::connecting || m_status == Status::awaiting_approval
				 || m_status == Status::connected || m_status == Status::reconnecting))
	{
		client_datagram(from, *header, reader, data.size(), now);
	}
}

void SessionCore::host_datagram(
	const Address& from, const Header& header, Reader& reader, std::size_t size, std::uint64_t now)
{
	if (header.type == PacketType::connect_request)
	{
		host_connect_request(from, header, reader, now);
		return;
	}
	if (header.version != version)
	{
		return;
	}
	switch (header.type)
	{
		case PacketType::challenge_reply:
			host_challenge_reply(from, reader, now);
			return;

		case PacketType::payload:
		{
			PayloadHeader payload;
			Peer* peer = client_at(from);
			if (!serialize(reader, payload) || peer == nullptr || payload.connection_id != peer->connection->id())
			{
				return;
			}
			bool delivered = true;
			const bool ok = peer->connection->on_packet(payload, reader, size, now,
				[&](ChannelId channel, std::span<const std::byte> message)
				{
					delivered = delivered && host_deliver(*peer, channel, message, now);
				});
			if (!ok || !delivered)
			{
				remove_client(peer->id, EndReason::protocol_error, true, now);
			}
			return;
		}

		case PacketType::disconnect:
		{
			Disconnect message;
			Peer* peer = client_at(from);
			if (serialize(reader, message) && peer != nullptr && message.connection_id == peer->connection->id())
			{
				remove_client(peer->id, to_end_reason(message.reason), false, now);
			}
			return;
		}

		default:
			return;
	}
}

bool SessionCore::admissible(const Address& from) const noexcept
{
	// Over Steam only members of our lobby and the accounts whose place we keep get an answer; the dispatch thread
	// only gives them a session at all.
	return !from.is_steam() || std::ranges::contains(m_lobby_members, from.steam_id)
		   || std::ranges::contains(m_kept, from, &Kept::address);
}

void SessionCore::host_connect_request(const Address& from, const Header& header, Reader& reader, std::uint64_t now)
{
	if (!admissible(from))
	{
		return;
	}
	ConnectRequest request;
	if (header.version != version)
	{
		// The connect_request fields are frozen: the nonce can be read whatever the version.
		reader.u64(request.client_nonce);
		send_reject(from, request.client_nonce, RejectReason::protocol);
		return;
	}
	if (!serialize(reader, request))
	{
		return;
	}
	if (Peer* existing = client_at(from))
	{
		if (existing->client_nonce == request.client_nonce)
		{
			send_accept(*existing);
			return;
		}
		// The same address with a new nonce: that client restarted. Its old link is gone.
		remove_client(existing->id, EndReason::timeout, false, now);
	}
	if (request.mod_version != m_identity.mod_version)
	{
		send_reject(from, request.client_nonce, RejectReason::mod_version);
		return;
	}
	if (request.game_build != m_identity.game_build)
	{
		send_reject(from, request.client_nonce, RejectReason::game_build);
		return;
	}
	// A kept place's owner may be the one asking: its token comes only in the challenge reply
	if (full() && m_kept.empty())
	{
		send_reject(from, request.client_nonce, RejectReason::full);
		return;
	}
	const Challenge challenge{ request.client_nonce, cookie(from, request.client_nonce, now / cookie_epoch) };
	m_transport->send(from, encode(PacketType::challenge, challenge));
}

void SessionCore::host_challenge_reply(const Address& from, Reader& reader, std::uint64_t now)
{
	ChallengeReply reply;
	if (!admissible(from) || !serialize(reader, reply))
	{
		return;
	}
	if (Peer* existing = client_at(from))
	{
		if (existing->client_nonce == reply.client_nonce)
		{
			send_accept(*existing);
		}
		return;
	}
	if (const auto declined = std::ranges::find_if(m_declined,
			[&](const Declined& entry)
			{
				return entry.address == from && entry.client_nonce == reply.client_nonce;
			});
		declined != m_declined.end())
	{
		send_reject(from, reply.client_nonce, declined->reason);
		return;
	}
	auto request = std::ranges::find(m_requests, from, &JoinRequest::address);
	if (request != m_requests.end() && request->client_nonce == reply.client_nonce)
	{
		// The cookie was checked when the request was made; it may have gone stale since.
		request->last_seen = now;
		m_transport->send(from, encode(PacketType::pending, Pending{ reply.client_nonce }));
		return;
	}

	const std::uint64_t epoch = now / cookie_epoch;
	if (reply.cookie != cookie(from, reply.client_nonce, epoch)
		&& (epoch == 0 || reply.cookie != cookie(from, reply.client_nonce, epoch - 1)))
	{
		return;
	}
	if (reply.rejoin_token != 0 && rejoin(from, reply.client_nonce, reply.rejoin_token, now))
	{
		return;
	}
	// Over Steam the account is the player: joining without its place's token, it started its game again
	if (const auto place = std::ranges::find(m_kept, from, &Kept::address); from.is_steam() && place != m_kept.end())
	{
		core::log::info(
			"net: player {} '{}' joins again without its token; their place is dropped", place->id, place->name);
		m_kept.erase(place);
		broadcast_roster();
		m_dirty = true;
	}
	if (full())
	{
		send_reject(from, reply.client_nonce, RejectReason::full);
		return;
	}
	if (!m_options.join_approval)
	{
		admit(from, reply.client_nonce, reply.player_name, now);
		return;
	}
	if (request != m_requests.end())
	{
		m_requests.erase(request); // a new nonce from the same address: that client restarted its join
	}
	else if (m_requests.size() >= max_join_requests
			 || (!from.is_steam()
				 && std::ranges::count_if(m_requests,
						[&](const JoinRequest& waiting)
						{
							return !waiting.address.is_steam() && waiting.address.ip == from.ip;
						})
						>= static_cast<std::ptrdiff_t>(max_requests_per_ip)))
	{
		// One IP with many ports would otherwise fill every slot; a SteamID is one user already.
		send_reject(from, reply.client_nonce, RejectReason::busy);
		return;
	}
	JoinRequest added;
	added.id = m_next_request++;
	added.address = from;
	added.client_nonce = reply.client_nonce;
	added.name = clean_player_name(reply.player_name);
	added.since = now;
	added.last_seen = now;
	m_requests.push_back(added);
	m_transport->send(from, encode(PacketType::pending, Pending{ reply.client_nonce }));
	core::log::info("net: join request from '{}' ({})", added.name, from.to_string());
	if (from.is_steam() && m_env.look_up_user)
	{
		m_env.look_up_user(from.steam_id);
	}
	m_dirty = true;
}

bool SessionCore::rejoin(const Address& from, std::uint64_t client_nonce, std::uint64_t token, std::uint64_t now)
{
	// Its link has not timed out here yet, but the client lost the host: that link is the dead one
	if (const auto live = std::ranges::find(m_clients, token, &Peer::rejoin_token); live != m_clients.end())
	{
		if (from.is_steam() && live->address != from)
		{
			return false;
		}
		remove_client(live->id, EndReason::timeout, false, now);
	}
	// Over Steam the account is the player: a token from another one is not its place
	const auto kept = std::ranges::find(m_kept, token, &Kept::token);
	if (kept == m_kept.end() || (from.is_steam() && kept->address != from))
	{
		return false;
	}
	const Kept place = *kept;
	m_kept.erase(kept);
	admit(from, client_nonce, place.name, now, &place);
	return true;
}

SessionCore::Peer& SessionCore::admit(
	const Address& from, std::uint64_t client_nonce, const std::string& name, std::uint64_t now, const Kept* kept)
{
	PlayerId id = 1;
	if (kept != nullptr)
	{
		id = kept->id;
	}
	else
	{
		while (std::ranges::contains(m_clients, id, &Peer::id) || std::ranges::contains(m_kept, id, &Kept::id))
		{
			++id;
		}
	}
	std::uint32_t connection_id = 0;
	while (connection_id == 0)
	{
		connection_id = static_cast<std::uint32_t>(m_env.random());
	}
	std::uint64_t token = 0;
	while (token == 0)
	{
		token = m_env.random();
	}

	// Names are the player's own words: two players may pick one name, or the host's.
	std::vector<std::string> taken{ m_name };
	for (const Peer& other : m_clients)
	{
		taken.push_back(other.name);
	}
	for (const Kept& other : m_kept)
	{
		taken.push_back(other.name);
	}
	Peer peer;
	peer.address = from;
	peer.id = id;
	peer.name = unique_player_name(clean_player_name(name), taken);
	peer.client_nonce = client_nonce;
	peer.rejoin_token = token;
	peer.connection = std::make_unique<Connection>(connection_id, now);
	m_clients.push_back(std::move(peer));
	Peer& added = m_clients.back();
	send_accept(added);
	if (kept != nullptr)
	{
		core::log::info("net: player {} '{}' is back from {}", added.id, added.name, from.to_string());
	}
	else if (from.is_steam())
	{
		core::log::info("net: player {} '{}' joined over Steam ({})", added.id, added.name, from.steam_id);
	}
	else
	{
		core::log::info("net: player {} '{}' joined from {}", added.id, added.name, from.to_string());
	}
	broadcast_roster();
	emit(PlayerJoined{ added.id, added.name, kept != nullptr });
	m_dirty = true;
	return added;
}

bool SessionCore::host_deliver(Peer& peer, ChannelId channel, std::span<const std::byte> data, std::uint64_t now)
{
	switch (channel)
	{
		case ChannelId::ping:
		{
			Reader reader(data);
			PingKind kind{};
			std::uint64_t t0 = 0;
			if (!reader.enumeration(kind) || kind != PingKind::ping || !reader.u64(t0))
			{
				return false;
			}
			// t1 is when the ping arrived, t2 when the pong goes out: the client takes the time between as ours.
			std::vector<std::byte> pong;
			Writer writer(pong);
			writer.enumeration(PingKind::pong);
			writer.u64(t0);
			writer.u64(host_time(now));
			writer.u64(host_time(std::max(m_wake, now)));
			peer.connection->queue(ChannelId::ping, pong);
			return true;
		}
		case ChannelId::reliable:
			forward(peer.id, data);
			[[fallthrough]];
		case ChannelId::state:
			emit(MessageEvent{ peer.id, channel == ChannelId::reliable ? Channel::reliable : Channel::state,
				std::vector<std::byte>(data.begin(), data.end()) });
			return true;
		case ChannelId::blob:
			return deliver_blob(peer, data);
		case ChannelId::control:
			break;
	}
	return false; // clients send nothing on the control channel
}

void SessionCore::forward(PlayerId from, std::span<const std::byte> data)
{
	if (!m_forward)
	{
		return;
	}
	const std::vector<std::byte> forwarded = m_forward(from, data);
	if (forwarded.empty())
	{
		return;
	}
	if (forwarded.size() > protocol::max_reliable_message)
	{
		core::log::warn(
			"net: player {}'s message forwarded as {} bytes, over the limit; not sent", from, forwarded.size());
		return;
	}
	for (Peer& peer : m_clients)
	{
		if (peer.id != from && !peer.connection->queue(ChannelId::reliable, forwarded))
		{
			core::log::warn(
				"net: player {}'s message was not forwarded to player {} (its send queue is full)", from, peer.id);
		}
	}
}

void SessionCore::send_reject(const Address& to, std::uint64_t nonce, RejectReason reason)
{
	Reject reject{ nonce, reason, version, m_identity.mod_version, m_identity.game_build };
	m_transport->send(to, encode(PacketType::reject, reject));
}

void SessionCore::send_reject_copies(const Address& to, std::uint64_t nonce, RejectReason reason)
{
	for (int copy = 0; copy < disconnect_copies; ++copy)
	{
		send_reject(to, nonce, reason);
	}
}

void SessionCore::send_accept(const Peer& peer)
{
	const Accept accept{ peer.client_nonce, peer.connection->id(), peer.id, m_session_id, peer.rejoin_token };
	m_transport->send(peer.address, encode(PacketType::accept, accept));
}

void SessionCore::remove(PlayerId player, EndReason reason, std::uint64_t now)
{
	if (m_status == Status::hosting)
	{
		remove_client(player, reason, true, now);
	}
}

void SessionCore::remove_client(PlayerId id, EndReason reason, bool notify, std::uint64_t now)
{
	const auto it = std::ranges::find(m_clients, id, &Peer::id);
	if (it == m_clients.end())
	{
		return;
	}
	if (notify)
	{
		send_disconnect(*it, wire_reason(reason));
	}
	// Only a link that timed out may come back; any other leave is the player's or the host's choice
	if (reason == EndReason::timeout && m_status == Status::hosting && !m_ending)
	{
		m_kept.push_back(Kept{ it->rejoin_token, it->id, it->name, it->address, now + reconnect_window });
		core::log::info("net: player {} '{}' left (timeout); their place is kept for {} s", it->id, it->name,
			reconnect_window / seconds);
	}
	else
	{
		core::log::info("net: player {} '{}' left ({})", it->id, it->name, to_string(reason));
	}
	if (it->address.is_steam())
	{
		m_forget.push_back(Forget{ it->address, now + linger });
	}
	std::erase_if(m_blobs,
		[&](const BlobView& blob)
		{
			return blob.peer == id;
		});
	m_clients.erase(it);
	broadcast_roster();
	emit(PlayerLeft{ id, reason });
	m_dirty = true;
}

void SessionCore::broadcast_roster()
{
	std::vector<RosterEntry> roster;
	roster.push_back(RosterEntry{ host_player, m_name, true, false });
	for (const Peer& peer : m_clients)
	{
		roster.push_back(RosterEntry{ peer.id, peer.name, false, false });
	}
	for (const Kept& kept : m_kept)
	{
		roster.push_back(RosterEntry{ kept.id, kept.name, false, true });
	}
	const std::vector<std::byte> message = encode_roster(roster);
	for (Peer& peer : m_clients)
	{
		peer.connection->queue(ChannelId::control, message);
	}
}

void SessionCore::broadcast_roster_stats()
{
	std::vector<RosterStatsEntry> stats;
	for (const Peer& peer : m_clients)
	{
		stats.push_back(RosterStatsEntry{
			peer.id, static_cast<std::uint32_t>(peer.connection->srtt() / ms), peer.connection->loss() });
	}
	const std::vector<std::byte> message = encode_roster_stats(stats);
	for (Peer& peer : m_clients)
	{
		peer.connection->queue(ChannelId::control, message);
	}
}

void SessionCore::update_requests(std::uint64_t now)
{
	const auto withdrawn = std::erase_if(m_requests,
		[&](const JoinRequest& request)
		{
			if (now - request.last_seen < request_withdrawn)
			{
				return false;
			}
			core::log::info("net: join request from '{}' withdrawn", request.name);
			return true;
		});
	std::erase_if(m_declined,
		[&](const Declined& declined)
		{
			return now >= declined.until;
		});
	std::erase_if(m_forget,
		[&](const Forget& forget)
		{
			if (now < forget.at)
			{
				return false;
			}
			// Back in the session or asking again by now: Steam's session with them is in use again.
			const bool in_use = client_at(forget.address) != nullptr
								|| std::ranges::contains(m_requests, forget.address, &JoinRequest::address);
			if (!in_use && m_transport)
			{
				m_transport->forget(forget.address);
			}
			return true;
		});
	if (withdrawn > 0)
	{
		m_dirty = true;
	}
}

std::uint64_t SessionCore::cookie(const Address& from, std::uint64_t nonce, std::uint64_t epoch) const
{
	Hasher hasher(m_secret[0]);
	hasher.value(m_secret[1]);
	hasher.update(from.bytes());
	hasher.value(nonce);
	hasher.value(epoch);
	return hasher.digest();
}

bool SessionCore::full() const noexcept
{
	return static_cast<int>(m_clients.size() + m_kept.size()) + 1 >= m_options.max_players;
}

SessionCore::Peer* SessionCore::client_at(const Address& address) noexcept
{
	const auto it = std::ranges::find(m_clients, address, &Peer::address);
	return it == m_clients.end() ? nullptr : &*it;
}

std::uint64_t SessionCore::host_time(std::uint64_t now) const noexcept
{
	return now - m_host_start;
}

void SessionCore::client_datagram(
	const Address& from, const Header& header, Reader& reader, std::size_t size, std::uint64_t now)
{
	if (from != m_host_address)
	{
		return;
	}
	const bool handshaking
		= m_status == Status::connecting || m_status == Status::awaiting_approval || m_status == Status::reconnecting;
	if (header.type == PacketType::reject)
	{
		// The reject layout is frozen: it is read whatever the host's version.
		Reject reject;
		if (!handshaking || !serialize(reader, reject) || reject.client_nonce != m_client_nonce)
		{
			return;
		}
		EndReason reason = EndReason::protocol_error;
		std::string detail;
		switch (reject.reason)
		{
			case RejectReason::protocol:
				reason = EndReason::rejected_protocol;
				detail = mismatch(std::to_string(version), std::to_string(reject.host_version));
				break;
			case RejectReason::mod_version:
				reason = EndReason::rejected_mod_version;
				detail = mismatch(m_identity.mod_version, printable(reject.mod_version));
				break;
			case RejectReason::game_build:
				reason = EndReason::rejected_game_build;
				detail = mismatch(m_identity.game_build, printable(reject.game_build));
				break;
			case RejectReason::full:
				reason = EndReason::rejected_full;
				break;
			case RejectReason::not_hosting:
				reason = EndReason::unreachable;
				break;
			case RejectReason::declined:
				reason = EndReason::declined;
				break;
			case RejectReason::busy:
				reason = EndReason::host_busy;
				break;
			case RejectReason::closed:
				reason = EndReason::host_closed;
				break;
			case RejectReason::no_free_character:
				reason = EndReason::no_free_character;
				break;
		}
		if (m_status == Status::reconnecting)
		{
			switch (reason)
			{
				case EndReason::unreachable:
				case EndReason::host_closed:
					reason = EndReason::host_closed; // the host is there, not hosting: it closed the session
					break;
				case EndReason::rejected_full:
					reason = EndReason::reconnect_failed;
					detail = "the session is full";
					break;
				case EndReason::declined:
				case EndReason::host_busy:
				case EndReason::no_free_character:
					reason = EndReason::reconnect_failed;
					detail = "the host no longer kept this player's place";
					break;
				default:
					break;
			}
		}
		core::log::warn(
			"net: rejected by {}: {}{}{}", m_host_label, to_string(reason), detail.empty() ? "" : ", ", detail);
		end(reason, std::move(detail), now);
		return;
	}
	if (header.version != version)
	{
		return;
	}
	switch (header.type)
	{
		case PacketType::challenge:
		{
			Challenge challenge;
			if ((m_status == Status::connecting || m_status == Status::reconnecting) && serialize(reader, challenge)
				&& challenge.client_nonce == m_client_nonce)
			{
				m_cookie = challenge.cookie;
				m_phase = Phase::replying;
				send_handshake(now);
			}
			return;
		}

		case PacketType::pending:
		{
			Pending pending;
			if (!handshaking || m_phase != Phase::replying || !serialize(reader, pending)
				|| pending.client_nonce != m_client_nonce)
			{
				return;
			}
			m_last_from_host = now;
			if (m_status == Status::reconnecting)
			{
				// The host asks for its approval again: it no longer knows the token, the place ran out there
				core::log::warn("net: could not reconnect: the host no longer kept this player's place");
				end(EndReason::reconnect_failed, "the host no longer kept this player's place", now);
				return;
			}
			if (m_status == Status::connecting)
			{
				core::log::info("net: waiting for the host to accept");
				set_status(Status::awaiting_approval, now);
			}
			return;
		}

		case PacketType::accept:
		{
			Accept accept;
			if (!handshaking || !serialize(reader, accept) || accept.client_nonce != m_client_nonce)
			{
				return;
			}
			Peer host;
			host.address = from;
			host.id = host_player;
			host.connection = std::make_unique<Connection>(accept.connection_id, now);
			m_host = std::move(host);
			m_local_id = accept.player_id;
			m_rejoin_token = accept.rejoin_token;
			m_session_id = accept.session_id;
			m_next_ping = now;
			m_next_path = now;
			const bool returned = m_status == Status::reconnecting;
			set_status(Status::connected, now);
			publish_clock();
			if (returned)
			{
				core::log::info("net: reconnected to {} as player {} after {} s", m_host_label, m_local_id,
					(now - m_reconnect_started) / seconds);
				m_reconnect_until = 0;
				m_reconnect_attempt = 0;
			}
			else if (from.is_steam())
			{
				core::log::info("net: connected to '{}' over Steam as player {}", m_host_label, m_local_id);
			}
			else
			{
				core::log::info("net: connected to {} as player {}", from.to_string(), m_local_id);
			}
			return;
		}

		case PacketType::payload:
		{
			PayloadHeader payload;
			if (m_status != Status::connected || !m_host || !serialize(reader, payload)
				|| payload.connection_id != m_host->connection->id())
			{
				return;
			}
			bool delivered = true;
			const bool ok = m_host->connection->on_packet(payload, reader, size, now,
				[&](ChannelId channel, std::span<const std::byte> message)
				{
					delivered = delivered && client_deliver(channel, message, now);
				});
			if (m_status != Status::connected)
			{
				return; // a delivery ended the session
			}
			if (!ok || !delivered)
			{
				end(EndReason::protocol_error, {}, now);
			}
			return;
		}

		case PacketType::disconnect:
		{
			Disconnect message;
			if (m_status == Status::connected && m_host && serialize(reader, message)
				&& message.connection_id == m_host->connection->id())
			{
				m_host.reset(); // the host is gone: nothing to send it
				end(to_end_reason(message.reason), {}, now);
			}
			return;
		}

		default:
			return;
	}
}

bool SessionCore::client_deliver(ChannelId channel, std::span<const std::byte> data, std::uint64_t now)
{
	Reader reader(data);
	switch (channel)
	{
		case ChannelId::control:
		{
			ControlKind kind{};
			if (!reader.enumeration(kind))
			{
				return false;
			}
			if (kind == ControlKind::roster)
			{
				auto roster = decode_roster(reader);
				if (!roster)
				{
					return false;
				}
				apply_roster(std::move(*roster));
				m_roster_current = true;
				return true;
			}
			if (kind == ControlKind::roster_stats)
			{
				auto stats = decode_roster_stats(reader);
				if (!stats)
				{
					return false;
				}
				m_roster_stats.clear();
				for (const RosterStatsEntry& entry : *stats)
				{
					m_roster_stats[entry.id] = entry;
				}
				m_dirty = true;
				return true;
			}
			return false;
		}
		case ChannelId::ping:
		{
			PingKind kind{};
			std::uint64_t t0 = 0;
			std::uint64_t t1 = 0;
			std::uint64_t t2 = 0;
			if (!reader.enumeration(kind) || kind != PingKind::pong || !reader.u64(t0) || !reader.u64(t1)
				|| !reader.u64(t2))
			{
				return false;
			}
			m_clock.add(t0, t1, t2, now);
			if (const auto offset = m_clock.offset(); offset && m_host)
			{
				m_host->connection->stats()->clock_offset_us.store(*offset, std::memory_order_relaxed);
				m_host->connection->stats()->has_clock.store(true, std::memory_order_relaxed);
			}
			publish_clock();
			return true;
		}
		case ChannelId::reliable:
		case ChannelId::state:
			emit(MessageEvent{ host_player, channel == ChannelId::reliable ? Channel::reliable : Channel::state,
				std::vector<std::byte>(data.begin(), data.end()) });
			return true;
		case ChannelId::blob:
			return m_host && deliver_blob(*m_host, data);
	}
	return false;
}

void SessionCore::apply_roster(std::vector<RosterEntry> roster)
{
	// The host's names are cleaned again: a modified host could send anything.
	for (RosterEntry& entry : roster)
	{
		entry.name = clean_player_name(entry.name);
	}
	// A kept place is a player gone for the game until it is back
	const auto present = [](const std::vector<RosterEntry>& list, PlayerId id)
	{
		const auto it = std::ranges::find(list, id, &RosterEntry::id);
		return it != list.end() && !it->away;
	};
	for (const RosterEntry& entry : roster)
	{
		if (entry.id != m_local_id && !entry.away && !present(m_roster, entry.id))
		{
			emit(PlayerJoined{ entry.id, entry.name, std::ranges::contains(m_roster, entry.id, &RosterEntry::id) });
		}
	}
	for (const RosterEntry& entry : m_roster)
	{
		if (entry.id != m_local_id && !entry.away && !present(roster, entry.id))
		{
			const auto still = std::ranges::find(roster, entry.id, &RosterEntry::id);
			emit(PlayerLeft{ entry.id, still != roster.end() ? EndReason::timeout : EndReason::left });
		}
	}
	m_roster = std::move(roster);
	m_dirty = true;
}

void SessionCore::start_reconnect(std::uint64_t now)
{
	core::log::warn("net: lost the host {}; reconnecting for {} s", m_host_label, reconnect_window / seconds);
	m_host.reset();
	m_roster_stats.clear();
	m_blobs.clear();
	// The other clients' rows go; the roster comes again on the return
	std::vector<RosterEntry> kept;
	std::ranges::copy_if(m_roster, std::back_inserter(kept),
		[&](const RosterEntry& entry)
		{
			return entry.is_host || entry.id == m_local_id;
		});
	apply_roster(std::move(kept));
	m_roster_current = false;
	m_reconnect_started = now;
	m_reconnect_until = now + reconnect_window;
	m_reconnect_attempt = 0;
	set_status(Status::reconnecting, now);
	reconnect_attempt(now);
}

void SessionCore::reconnect_attempt(std::uint64_t now)
{
	++m_reconnect_attempt;
	core::log::debug("net: reconnecting to {}: attempt {}", m_host_label, m_reconnect_attempt);
	m_client_nonce = m_env.random();
	m_cookie = 0;
	m_phase = Phase::requesting;
	m_handshake_started = now;
	m_dirty = true;
	send_handshake(now);
}

void SessionCore::send_handshake(std::uint64_t now)
{
	m_last_handshake = now;
	if (m_phase == Phase::requesting)
	{
		const ConnectRequest request{ m_client_nonce, m_identity.mod_version, m_identity.game_build };
		m_transport->send(m_host_address, encode(PacketType::connect_request, request));
	}
	else
	{
		const ChallengeReply reply{ m_client_nonce, m_cookie, m_rejoin_token, m_name };
		m_transport->send(m_host_address, encode(PacketType::challenge_reply, reply));
	}
}

// ---------------------------------------------------------------------------------------------------------------
// Both sides

bool SessionCore::deliver_blob(Peer& peer, std::span<const std::byte> data)
{
	Reader reader(data);
	BlobKind kind{};
	if (!reader.enumeration(kind))
	{
		return false;
	}
	return peer.blobs_in.on_message(
		kind, reader,
		[&](BlobId id, std::uint64_t total, const std::shared_ptr<std::atomic<std::uint64_t>>& done)
		{
			m_blobs.push_back(BlobView{ .id = id, .peer = peer.id, .outgoing = false, .total = total, .done = done });
			m_dirty = true;
		},
		[&](BlobId id, std::uint32_t tag, std::vector<std::byte>&& bytes)
		{
			std::erase_if(m_blobs,
				[&](const BlobView& blob)
				{
					return blob.id == id && blob.peer == peer.id && !blob.outgoing;
				});
			m_dirty = true;
			emit(BlobEvent{ peer.id, tag, std::move(bytes) });
		});
}

void SessionCore::pump_and_flush(Peer& peer, std::uint64_t now)
{
	peer.blobs_out.pump(*peer.connection,
		[&](BlobId id)
		{
			std::erase_if(m_blobs,
				[&](const BlobView& blob)
				{
					return blob.id == id && blob.peer == peer.id && blob.outgoing;
				});
			m_dirty = true;
		});
	peer.connection->flush(now,
		[&](std::span<const std::byte> datagram)
		{
			m_transport->send(peer.address, datagram);
		});
}

void SessionCore::refresh_path(Peer& peer)
{
	const std::optional<Path> path = m_transport ? m_transport->path(peer.address) : std::nullopt;
	const std::shared_ptr<LinkStats>& stats = peer.connection->stats();
	stats->path.store(path ? (path->relayed ? 2 : 1) : 0, std::memory_order_relaxed);
	stats->path_ping_ms.store(path ? path->ping_ms : 0, std::memory_order_relaxed);
	if (path && (!peer.path || peer.path->relayed != path->relayed))
	{
		const std::string& name = m_role == Role::host ? peer.name : m_host_label;
		core::log::info("net: Steam route to '{}': {}, ping {} ms", name, path_text(*path), path->ping_ms);
	}
	if (path)
	{
		peer.path = path;
	}
}

void SessionCore::send_disconnect(const Peer& peer, DisconnectReason reason)
{
	const std::vector<std::byte> datagram = encode(PacketType::disconnect, Disconnect{ peer.connection->id(), reason });
	for (int copy = 0; copy < disconnect_copies; ++copy)
	{
		m_transport->send(peer.address, datagram);
	}
}

void SessionCore::emit(Event&& event)
{
	if (m_options.deliver_events && m_env.emit && !m_env.emit(std::move(event)) && !m_ending)
	{
		m_overflow = true;
	}
}

void SessionCore::check_overflow(std::uint64_t now)
{
	if (m_overflow)
	{
		m_overflow = false;
		core::log::warn("net: the receive queue is full, nothing is draining it");
		end(EndReason::receive_overflow, {}, now);
	}
}

void SessionCore::update(std::uint64_t now)
{
	if (m_status == Status::resolving && m_kind == TransportKind::steam)
	{
		if (now - m_handshake_started >= handshake_give_up)
		{
			core::log::warn("net: Steam did not answer the lobby join");
			end(EndReason::lobby_join_failed, "Steam did not answer", now);
		}
	}
	else if (m_env.resolver != nullptr && m_status == Status::resolving)
	{
		if (auto result = m_env.resolver->poll())
		{
			if (*result)
			{
				connect_to(**result, (*result)->to_string(), now);
			}
			else
			{
				end(EndReason::address_not_found, result->error(), now);
			}
		}
		else if (now - m_handshake_started >= handshake_give_up)
		{
			end(EndReason::address_not_found, "the name lookup timed out", now);
		}
	}

	if (m_status == Status::connecting)
	{
		if (now - m_handshake_started >= handshake_give_up)
		{
			core::log::warn("net: no answer from {}", m_host_label);
			end(EndReason::unreachable, m_host_label, now);
		}
		else if (now - m_last_handshake >= handshake_resend)
		{
			send_handshake(now);
		}
	}

	if (m_status == Status::awaiting_approval)
	{
		if (now - m_last_from_host >= handshake_give_up)
		{
			core::log::warn("net: the host stopped answering while we waited");
			end(EndReason::timeout, {}, now);
		}
		else if (now - m_last_handshake >= approval_keepalive)
		{
			send_handshake(now);
		}
	}

	if (m_status == Status::connected && m_host)
	{
		if (m_host->connection->timed_out(now))
		{
			start_reconnect(now);
		}
		else
		{
			if (now >= m_next_ping)
			{
				std::vector<std::byte> ping;
				Writer writer(ping);
				writer.enumeration(PingKind::ping);
				writer.u64(now);
				m_host->connection->queue(ChannelId::ping, ping);
				m_next_ping = now + ping_interval;
			}
			if (now >= m_next_path)
			{
				refresh_path(*m_host);
				m_next_path = now + roster_stats_interval;
			}
			pump_and_flush(*m_host, now);
		}
	}

	if (m_status == Status::reconnecting)
	{
		if (now >= m_reconnect_until)
		{
			core::log::warn("net: could not reconnect: the host did not answer in {} s", reconnect_window / seconds);
			end(EndReason::reconnect_failed, "the host did not answer", now);
		}
		else if (now - m_handshake_started >= handshake_give_up)
		{
			reconnect_attempt(now);
		}
		else if (now - m_last_handshake >= handshake_resend)
		{
			send_handshake(now);
		}
	}

	if (m_status == Status::hosting)
	{
		const auto ran_out = std::erase_if(m_kept,
			[&](const Kept& kept)
			{
				if (now < kept.until)
				{
					return false;
				}
				core::log::info("net: the place of player {} '{}' ran out", kept.id, kept.name);
				return true;
			});
		if (ran_out > 0)
		{
			broadcast_roster();
			m_dirty = true;
		}
		std::vector<PlayerId> timed_out;
		for (const Peer& peer : m_clients)
		{
			if (peer.connection->timed_out(now))
			{
				timed_out.push_back(peer.id);
			}
		}
		for (const PlayerId id : timed_out)
		{
			remove_client(id, EndReason::timeout, false, now);
		}
		update_requests(now);
		if (now >= m_next_roster_stats)
		{
			broadcast_roster_stats();
			for (Peer& peer : m_clients)
			{
				refresh_path(peer);
			}
			m_next_roster_stats = now + roster_stats_interval;
		}
		for (Peer& peer : m_clients)
		{
			pump_and_flush(peer, now);
		}
		if (m_public_ip.state == PublicIp::State::pending && now >= m_public_ip_deadline)
		{
			m_public_ip = PublicIp{ PublicIp::State::failed, {}, {} };
			core::log::warn("net: public IP lookup failed (timeout), showing the LAN addresses");
			m_dirty = true;
		}
	}

	std::erase_if(m_lingering,
		[&](const Lingering& lingering)
		{
			return now >= lingering.until || !lingering.transport->next_deadline();
		});
	check_overflow(now);
	publish_if_dirty();
}

std::uint64_t SessionCore::next_deadline(std::uint64_t now) const
{
	std::uint64_t deadline = never;
	const auto consider = [&](std::uint64_t at)
	{
		deadline = std::min(deadline, at);
	};

	if (m_transport)
	{
		if (const auto at = m_transport->next_deadline())
		{
			consider(*at);
		}
	}
	for (const Lingering& lingering : m_lingering)
	{
		consider(lingering.until);
		if (const auto at = lingering.transport->next_deadline())
		{
			consider(*at);
		}
	}
	switch (m_status)
	{
		case Status::resolving:
			consider(m_handshake_started + handshake_give_up);
			break;
		case Status::connecting:
			consider(m_last_handshake + handshake_resend);
			consider(m_handshake_started + handshake_give_up);
			break;
		case Status::awaiting_approval:
			consider(m_last_handshake + approval_keepalive);
			consider(m_last_from_host + handshake_give_up);
			break;
		case Status::reconnecting:
			consider(m_last_handshake + handshake_resend);
			consider(m_handshake_started + handshake_give_up);
			consider(m_reconnect_until);
			break;
		case Status::connected:
			if (m_host)
			{
				consider(m_next_ping);
				consider(m_next_path);
				consider(m_host->connection->next_deadline(now));
				if (!m_host->blobs_out.empty())
				{
					consider(now + ms);
				}
			}
			break;
		case Status::hosting:
			consider(m_next_roster_stats);
			for (const Peer& peer : m_clients)
			{
				consider(peer.connection->next_deadline(now));
				if (!peer.blobs_out.empty())
				{
					consider(now + ms);
				}
			}
			for (const JoinRequest& request : m_requests)
			{
				consider(request.last_seen + request_withdrawn);
			}
			for (const Declined& declined : m_declined)
			{
				consider(declined.until);
			}
			for (const Forget& forget : m_forget)
			{
				consider(forget.at);
			}
			for (const Kept& kept : m_kept)
			{
				consider(kept.until);
			}
			if (m_public_ip.state == PublicIp::State::pending)
			{
				consider(m_public_ip_deadline);
			}
			break;
		case Status::idle:
		case Status::ended:
			break;
	}
	return deadline;
}

void SessionCore::wait_handles(std::vector<void*>& out) const
{
	if (m_transport && m_transport->wait_handle() != nullptr)
	{
		out.push_back(m_transport->wait_handle());
	}
	if (m_env.resolver != nullptr && m_status == Status::resolving && m_kind != TransportKind::steam
		&& m_env.resolver->wait_handle() != nullptr)
	{
		out.push_back(m_env.resolver->wait_handle());
	}
}

void SessionCore::end(EndReason reason, std::string detail, std::uint64_t now)
{
	m_ending = true;
	if (m_role == Role::host && m_status == Status::hosting)
	{
		for (const Peer& peer : m_clients)
		{
			send_disconnect(peer, DisconnectReason::host_closed);
			emit(PlayerLeft{ peer.id, EndReason::host_closed });
		}
		for (const JoinRequest& request : m_requests)
		{
			send_reject_copies(request.address, request.client_nonce, RejectReason::closed);
		}
		core::log::info("net: session closed");
	}
	else if (m_role == Role::client)
	{
		if (m_status == Status::connected && m_host)
		{
			send_disconnect(*m_host, wire_reason(reason));
		}
		if (m_status == Status::resolving && m_kind != TransportKind::steam && m_env.resolver != nullptr)
		{
			m_env.resolver->cancel();
		}
		if (m_status == Status::connected || m_status == Status::reconnecting || m_host)
		{
			core::log::info("net: session ended ({})", to_string(reason));
		}
	}
	if (m_lobby != 0 && m_env.leave_lobby)
	{
		m_env.leave_lobby(m_lobby);
	}

	if (m_transport)
	{
		// end() can run inside receive(). Steam also needs time to send the disconnect.
		const bool holding = m_transport->next_deadline().has_value();
		m_lingering.push_back(Lingering{ std::move(m_transport), holding ? now + linger : now, m_kind });
	}
	m_clients.clear();
	m_requests.clear();
	m_declined.clear();
	m_forget.clear();
	m_kept.clear();
	m_host.reset();
	m_roster.clear();
	m_roster_stats.clear();
	m_clock.reset();
	m_blobs.clear();
	m_public_ip = {};
	m_lobby = 0;
	m_lobby_state = SteamLobby::State::none;
	m_lobby_members.clear();
	m_end_reason = reason;
	m_end_detail = std::move(detail);
	m_role = Role::none;
	m_kind = TransportKind::none;
	set_status(Status::ended, now);
	publish_clock();
	m_ending = false;
}

void SessionCore::set_status(Status status, std::uint64_t now)
{
	if (m_status != status)
	{
		m_status = status;
		m_status_since = now;
	}
	m_dirty = true;
}

void SessionCore::publish_clock()
{
	if (!m_env.publish_clock)
	{
		return;
	}
	if (m_status == Status::hosting)
	{
		m_env.publish_clock(true, -static_cast<std::int64_t>(m_host_start));
	}
	// The host's clock goes on while the client reconnects: the estimate stays
	else if ((m_status == Status::connected || m_status == Status::reconnecting) && m_clock.offset())
	{
		m_env.publish_clock(true, *m_clock.offset());
	}
	else
	{
		m_env.publish_clock(false, 0);
	}
}

void SessionCore::publish_if_dirty()
{
	if (!m_dirty)
	{
		return;
	}
	m_dirty = false;
	m_view = build_view();
	if (m_env.publish)
	{
		m_env.publish(m_view);
	}
	// A link that timed out may have taken its account's link to Steam with it, and Steam then drops it from the lobby
	std::vector<std::uint64_t> kept;
	for (const Kept& place : m_kept)
	{
		if (place.address.is_steam())
		{
			kept.push_back(place.address.steam_id);
		}
	}
	if (kept != m_kept_answered && m_env.answer_kept)
	{
		m_kept_answered = kept;
		m_env.answer_kept(std::move(kept));
	}
}

std::shared_ptr<const SessionView> SessionCore::build_view() const
{
	auto view = std::make_shared<SessionView>();
	view->status = m_status;
	view->transport = m_kind;
	view->started_us = m_status_since;
	view->end_reason = m_end_reason;
	view->end_detail = m_end_detail;
	view->blobs = m_blobs;
	view->steam = m_steam;

	if (m_status == Status::hosting)
	{
		view->port = m_port;
		view->public_ip = m_public_ip;
		view->steam_lobby = SteamLobby{ m_lobby_state, m_lobby };
		view->local_id = host_player;
		view->session_id = m_session_id;
		view->roster_current = true;
		PlayerView self;
		self.id = host_player;
		self.name = m_name;
		self.is_host = true;
		self.is_local = true;
		view->players.push_back(std::move(self));
		for (const Peer& peer : m_clients)
		{
			PlayerView player;
			player.id = peer.id;
			player.name = peer.name;
			player.link = peer.connection->stats();
			player.host_rtt_ms = static_cast<std::uint32_t>(peer.connection->srtt() / ms);
			player.host_loss = peer.connection->loss();
			view->players.push_back(std::move(player));
		}
		for (const Kept& kept : m_kept)
		{
			PlayerView player;
			player.id = kept.id;
			player.name = kept.name;
			player.away = true;
			player.away_until_us = kept.until;
			view->players.push_back(std::move(player));
		}
		for (const JoinRequest& request : m_requests)
		{
			JoinRequestView row;
			row.id = request.id;
			row.name = request.name;
			row.steam = request.address.is_steam();
			row.steam_name = request.steam_name;
			row.on_friends_list = request.on_friends_list;
			row.address = row.steam ? std::string() : request.address.ip_string();
			row.since_us = request.since;
			view->join_requests.push_back(std::move(row));
		}
	}
	else if (m_status == Status::resolving || m_status == Status::connecting || m_status == Status::awaiting_approval
			 || m_status == Status::connected || m_status == Status::reconnecting)
	{
		view->address = m_host_label;
		view->local_id = m_local_id;
		view->session_id = m_session_id;
		view->reconnect_until_us = m_reconnect_until;
		view->reconnect_attempt = m_reconnect_attempt;
		view->roster_current = m_roster_current;
		for (const RosterEntry& entry : m_roster)
		{
			PlayerView player;
			player.id = entry.id;
			player.name = entry.name;
			player.is_host = entry.is_host;
			player.is_local = entry.id == m_local_id;
			player.away = entry.away;
			if (player.is_local && m_host)
			{
				player.link = m_host->connection->stats();
			}
			if (const auto stats = m_roster_stats.find(entry.id); stats != m_roster_stats.end())
			{
				player.host_rtt_ms = stats->second.rtt_ms;
				player.host_loss = stats->second.loss;
			}
			view->players.push_back(std::move(player));
		}
	}
	return view;
}

} // namespace e33::net
