#pragma once

#include "net_id.hpp"

#include <e33/net/session.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <variant>
#include <vector>

// Replication messages share the game message channels.
namespace e33::game::wire
{

inline constexpr std::uint8_t event_type = 16;
inline constexpr std::uint8_t request_type = 17;
inline constexpr std::uint8_t state_type = 18;
inline constexpr std::uint8_t forwarded_type = 19;

inline constexpr std::size_t max_payload = 60 * 1024; // under the reliable channel's 64 KiB
inline constexpr std::size_t max_state_bytes = 255; // one stream's entry

// Host to client, reliable: one change in host order. `origin` is the player whose action caused it.
struct Event
{
	std::uint32_t seq = 0;
	net::PlayerId origin = net::host_player;
	std::uint8_t subsystem = 0;
	std::uint8_t type = 0;
	std::vector<std::byte> payload;
	friend bool operator==(const Event&, const Event&) = default;
};

// Client to host, reliable.
struct Request
{
	std::uint8_t subsystem = 0;
	std::uint8_t type = 0;
	std::vector<std::byte> payload;
	friend bool operator==(const Request&, const Request&) = default;
};

// Host to client, reliable: a client's request of a forwarded type, passed on by the host's network thread as it
// arrived, not numbered.
struct Forwarded
{
	net::PlayerId origin = net::host_player;
	Request request;
	friend bool operator==(const Forwarded&, const Forwarded&) = default;
};

// One stream's value, stamped with the host clock when its owner wrote it; a relayed entry keeps its stamp.
struct StateEntry
{
	NetId id;
	std::uint8_t stream = 0;
	std::uint64_t host_time_us = 0;
	std::vector<std::byte> bytes;
	friend bool operator==(const StateEntry&, const StateEntry&) = default;
};

// Both ways on the state channel: one tick's streams, or a part of them. `seq` counts the messages of one link (a
// client and the host); `ack` is the newest seq this side received on it, `ack_bits` which of the 32 before it.
struct State
{
	std::uint32_t seq = 0;
	std::uint32_t ack = 0;
	std::uint32_t ack_bits = 0;
	std::vector<StateEntry> entries;
	friend bool operator==(const State&, const State&) = default;
};

using Message = std::variant<Event, Request, State, Forwarded>;

// The first byte names a replication message.
[[nodiscard]] bool is_replication(std::span<const std::byte> data) noexcept;

[[nodiscard]] std::vector<std::byte> encode(const Message& message);
// Nullopt for anything malformed.
[[nodiscard]] std::optional<Message> decode(std::span<const std::byte> data);
// The encoded request `data` from `origin` as a forwarded message: the host's network thread makes it without a decode.
// Empty for anything but a request.
[[nodiscard]] std::vector<std::byte> forward(net::PlayerId origin, std::span<const std::byte> data);

// One tick's entries in parts, each a state message that fits one packet.
[[nodiscard]] std::vector<std::span<const StateEntry>> split_states(std::span<const StateEntry> entries);
// What one entry takes in a state message.
[[nodiscard]] std::size_t encoded_size(const StateEntry& entry) noexcept;

} // namespace e33::game::wire
