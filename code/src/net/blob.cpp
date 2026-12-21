#include "blob.hpp"

#include <e33/net/hash.hpp>

#include <algorithm>

namespace e33::net
{

void BlobSender::add(BlobId id, std::uint32_t tag, std::shared_ptr<const std::vector<std::byte>> data, Progress done)
{
	Outgoing blob;
	blob.id = id;
	blob.tag = tag;
	blob.data = std::move(data);
	blob.done = std::move(done);
	m_queue.push_back(std::move(blob));
}

void BlobSender::pump(Connection& connection, FunctionRef<void(BlobId)> finished)
{
	using protocol::ChannelId;
	while (!m_queue.empty())
	{
		Outgoing& blob = m_queue.front();
		const std::vector<std::byte>& data = *blob.data;

		if (!blob.begun)
		{
			std::vector<std::byte> begin;
			Writer writer(begin);
			writer.enumeration(protocol::BlobKind::begin);
			writer.u32(blob.id);
			writer.u32(blob.tag);
			writer.u64(data.size());
			writer.u64(xxh64(data));
			if (!connection.queue(ChannelId::blob, begin))
			{
				return;
			}
			blob.begun = true;
		}
		// Enough queued in the connection to keep the link busy, not a copy of the whole blob.
		const std::size_t target = connection.blob_in_flight_target();
		std::vector<std::byte> chunk;
		while (blob.offset < data.size() && connection.pending_bytes(ChannelId::blob) < target)
		{
			const std::size_t take = std::min(protocol::blob_chunk, data.size() - blob.offset);
			chunk.clear();
			Writer writer(chunk);
			writer.enumeration(protocol::BlobKind::chunk);
			writer.u32(blob.id);
			writer.raw(std::span(data).subspan(blob.offset, take));
			if (!connection.queue(ChannelId::blob, chunk))
			{
				return;
			}
			blob.offset += take;
			blob.marks.push_back(Mark{ connection.next_id(ChannelId::blob), blob.offset });
		}

		const std::uint16_t acked = connection.acked_through(ChannelId::blob);
		while (!blob.marks.empty() && static_cast<std::uint16_t>(acked - blob.marks.front().id_end) < 0x8000)
		{
			blob.done->store(blob.marks.front().bytes_end, std::memory_order_relaxed);
			blob.marks.pop_front();
		}
		if (blob.offset < data.size() || !blob.marks.empty())
		{
			return;
		}
		blob.done->store(data.size(), std::memory_order_relaxed);
		const BlobId id = blob.id;
		m_queue.pop_front();
		finished(id);
	}
}

bool BlobReceiver::on_message(protocol::BlobKind kind, Reader& reader, Started started, Complete complete)
{
	switch (kind)
	{
		case protocol::BlobKind::begin:
		{
			if (m_active)
			{
				return false;
			}
			if (!reader.u32(m_id) || !reader.u32(m_tag) || !reader.u64(m_size) || !reader.u64(m_hash)
				|| !reader.at_end() || m_size > protocol::max_blob)
			{
				return false;
			}
			m_active = true;
			m_data.clear();
			m_data.reserve(static_cast<std::size_t>(m_size));
			m_done = std::make_shared<std::atomic<std::uint64_t>>(0);
			started(m_id, m_size, m_done);
			return finish_if_complete(complete);
		}
		case protocol::BlobKind::chunk:
		{
			BlobId id = 0;
			if (!m_active || !reader.u32(id) || id != m_id)
			{
				return false;
			}
			const std::span<const std::byte> bytes = reader.rest();
			if (m_data.size() + bytes.size() > m_size)
			{
				return false;
			}
			m_data.insert(m_data.end(), bytes.begin(), bytes.end());
			m_done->store(m_data.size(), std::memory_order_relaxed);
			return finish_if_complete(complete);
		}
	}
	return false;
}

bool BlobReceiver::finish_if_complete(Complete complete)
{
	if (m_data.size() < m_size)
	{
		return true;
	}
	m_active = false;
	if (xxh64(m_data) != m_hash)
	{
		return false;
	}
	complete(m_id, m_tag, std::move(m_data));
	m_data = {};
	return true;
}

} // namespace e33::net
