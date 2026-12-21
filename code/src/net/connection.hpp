#pragma once

#include "protocol.hpp"

#include <e33/net/function_ref.hpp>
#include <e33/net/session.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace e33::net
{

// One peer link over datagrams: packet sequence numbers and acks, the channels, resends, fragmentation, RTT and
// loss. Single-threaded; time is passed in, in microseconds.
class Connection
{
public:
	using Deliver = FunctionRef<void(protocol::ChannelId, std::span<const std::byte>)>;
	using Out = FunctionRef<void(std::span<const std::byte>)>;

	Connection(std::uint32_t connection_id, std::uint64_t now);

	// Queues a message. A reliable one larger than a packet is split into fragments. False if it is too large
	// (64 KiB reliable, one packet otherwise) or the reliable send queue is over its limit.
	bool queue(protocol::ChannelId channel, std::span<const std::byte> data);

	// Handles a payload packet whose header has been read; `body` holds its messages. `size` is the whole datagram.
	// False on a malformed packet: the link must end.
	bool on_packet(
		const protocol::PayloadHeader& header, Reader& body, std::size_t size, std::uint64_t now, Deliver deliver);

	// Sends everything that is due now: new messages, resends, acks, a keepalive.
	void flush(std::uint64_t now, Out out);

	// The earliest time flush() has something to do, or the link times out.
	[[nodiscard]] std::uint64_t next_deadline(std::uint64_t now) const;
	[[nodiscard]] bool timed_out(std::uint64_t now) const noexcept;

	[[nodiscard]] std::uint32_t id() const noexcept
	{
		return m_id;
	}
	[[nodiscard]] const std::shared_ptr<LinkStats>& stats() const noexcept
	{
		return m_stats;
	}
	[[nodiscard]] std::uint64_t srtt() const noexcept
	{
		return m_srtt;
	}
	[[nodiscard]] float loss() const noexcept
	{
		return m_loss;
	}

	// For blob progress: the id the next reliable message on `channel` gets, the id before which all are acked,
	// and the bytes on `channel` still waiting to be sent or acked.
	[[nodiscard]] std::uint16_t next_id(protocol::ChannelId channel) const noexcept;
	[[nodiscard]] std::uint16_t acked_through(protocol::ChannelId channel) const noexcept;
	[[nodiscard]] std::size_t pending_bytes(protocol::ChannelId channel) const noexcept;
	// How much blob data to keep sent-but-unacked: twice the bandwidth-delay product at the blob pace, so one lost
	// chunk waiting for its resend does not stall the stream.
	[[nodiscard]] std::size_t blob_in_flight_target() const noexcept;

private:
	struct OutMessage
	{
		std::uint16_t id = 0;
		bool more = false;
		std::vector<std::byte> data;
		std::uint64_t last_sent = 0;
		std::uint32_t sends = 0;
		bool acked = false;
		bool lost = false; // the packet of its last send is lost: resent at the next flush, not at its RTO
	};

	struct SendChannel
	{
		std::deque<OutMessage> messages; // reliable: oldest unacked first; unreliable: waiting for the next flush
		std::uint16_t next_id = 0;
		std::size_t bytes = 0; // the data in `messages`
	};

	struct Fragment
	{
		bool more = false;
		std::vector<std::byte> data;
	};

	struct ReceiveChannel
	{
		std::uint16_t next_expected = 0;
		std::vector<std::optional<Fragment>> window; // reliable: indexed by id % reliable_window
		std::vector<std::byte> assembly; // the fragments of a message received so far
		bool any = false; // sequenced: whether `newest` is set
		std::uint16_t newest = 0;
	};

	struct SentPacket
	{
		bool used = false;
		bool acked = false;
		bool ack_only = false;
		bool lost = false; // the acks showed it lost before it left their window
		std::uint16_t seq = 0;
		std::uint64_t sent_at = 0;
		std::vector<std::pair<protocol::ChannelId, std::uint16_t>> reliable; // the reliable messages it carried
	};

	class PacketBuilder;

	[[nodiscard]] std::uint64_t resend_wait(const OutMessage& message) const noexcept;
	void on_acked(std::uint16_t seq, std::uint64_t now);
	[[nodiscard]] OutMessage* unacked(protocol::ChannelId channel, std::uint16_t id) noexcept;
	void mark_acked(protocol::ChannelId channel, std::uint16_t id);
	void detect_lost(std::uint64_t now);
	[[nodiscard]] std::uint64_t reorder_window() const noexcept;
	void resolve_lost_until(std::uint16_t limit);
	void record_outcome(bool lost);
	void sample_rtt(std::uint64_t sample);
	bool receive_message(protocol::ChannelId channel, std::uint8_t flags, std::uint16_t id,
		std::span<const std::byte> data, Deliver deliver);
	void refill_tokens(std::uint64_t now) noexcept;
	void publish_queues();

	std::uint32_t m_id;
	std::shared_ptr<LinkStats> m_stats = std::make_shared<LinkStats>();

	std::array<SendChannel, channel_count> m_send;
	std::array<ReceiveChannel, channel_count> m_receive;
	std::size_t m_unsent_reliable = 0;

	std::vector<SentPacket> m_sent; // indexed by seq % reliable_window
	// Starts at 1: a peer that has received nothing yet sends ack 0 with no bits, which then acks nothing.
	std::uint16_t m_next_seq = 1;
	std::uint16_t m_resolve_from = 1; // the oldest sent seq whose outcome is not known yet
	std::uint64_t m_last_send = 0;
	bool m_sent_any = false;

	bool m_have_received = false;
	std::uint16_t m_latest_received = 0;
	std::uint32_t m_received_bits = 0;
	bool m_ack_pending = false;
	std::uint64_t m_last_receive;

	bool m_have_rtt = false;
	std::uint64_t m_srtt = 0;
	std::uint64_t m_rttvar = 0;
	std::uint64_t m_rto = protocol::rto_initial;
	std::uint64_t m_min_rtt = 0;
	float m_loss = 0.0f;

	// Loss detection from the acks (RFC 8985): the newest-sent packet with messages the peer has acked, its round
	// trip, and the reordering window in quarters of the least round trip, widened by each loss the acks disprove.
	bool m_have_newest = false;
	std::uint16_t m_newest_acked = 0;
	std::uint64_t m_newest_rtt = 0;
	std::uint32_t m_reorder_quarters = 1;
	std::uint32_t m_losses_since_widened = 0;
	std::uint64_t m_loss_deadline = 0; // when detect_lost() next has a packet to judge; 0: none

	static constexpr double blob_rate = 1024.0 * 1024.0; // bytes per second per peer
	static constexpr double blob_capacity = blob_rate / 100.0; // 10 ms of traffic
	double m_blob_tokens = blob_capacity;
	std::uint64_t m_blob_refilled;
};

} // namespace e33::net
