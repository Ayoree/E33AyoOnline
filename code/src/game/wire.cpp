#include "wire.hpp"

#include <e33/net/serialize.hpp>

namespace e33::game::wire
{

namespace
{

constexpr std::size_t state_header_size = 1 + 4 + 4 + 4 + 1;
constexpr std::size_t entry_header_size = net_id_size + 1 + 8 + 1;
constexpr std::size_t max_entries = 255;

template<typename Stream> bool serialize_entry(Stream& s, StateEntry& entry)
{
	if constexpr (!Stream::reading)
	{
		if (entry.bytes.size() > max_state_bytes)
		{
			return false;
		}
	}
	auto size = static_cast<std::uint8_t>(entry.bytes.size());
	if (!serialize(s, entry.id) || !s.u8(entry.stream) || !s.u64(entry.host_time_us) || !s.u8(size))
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		std::span<const std::byte> bytes;
		if (!s.raw(bytes, size))
		{
			return false;
		}
		entry.bytes.assign(bytes.begin(), bytes.end());
		return true;
	}
	else
	{
		return s.raw(entry.bytes);
	}
}

std::vector<std::byte> state_message(const State& state)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	writer.u8(state_type);
	writer.u32(state.seq);
	writer.u32(state.ack);
	writer.u32(state.ack_bits);
	writer.u8(static_cast<std::uint8_t>(state.entries.size()));
	for (StateEntry entry : state.entries)
	{
		serialize_entry(writer, entry);
	}
	return out;
}

} // namespace

bool is_replication(std::span<const std::byte> data) noexcept
{
	if (data.empty())
	{
		return false;
	}
	const auto type = std::to_integer<std::uint8_t>(data.front());
	return type == event_type || type == request_type || type == state_type || type == forwarded_type;
}

std::vector<std::byte> encode(const Message& message)
{
	if (const auto* state = std::get_if<State>(&message))
	{
		return state_message(*state);
	}
	std::vector<std::byte> out;
	net::Writer writer(out);
	if (const auto* event = std::get_if<Event>(&message))
	{
		writer.u8(event_type);
		writer.u32(event->seq);
		writer.u8(event->origin);
		writer.u8(event->subsystem);
		writer.u8(event->type);
		writer.raw(event->payload);
	}
	else if (const auto* request = std::get_if<Request>(&message))
	{
		writer.u8(request_type);
		writer.u8(request->subsystem);
		writer.u8(request->type);
		writer.raw(request->payload);
	}
	else if (const auto* forwarded = std::get_if<Forwarded>(&message))
	{
		writer.u8(forwarded_type);
		writer.u8(forwarded->origin);
		writer.u8(forwarded->request.subsystem);
		writer.u8(forwarded->request.type);
		writer.raw(forwarded->request.payload);
	}
	return out;
}

std::vector<std::byte> forward(net::PlayerId origin, std::span<const std::byte> data)
{
	if (data.size() < 3 || std::to_integer<std::uint8_t>(data.front()) != request_type || data.size() - 3 > max_payload)
	{
		return {};
	}
	std::vector<std::byte> out;
	out.reserve(data.size() + 1);
	out.push_back(static_cast<std::byte>(forwarded_type));
	out.push_back(static_cast<std::byte>(origin));
	out.insert(out.end(), data.begin() + 1, data.end());
	return out;
}

std::optional<Message> decode(std::span<const std::byte> data)
{
	net::Reader reader(data);
	std::uint8_t type = 0;
	if (!reader.u8(type))
	{
		return std::nullopt;
	}
	if (type == event_type)
	{
		Event event;
		if (!reader.u32(event.seq) || !reader.u8(event.origin) || !reader.u8(event.subsystem) || !reader.u8(event.type)
			|| reader.remaining() > max_payload)
		{
			return std::nullopt;
		}
		const auto rest = reader.rest();
		event.payload.assign(rest.begin(), rest.end());
		return event;
	}
	if (type == request_type)
	{
		Request request;
		if (!reader.u8(request.subsystem) || !reader.u8(request.type) || reader.remaining() > max_payload)
		{
			return std::nullopt;
		}
		const auto rest = reader.rest();
		request.payload.assign(rest.begin(), rest.end());
		return request;
	}
	if (type == forwarded_type)
	{
		Forwarded forwarded;
		if (!reader.u8(forwarded.origin) || !reader.u8(forwarded.request.subsystem)
			|| !reader.u8(forwarded.request.type) || reader.remaining() > max_payload)
		{
			return std::nullopt;
		}
		const auto rest = reader.rest();
		forwarded.request.payload.assign(rest.begin(), rest.end());
		return forwarded;
	}
	if (type == state_type)
	{
		State state;
		std::uint8_t count = 0;
		if (!reader.u32(state.seq) || !reader.u32(state.ack) || !reader.u32(state.ack_bits) || !reader.u8(count))
		{
			return std::nullopt;
		}
		state.entries.resize(count);
		for (StateEntry& entry : state.entries)
		{
			if (!serialize_entry(reader, entry))
			{
				return std::nullopt;
			}
		}
		if (!reader.at_end())
		{
			return std::nullopt;
		}
		return state;
	}
	return std::nullopt;
}

std::vector<std::span<const StateEntry>> split_states(std::span<const StateEntry> entries)
{
	std::vector<std::span<const StateEntry>> parts;
	std::size_t first = 0;
	std::size_t size = state_header_size;
	for (std::size_t i = 0; i < entries.size(); ++i)
	{
		const std::size_t entry_size = encoded_size(entries[i]);
		if (i > first && (size + entry_size > net::max_state_message || i - first == max_entries))
		{
			parts.push_back(entries.subspan(first, i - first));
			first = i;
			size = state_header_size;
		}
		size += entry_size;
	}
	if (first < entries.size())
	{
		parts.push_back(entries.subspan(first));
	}
	return parts;
}

std::size_t encoded_size(const StateEntry& entry) noexcept
{
	return entry_header_size + entry.bytes.size();
}

} // namespace e33::game::wire
