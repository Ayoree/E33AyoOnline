#pragma once

#include <e33/net/player_name.hpp>
#include <e33/net/serialize.hpp>
#include <e33/net/session.hpp>
#include <e33/net/transport.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

// The wire format.

namespace e33::net::protocol
{

// The first 6 bytes of every datagram, never changed by any protocol version.
inline constexpr std::uint32_t magic = 0x4E333345; // "E33N" little-endian
// Bumped on any change of the wire format outside the frozen parts (the fixed header, connect_request, reject), or of
// what its values mean.
inline constexpr std::uint16_t version = 60;

inline constexpr std::uint64_t us = 1;
inline constexpr std::uint64_t ms = 1000 * us;
inline constexpr std::uint64_t seconds = 1000 * ms;

inline constexpr std::uint64_t handshake_resend = 100 * ms;
inline constexpr std::uint64_t handshake_give_up = 10 * seconds;
inline constexpr std::uint64_t keepalive = 100 * ms;
inline constexpr std::uint64_t link_timeout = 10 * seconds;
inline constexpr std::uint64_t rto_initial = 200 * ms;
inline constexpr std::uint64_t rto_min = 30 * ms;
inline constexpr std::uint64_t rto_max = 2 * seconds;
inline constexpr std::uint64_t ping_interval = 100 * ms;
inline constexpr std::uint64_t roster_stats_interval = 1 * seconds;
inline constexpr std::uint64_t cookie_epoch = 10 * seconds;
inline constexpr std::uint64_t public_ip_timeout = 10 * seconds;
inline constexpr std::uint64_t linger = 2 * seconds; // let Steam flush the disconnect
// Join approval. The host pushes accept when it is clicked, so the client's keepalive only sets how soon a vanished
// client's request goes away.
inline constexpr std::uint64_t approval_keepalive = 1 * seconds;
inline constexpr std::uint64_t request_withdrawn = 3 * seconds;
inline constexpr std::uint64_t declined_memory = 10 * seconds;
inline constexpr std::size_t max_join_requests = 8;
inline constexpr std::size_t max_requests_per_ip = 2; // two players behind one router may ask at once
inline constexpr std::uint64_t reconnect_window = net::reconnect_window_us;
// While a Steam transport is open: Steam has no wait handle, so the network thread reads it this often.
inline constexpr std::uint64_t steam_poll = 1 * ms;

inline constexpr std::size_t reliable_window = 1024;
inline constexpr std::size_t max_reliable_message = 64 * 1024;
inline constexpr std::size_t max_blob = 256 * 1024 * 1024;
inline constexpr std::size_t blob_chunk = 1024;
inline constexpr std::size_t send_queue_limit = 16 * 1024 * 1024;
inline constexpr std::size_t receive_queue_limit = 64 * 1024 * 1024;
inline constexpr std::size_t clock_samples = 16;
inline constexpr std::size_t max_name_bytes = net::max_name_bytes;
inline constexpr std::size_t max_version_bytes = 64;
inline constexpr int disconnect_copies = 3;

enum class PacketType : std::uint8_t
{
	connect_request = 1,
	reject = 2,
	challenge = 3,
	challenge_reply = 4,
	accept = 5,
	payload = 6,
	disconnect = 7,
	pending = 8, // host -> client: the host is asked to approve the join
};

enum class RejectReason : std::uint8_t
{
	protocol = 1,
	mod_version = 2,
	game_build = 3,
	not_hosting = 4,
	full = 5,
	declined = 6,
	busy = 7, // too many join requests waiting
	closed = 8, // the host closed the session while the request waited
	no_free_character = 9, // the host's game has no character for another player
};

// Why a link ended, as sent in `disconnect`.
enum class DisconnectReason : std::uint8_t
{
	left = 1,
	host_closed = 2,
	timeout = 3,
	protocol_error = 4,
	receive_overflow = 5,
	no_free_character = 6, // the host removed the player: its game has no character left for it
};

[[nodiscard]] EndReason to_end_reason(DisconnectReason reason) noexcept;

struct Header
{
	std::uint16_t version = 0;
	PacketType type{};
};

// The header of a datagram that starts with our magic; nullopt for anything else.
[[nodiscard]] std::optional<Header> read_header(Reader& reader) noexcept;
void write_header(Writer& writer, PacketType type);

struct ConnectRequest
{
	std::uint64_t client_nonce = 0;
	std::string mod_version;
	std::string game_build;
};

struct Reject
{
	std::uint64_t client_nonce = 0;
	RejectReason reason{};
	std::uint16_t host_version = 0;
	std::string mod_version;
	std::string game_build;
};

struct Challenge
{
	std::uint64_t client_nonce = 0;
	std::uint64_t cookie = 0;
};

struct ChallengeReply
{
	std::uint64_t client_nonce = 0;
	std::uint64_t cookie = 0;
	std::uint64_t rejoin_token = 0; // 0 at a first join
	std::string player_name;
};

struct Accept
{
	std::uint64_t client_nonce = 0;
	std::uint32_t connection_id = 0;
	PlayerId player_id = 0;
	std::uint64_t session_id = 0;
	std::uint64_t rejoin_token = 0; // the player's, to come back with after a timeout
};

struct Pending
{
	std::uint64_t client_nonce = 0;
};

struct PayloadHeader
{
	std::uint32_t connection_id = 0;
	std::uint16_t seq = 0;
	std::uint16_t ack = 0;
	std::uint32_t ack_bits = 0;
};

struct Disconnect
{
	std::uint32_t connection_id = 0;
	DisconnectReason reason{};
};

template<typename Stream> bool serialize(Stream& s, ConnectRequest& m)
{
	return s.u64(m.client_nonce) && s.string(m.mod_version, max_version_bytes)
		   && s.string(m.game_build, max_version_bytes);
}

template<typename Stream> bool serialize(Stream& s, Reject& m)
{
	return s.u64(m.client_nonce) && s.enumeration(m.reason) && s.u16(m.host_version)
		   && s.string(m.mod_version, max_version_bytes) && s.string(m.game_build, max_version_bytes);
}

template<typename Stream> bool serialize(Stream& s, Challenge& m)
{
	return s.u64(m.client_nonce) && s.u64(m.cookie);
}

template<typename Stream> bool serialize(Stream& s, ChallengeReply& m)
{
	return s.u64(m.client_nonce) && s.u64(m.cookie) && s.u64(m.rejoin_token) && s.string(m.player_name, max_name_bytes);
}

template<typename Stream> bool serialize(Stream& s, Accept& m)
{
	return s.u64(m.client_nonce) && s.u32(m.connection_id) && s.u8(m.player_id) && s.u64(m.session_id)
		   && s.u64(m.rejoin_token);
}

template<typename Stream> bool serialize(Stream& s, Pending& m)
{
	return s.u64(m.client_nonce);
}

template<typename Stream> bool serialize(Stream& s, PayloadHeader& m)
{
	return s.u32(m.connection_id) && s.u16(m.seq) && s.u16(m.ack) && s.u32(m.ack_bits);
}

template<typename Stream> bool serialize(Stream& s, Disconnect& m)
{
	return s.u32(m.connection_id) && s.enumeration(m.reason);
}

// A whole datagram: the fixed header, the type and the body. connect_request is zero-padded to max_datagram.
template<typename Message> std::vector<std::byte> encode(PacketType type, Message message)
{
	std::vector<std::byte> out;
	out.reserve(type == PacketType::connect_request ? max_datagram : 64);
	Writer writer(out);
	write_header(writer, type);
	serialize(writer, message);
	if (type == PacketType::connect_request && out.size() < max_datagram)
	{
		out.resize(max_datagram);
	}
	return out;
}

// The bytes of fixed header + type + payload header.
inline constexpr std::size_t payload_overhead = 4 + 2 + 1 + 4 + 2 + 2 + 4;

// Messages inside a payload packet: u8 channel | flags, u16 id or sequence (not on unreliable channels),
// varint size, the bytes.
inline constexpr std::uint8_t channel_mask = 0x07;
inline constexpr std::uint8_t more_fragments = 0x08;

enum class ChannelId : std::uint8_t
{
	control = 0,
	ping = 1,
	reliable = 2,
	state = 3,
	blob = 4,
};

enum class ChannelKind : std::uint8_t
{
	reliable_ordered,
	unreliable,
	unreliable_sequenced,
};

inline constexpr ChannelKind channel_kinds[channel_count] = {
	ChannelKind::reliable_ordered, // control
	ChannelKind::unreliable, // ping
	ChannelKind::reliable_ordered, // reliable
	ChannelKind::unreliable_sequenced, // state
	ChannelKind::reliable_ordered, // blob
};

[[nodiscard]] constexpr ChannelKind kind_of(ChannelId channel) noexcept
{
	return channel_kinds[static_cast<std::size_t>(channel)];
}

// The largest message body that fits one packet next to the overheads, with room for the message header.
inline constexpr std::size_t max_message_in_packet = max_datagram - payload_overhead - 1 - 2 - 3;
// The size of a fragment of a large reliable message.
inline constexpr std::size_t fragment_size = 1150;
static_assert(fragment_size <= max_message_in_packet);

// Session-level messages on the control channel, the ping channel and the blob channel: the first byte is the kind.
enum class ControlKind : std::uint8_t
{
	roster = 1, // host -> clients: everyone's id, name, host flag
	roster_stats = 2, // host -> clients: each client's RTT and loss as the host measures them
};

enum class PingKind : std::uint8_t
{
	ping = 1, // client -> host: t0
	pong = 2, // host -> client: t0, t1, t2
};

enum class BlobKind : std::uint8_t
{
	begin = 1, // id, tag, size, xxh64
	chunk = 2, // id, bytes
};

struct RosterEntry
{
	PlayerId id = 0;
	std::string name;
	bool is_host = false;
	bool away = false; // a kept place
};

struct RosterStatsEntry
{
	PlayerId id = 0;
	std::uint32_t rtt_ms = 0;
	float loss = 0.0f;
};

[[nodiscard]] std::vector<std::byte> encode_roster(const std::vector<RosterEntry>& roster);
[[nodiscard]] std::optional<std::vector<RosterEntry>> decode_roster(Reader& reader);
[[nodiscard]] std::vector<std::byte> encode_roster_stats(const std::vector<RosterStatsEntry>& stats);
[[nodiscard]] std::optional<std::vector<RosterStatsEntry>> decode_roster_stats(Reader& reader);

// u16 sequence comparison with wraparound: a is newer than b.
[[nodiscard]] constexpr bool newer(std::uint16_t a, std::uint16_t b) noexcept
{
	return a != b && static_cast<std::uint16_t>(a - b) < 0x8000;
}

} // namespace e33::net::protocol
