#pragma once

#include "connection.hpp"
#include "protocol.hpp"

#include <e33/net/function_ref.hpp>
#include <e33/net/serialize.hpp>
#include <e33/net/session.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

// Large blobs over the blob channel. The channel's reliability, ordering and in-flight window carry them; the
// connection's token bucket paces them.

namespace e33::net
{

class BlobSender
{
public:
	using Progress = std::shared_ptr<std::atomic<std::uint64_t>>;

	// The chunks go out one blob at a time, in the order the blobs were added.
	void add(BlobId id, std::uint32_t tag, std::shared_ptr<const std::vector<std::byte>> data, Progress done);

	// Moves chunks into the connection while its blob channel holds little, and updates the progress from the acks.
	// Calls `finished` for each blob whose every chunk is acked.
	void pump(Connection& connection, FunctionRef<void(BlobId)> finished);

	[[nodiscard]] bool empty() const noexcept
	{
		return m_queue.empty();
	}

private:
	struct Mark
	{
		std::uint16_t id_end; // the blob channel's next id after a chunk was queued
		std::uint64_t bytes_end; // the blob's bytes up to the end of that chunk
	};

	struct Outgoing
	{
		BlobId id = 0;
		std::uint32_t tag = 0;
		std::shared_ptr<const std::vector<std::byte>> data;
		Progress done;
		bool begun = false;
		std::size_t offset = 0; // bytes queued into the connection
		std::deque<Mark> marks;
	};

	std::deque<Outgoing> m_queue;
};

class BlobReceiver
{
public:
	using Started = FunctionRef<void(BlobId, std::uint64_t total, const std::shared_ptr<std::atomic<std::uint64_t>>&)>;
	using Complete = FunctionRef<void(BlobId, std::uint32_t tag, std::vector<std::byte>&&)>;

	// Handles one blob-channel message (its kind byte already read). False on a protocol error: a size over the
	// limit, a chunk without a blob, more bytes than announced, a hash mismatch.
	bool on_message(protocol::BlobKind kind, Reader& reader, Started started, Complete complete);

	[[nodiscard]] bool active() const noexcept
	{
		return m_active;
	}
	[[nodiscard]] BlobId current() const noexcept
	{
		return m_id;
	}

private:
	bool finish_if_complete(Complete complete);

	bool m_active = false;
	BlobId m_id = 0;
	std::uint32_t m_tag = 0;
	std::uint64_t m_size = 0;
	std::uint64_t m_hash = 0;
	std::vector<std::byte> m_data;
	std::shared_ptr<std::atomic<std::uint64_t>> m_done;
};

} // namespace e33::net
