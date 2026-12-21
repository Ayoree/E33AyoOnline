#include "connection.hpp"

#include <algorithm>
#include <cmath>

namespace e33::net
{

namespace
{

using protocol::ChannelId;
using protocol::ChannelKind;

constexpr std::size_t varint_size(std::size_t value) noexcept
{
	std::size_t size = 1;
	while (value >= 0x80)
	{
		value >>= 7;
		++size;
	}
	return size;
}

constexpr std::size_t message_size(ChannelKind kind, std::size_t data) noexcept
{
	return 1 + (kind == ChannelKind::unreliable ? 0 : 2) + varint_size(data) + data;
}

constexpr std::uint16_t distance(std::uint16_t from, std::uint16_t to) noexcept
{
	return static_cast<std::uint16_t>(to - from);
}

} // namespace

// Fills datagrams with messages and sends each when it is full or the flush ends.
class Connection::PacketBuilder
{
public:
	PacketBuilder(Connection& connection, std::uint64_t now, Out out) : m_connection(connection), m_now(now), m_out(out)
	{}

	void add(ChannelId channel, bool more, std::uint16_t id, std::span<const std::byte> data)
	{
		const ChannelKind kind = protocol::kind_of(channel);
		const std::size_t size = message_size(kind, data.size());
		if (m_open && m_buffer.size() + size > max_datagram)
		{
			finish();
		}
		if (!m_open)
		{
			start();
		}
		Writer writer(m_buffer);
		writer.u8(
			static_cast<std::uint8_t>(static_cast<std::uint8_t>(channel) | (more ? protocol::more_fragments : 0)));
		if (kind != ChannelKind::unreliable)
		{
			writer.u16(id);
		}
		writer.varint(data.size());
		writer.raw(data);
		SentPacket& record = m_connection.m_sent[m_seq % protocol::reliable_window];
		record.ack_only = false;
		if (kind == ChannelKind::reliable_ordered)
		{
			record.reliable.emplace_back(channel, id);
		}
	}

	void ack_only()
	{
		start();
		finish();
	}

	void finish()
	{
		if (!m_open)
		{
			return;
		}
		m_out(m_buffer);
		LinkStats& stats = *m_connection.m_stats;
		stats.packets_sent.fetch_add(1, std::memory_order_relaxed);
		stats.bytes_sent.fetch_add(m_buffer.size(), std::memory_order_relaxed);
		m_connection.m_last_send = m_now;
		m_connection.m_sent_any = true;
		m_connection.m_ack_pending = false;
		m_open = false;
		m_sent = true;
	}

	[[nodiscard]] bool sent_any() const noexcept
	{
		return m_sent || m_open;
	}

private:
	void start()
	{
		Connection& c = m_connection;
		m_seq = c.m_next_seq++;
		// The record ring holds one window of packets: a packet still unresolved when its slot is reused is lost.
		if (distance(c.m_resolve_from, m_seq) >= protocol::reliable_window)
		{
			c.resolve_lost_until(static_cast<std::uint16_t>(m_seq - protocol::reliable_window + 1));
		}
		SentPacket& record = c.m_sent[m_seq % protocol::reliable_window];
		record.used = true;
		record.acked = false;
		record.ack_only = true;
		record.lost = false;
		record.seq = m_seq;
		record.sent_at = m_now;
		record.reliable.clear();

		m_buffer.clear();
		Writer writer(m_buffer);
		protocol::write_header(writer, protocol::PacketType::payload);
		protocol::PayloadHeader header{
			.connection_id = c.m_id,
			.seq = m_seq,
			.ack = c.m_latest_received,
			.ack_bits = c.m_have_received ? c.m_received_bits : 0,
		};
		protocol::serialize(writer, header);
		m_open = true;
	}

	Connection& m_connection;
	std::uint64_t m_now;
	Out m_out;
	std::vector<std::byte> m_buffer;
	std::uint16_t m_seq = 0;
	bool m_open = false;
	bool m_sent = false;
};

Connection::Connection(std::uint32_t connection_id, std::uint64_t now)
	: m_id(connection_id), m_sent(protocol::reliable_window), m_last_receive(now), m_blob_refilled(now)
{
	for (std::size_t c = 0; c < channel_count; ++c)
	{
		if (protocol::channel_kinds[c] == ChannelKind::reliable_ordered)
		{
			m_receive[c].window.resize(protocol::reliable_window);
		}
	}
	m_stats->rto_us.store(static_cast<std::uint32_t>(m_rto), std::memory_order_relaxed);
}

bool Connection::queue(ChannelId channel, std::span<const std::byte> data)
{
	SendChannel& send = m_send[static_cast<std::size_t>(channel)];
	const ChannelKind kind = protocol::kind_of(channel);
	if (kind == ChannelKind::reliable_ordered)
	{
		if (data.size() > protocol::max_reliable_message
			|| m_unsent_reliable + data.size() > protocol::send_queue_limit)
		{
			return false;
		}
		std::size_t offset = 0;
		do
		{
			const std::size_t take = std::min(protocol::fragment_size, data.size() - offset);
			OutMessage message;
			message.id = send.next_id++;
			message.more = offset + take < data.size();
			message.data.assign(data.begin() + static_cast<std::ptrdiff_t>(offset),
				data.begin() + static_cast<std::ptrdiff_t>(offset + take));
			send.messages.push_back(std::move(message));
			offset += take;
		} while (offset < data.size());
		m_unsent_reliable += data.size();
	}
	else
	{
		if (data.size() > protocol::max_message_in_packet)
		{
			return false;
		}
		OutMessage message;
		message.id = send.next_id++;
		message.data.assign(data.begin(), data.end());
		send.messages.push_back(std::move(message));
	}
	send.bytes += data.size();
	publish_queues();
	return true;
}

bool Connection::on_packet(
	const protocol::PayloadHeader& header, Reader& body, std::size_t size, std::uint64_t now, Deliver deliver)
{
	m_stats->packets_received.fetch_add(1, std::memory_order_relaxed);
	m_stats->bytes_received.fetch_add(size, std::memory_order_relaxed);
	m_last_receive = std::max(m_last_receive, now); // arrivals within one drain need not come in order

	// Our record of what the peer sent, for the acks we send back.
	bool duplicate = false;
	if (!m_have_received)
	{
		m_have_received = true;
		m_latest_received = header.seq;
		m_received_bits = 0;
	}
	else if (protocol::newer(header.seq, m_latest_received))
	{
		const std::uint16_t shift = distance(m_latest_received, header.seq);
		m_received_bits = shift <= 32 ? ((shift == 32 ? 0u : m_received_bits << shift) | (1u << (shift - 1))) : 0u;
		m_latest_received = header.seq;
	}
	else if (header.seq == m_latest_received)
	{
		duplicate = true;
	}
	else
	{
		const std::uint16_t back = distance(header.seq, m_latest_received);
		if (back <= 32)
		{
			const std::uint32_t bit = 1u << (back - 1);
			duplicate = (m_received_bits & bit) != 0;
			m_received_bits |= bit;
		}
		// Older than the ack window: it cannot be told from a duplicate here; the channels deduplicate.
	}

	// The peer's acks of what we sent. An ack of a seq we never sent is ignored.
	if (m_sent_any && distance(header.ack, static_cast<std::uint16_t>(m_next_seq - 1)) < 0x8000)
	{
		on_acked(header.ack, now);
		for (std::uint16_t i = 0; i < 32; ++i)
		{
			if ((header.ack_bits & (1u << i)) != 0)
			{
				on_acked(static_cast<std::uint16_t>(header.ack - i - 1), now);
			}
		}
		const auto limit = static_cast<std::uint16_t>(header.ack - 32);
		if (distance(m_resolve_from, limit) < 0x8000)
		{
			resolve_lost_until(limit);
		}
		detect_lost(now);
	}

	if (duplicate)
	{
		return true;
	}
	while (!body.at_end())
	{
		std::uint8_t flags = 0;
		if (!body.u8(flags) || (flags & ~(protocol::channel_mask | protocol::more_fragments)) != 0)
		{
			return false;
		}
		const std::uint8_t channel_index = flags & protocol::channel_mask;
		if (channel_index >= channel_count)
		{
			return false;
		}
		const auto channel = static_cast<ChannelId>(channel_index);
		const ChannelKind kind = protocol::kind_of(channel);
		std::uint16_t id = 0;
		if (kind != ChannelKind::unreliable && !body.u16(id))
		{
			return false;
		}
		if (kind != ChannelKind::reliable_ordered && (flags & protocol::more_fragments) != 0)
		{
			return false;
		}
		std::uint64_t data_size = 0;
		std::span<const std::byte> data;
		if (!body.varint(data_size) || data_size > protocol::max_message_in_packet
			|| !body.raw(data, static_cast<std::size_t>(data_size)))
		{
			return false;
		}
		m_ack_pending = true;
		if (!receive_message(channel, flags, id, data, deliver))
		{
			return false;
		}
	}
	return body.ok();
}

bool Connection::receive_message(
	ChannelId channel, std::uint8_t flags, std::uint16_t id, std::span<const std::byte> data, Deliver deliver)
{
	ReceiveChannel& receive = m_receive[static_cast<std::size_t>(channel)];
	switch (protocol::kind_of(channel))
	{
		case ChannelKind::unreliable:
			deliver(channel, data);
			return true;

		case ChannelKind::unreliable_sequenced:
			if (!receive.any || protocol::newer(id, receive.newest))
			{
				receive.any = true;
				receive.newest = id;
				deliver(channel, data);
			}
			return true;

		case ChannelKind::reliable_ordered:
			break;
	}

	const std::uint16_t ahead = distance(receive.next_expected, id);
	if (ahead >= 0x8000)
	{
		return true; // delivered already
	}
	if (ahead >= protocol::reliable_window)
	{
		return false; // the sender never sends past the window
	}
	std::optional<Fragment>& slot = receive.window[id % protocol::reliable_window];
	if (!slot)
	{
		slot = Fragment{ (flags & protocol::more_fragments) != 0, std::vector<std::byte>(data.begin(), data.end()) };
	}
	while (true)
	{
		std::optional<Fragment>& next = receive.window[receive.next_expected % protocol::reliable_window];
		if (!next)
		{
			break;
		}
		Fragment fragment = std::move(*next);
		next.reset();
		++receive.next_expected;
		if (receive.assembly.size() + fragment.data.size() > protocol::max_reliable_message)
		{
			return false;
		}
		if (fragment.more)
		{
			receive.assembly.insert(receive.assembly.end(), fragment.data.begin(), fragment.data.end());
			continue;
		}
		if (receive.assembly.empty())
		{
			deliver(channel, fragment.data);
		}
		else
		{
			receive.assembly.insert(receive.assembly.end(), fragment.data.begin(), fragment.data.end());
			deliver(channel, receive.assembly);
			receive.assembly.clear();
		}
	}
	return true;
}

void Connection::on_acked(std::uint16_t seq, std::uint64_t now)
{
	SentPacket& record = m_sent[seq % protocol::reliable_window];
	if (!record.used || record.seq != seq || record.acked)
	{
		return;
	}
	record.acked = true;
	if (record.lost && now >= record.sent_at + m_newest_rtt && m_min_rtt >= 4)
	{
		// Only reordered, not lost: its messages were resent for nothing. Widen the window to the quarter past how
		// much later than the newest acked one's round trip it came.
		const std::uint64_t late = now - record.sent_at - m_newest_rtt;
		const auto quarters = static_cast<std::uint32_t>(std::min<std::uint64_t>(late / (m_min_rtt / 4) + 1, 16));
		m_reorder_quarters = std::max(m_reorder_quarters, quarters);
		m_losses_since_widened = 0;
	}
	// Only a packet with messages makes the peer ack at once; an ack-only packet is acked whenever the peer next
	// sends, so its round trip says nothing.
	if (!record.ack_only && now >= record.sent_at)
	{
		sample_rtt(now - record.sent_at);
		if (!m_have_newest || protocol::newer(seq, m_newest_acked))
		{
			m_have_newest = true;
			m_newest_acked = seq;
			m_newest_rtt = now - record.sent_at;
		}
	}
	if (distance(m_resolve_from, seq) < 0x8000)
	{
		record_outcome(false);
	}
	for (const auto& [channel, id] : record.reliable)
	{
		mark_acked(channel, id);
	}
	record.reliable.clear();
}

Connection::OutMessage* Connection::unacked(ChannelId channel, std::uint16_t id) noexcept
{
	SendChannel& send = m_send[static_cast<std::size_t>(channel)];
	if (send.messages.empty())
	{
		return nullptr;
	}
	const std::uint16_t index = distance(send.messages.front().id, id);
	if (index >= send.messages.size() || send.messages[index].id != id || send.messages[index].acked)
	{
		return nullptr;
	}
	return &send.messages[index];
}

void Connection::mark_acked(ChannelId channel, std::uint16_t id)
{
	OutMessage* message = unacked(channel, id);
	if (message == nullptr)
	{
		return;
	}
	message->acked = true;
	SendChannel& send = m_send[static_cast<std::size_t>(channel)];
	while (!send.messages.empty() && send.messages.front().acked)
	{
		send.bytes -= send.messages.front().data.size();
		send.messages.pop_front();
	}
}

void Connection::detect_lost(std::uint64_t now)
{
	m_loss_deadline = 0;
	if (!m_have_newest)
	{
		return;
	}
	const std::uint64_t window = reorder_window();
	for (std::uint16_t seq = m_resolve_from; seq != m_newest_acked && distance(seq, m_newest_acked) < 0x8000; ++seq)
	{
		SentPacket& record = m_sent[seq % protocol::reliable_window];
		if (!record.used || record.seq != seq || record.acked || record.lost || record.reliable.empty())
		{
			continue;
		}
		// Sent before the newest acked one, so due by that one's round trip plus the reordering window; the
		// packets after it were sent later and are due later.
		const std::uint64_t due = record.sent_at + m_newest_rtt + window;
		if (now < due)
		{
			m_loss_deadline = due;
			return;
		}
		record.lost = true;
		for (const auto& [channel, id] : record.reliable)
		{
			// A message sent again since rides a newer packet, whose own fate decides.
			OutMessage* message = unacked(channel, id);
			if (message != nullptr && message->last_sent <= record.sent_at)
			{
				message->lost = true;
			}
		}
	}
}

std::uint64_t Connection::reorder_window() const noexcept
{
	return std::clamp(m_reorder_quarters * m_min_rtt / 4, protocol::ms, std::max(m_srtt, protocol::ms));
}

void Connection::resolve_lost_until(std::uint16_t limit)
{
	while (m_resolve_from != limit && m_resolve_from != m_next_seq)
	{
		SentPacket& record = m_sent[m_resolve_from % protocol::reliable_window];
		if (record.used && record.seq == m_resolve_from)
		{
			if (!record.acked)
			{
				record_outcome(true);
				// RFC 8985 goes back to the narrowest window after 16 real losses without a false one.
				if (record.lost && ++m_losses_since_widened >= 16)
				{
					m_reorder_quarters = 1;
					m_losses_since_widened = 0;
				}
			}
			record.used = false;
			record.reliable.clear();
		}
		// Nothing older is left to judge by it, and a seq kept for half the seq space would compare as newer.
		if (m_have_newest && m_resolve_from == m_newest_acked)
		{
			m_have_newest = false;
		}
		++m_resolve_from;
	}
}

void Connection::record_outcome(bool lost)
{
	m_loss += ((lost ? 1.0f : 0.0f) - m_loss) / 64.0f;
	m_stats->loss.store(m_loss, std::memory_order_relaxed);
}

void Connection::sample_rtt(std::uint64_t sample)
{
	// RFC 6298
	if (!m_have_rtt)
	{
		m_have_rtt = true;
		m_srtt = sample;
		m_rttvar = sample / 2;
		m_min_rtt = sample;
	}
	else
	{
		m_min_rtt = std::min(m_min_rtt, sample);
		const std::uint64_t error = m_srtt > sample ? m_srtt - sample : sample - m_srtt;
		m_rttvar = (3 * m_rttvar + error) / 4;
		m_srtt = (7 * m_srtt + sample) / 8;
	}
	m_rto = std::clamp(
		m_srtt + std::max<std::uint64_t>(protocol::ms, 4 * m_rttvar), protocol::rto_min, protocol::rto_max);
	m_stats->srtt_us.store(static_cast<std::uint32_t>(m_srtt), std::memory_order_relaxed);
	m_stats->rttvar_us.store(static_cast<std::uint32_t>(m_rttvar), std::memory_order_relaxed);
	m_stats->rto_us.store(static_cast<std::uint32_t>(m_rto), std::memory_order_relaxed);
}

std::uint64_t Connection::resend_wait(const OutMessage& message) const noexcept
{
	const std::uint32_t doublings = std::min<std::uint32_t>(message.sends - 1, 16);
	return std::min(m_rto << doublings, protocol::rto_max);
}

void Connection::refill_tokens(std::uint64_t now) noexcept
{
	if (now > m_blob_refilled)
	{
		m_blob_tokens = std::min(
			blob_capacity, m_blob_tokens + static_cast<double>(now - m_blob_refilled) * blob_rate / 1'000'000.0);
	}
	m_blob_refilled = now;
}

void Connection::flush(std::uint64_t now, Out out)
{
	refill_tokens(now);
	if (m_loss_deadline != 0 && now >= m_loss_deadline)
	{
		detect_lost(now);
	}
	PacketBuilder builder(*this, now, out);
	for (std::size_t c = 0; c < channel_count; ++c)
	{
		const auto channel = static_cast<ChannelId>(c);
		SendChannel& send = m_send[c];
		if (protocol::kind_of(channel) != ChannelKind::reliable_ordered)
		{
			while (!send.messages.empty())
			{
				OutMessage& message = send.messages.front();
				builder.add(channel, false, message.id, message.data);
				send.bytes -= message.data.size();
				send.messages.pop_front();
			}
			continue;
		}
		const std::size_t limit = std::min(send.messages.size(), protocol::reliable_window);
		for (std::size_t i = 0; i < limit; ++i)
		{
			OutMessage& message = send.messages[i];
			if (message.acked || (message.sends > 0 && !message.lost && now - message.last_sent < resend_wait(message)))
			{
				continue;
			}
			if (channel == ChannelId::blob)
			{
				const auto cost = static_cast<double>(message.data.size());
				if (m_blob_tokens < cost)
				{
					break;
				}
				m_blob_tokens -= cost;
			}
			builder.add(channel, message.more, message.id, message.data);
			if (message.sends == 0)
			{
				m_unsent_reliable -= message.data.size();
			}
			else
			{
				m_stats->resends.fetch_add(1, std::memory_order_relaxed);
			}
			++message.sends;
			message.last_sent = now;
			message.lost = false;
		}
	}
	if (!builder.sent_any() && (m_ack_pending || !m_sent_any || now - m_last_send >= protocol::keepalive))
	{
		builder.ack_only();
	}
	builder.finish();
	publish_queues();
}

std::uint64_t Connection::next_deadline(std::uint64_t now) const
{
	if (m_ack_pending || !m_sent_any)
	{
		return now;
	}
	std::uint64_t deadline = std::min(m_last_receive + protocol::link_timeout, m_last_send + protocol::keepalive);
	if (m_loss_deadline != 0)
	{
		deadline = std::min(deadline, std::max(m_loss_deadline, now));
	}
	for (std::size_t c = 0; c < channel_count && deadline > now; ++c)
	{
		const auto channel = static_cast<ChannelId>(c);
		const SendChannel& send = m_send[c];
		if (send.messages.empty())
		{
			continue;
		}
		if (protocol::kind_of(channel) != ChannelKind::reliable_ordered)
		{
			return now;
		}
		const std::size_t limit = std::min(send.messages.size(), protocol::reliable_window);
		for (std::size_t i = 0; i < limit; ++i)
		{
			const OutMessage& message = send.messages[i];
			if (message.acked)
			{
				continue;
			}
			std::uint64_t due = message.sends == 0 || message.lost ? now : message.last_sent + resend_wait(message);
			if (channel == ChannelId::blob)
			{
				// Resends pay tokens too: a due resend without them waits for the refill, not in a busy loop.
				const auto cost = static_cast<double>(message.data.size());
				if (m_blob_tokens < cost)
				{
					due = std::max(due,
						now + static_cast<std::uint64_t>(std::ceil((cost - m_blob_tokens) / blob_rate * 1'000'000.0)));
				}
			}
			deadline = std::min(deadline, std::max(due, now));
			if (deadline <= now)
			{
				break;
			}
		}
	}
	return deadline;
}

bool Connection::timed_out(std::uint64_t now) const noexcept
{
	return now - m_last_receive >= protocol::link_timeout;
}

std::uint16_t Connection::next_id(ChannelId channel) const noexcept
{
	return m_send[static_cast<std::size_t>(channel)].next_id;
}

std::uint16_t Connection::acked_through(ChannelId channel) const noexcept
{
	const SendChannel& send = m_send[static_cast<std::size_t>(channel)];
	return send.messages.empty() ? send.next_id : send.messages.front().id;
}

std::size_t Connection::pending_bytes(ChannelId channel) const noexcept
{
	return m_send[static_cast<std::size_t>(channel)].bytes;
}

std::size_t Connection::blob_in_flight_target() const noexcept
{
	const double round_trip = static_cast<double>(m_have_rtt ? m_srtt : m_rto) / 1'000'000.0;
	const double target = blob_rate * (2.0 * round_trip + 0.1);
	constexpr double low = 64.0 * 1024.0;
	// The reliable window caps what can be in flight anyway; keep a margin below it for the begin message.
	constexpr double high = static_cast<double>((protocol::reliable_window - 64) * protocol::blob_chunk);
	return static_cast<std::size_t>(std::clamp(target, low, high));
}

void Connection::publish_queues()
{
	for (std::size_t c = 0; c < channel_count; ++c)
	{
		m_stats->queued[c].store(static_cast<std::uint32_t>(m_send[c].messages.size()), std::memory_order_relaxed);
	}
	m_stats->unsent_bytes.store(m_unsent_reliable, std::memory_order_relaxed);
}

} // namespace e33::net
