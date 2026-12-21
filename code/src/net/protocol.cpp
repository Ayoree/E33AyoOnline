#include "protocol.hpp"

namespace e33::net::protocol
{

EndReason to_end_reason(DisconnectReason reason) noexcept
{
	switch (reason)
	{
		case DisconnectReason::left:
			return EndReason::left;
		case DisconnectReason::host_closed:
			return EndReason::host_closed;
		case DisconnectReason::timeout:
			return EndReason::timeout;
		case DisconnectReason::receive_overflow:
			return EndReason::receive_overflow;
		case DisconnectReason::no_free_character:
			return EndReason::no_free_character;
		case DisconnectReason::protocol_error:
			break;
	}
	return EndReason::protocol_error;
}

std::optional<Header> read_header(Reader& reader) noexcept
{
	std::uint32_t read_magic = 0;
	Header header;
	if (!reader.u32(read_magic) || read_magic != magic || !reader.u16(header.version)
		|| !reader.enumeration(header.type))
	{
		return std::nullopt;
	}
	return header;
}

void write_header(Writer& writer, PacketType type)
{
	writer.u32(magic);
	writer.u16(version);
	writer.enumeration(type);
}

std::vector<std::byte> encode_roster(const std::vector<RosterEntry>& roster)
{
	std::vector<std::byte> out;
	Writer writer(out);
	writer.enumeration(ControlKind::roster);
	writer.varint(roster.size());
	for (const RosterEntry& entry : roster)
	{
		writer.u8(entry.id);
		writer.string(entry.name, max_name_bytes);
		writer.u8(entry.is_host ? 1 : 0);
		writer.u8(entry.away ? 1 : 0);
	}
	return out;
}

std::optional<std::vector<RosterEntry>> decode_roster(Reader& reader)
{
	std::uint64_t count = 0;
	if (!reader.varint(count) || count > 255)
	{
		return std::nullopt;
	}
	std::vector<RosterEntry> roster(static_cast<std::size_t>(count));
	for (RosterEntry& entry : roster)
	{
		std::uint8_t is_host = 0;
		std::uint8_t away = 0;
		if (!reader.u8(entry.id) || !reader.string(entry.name, max_name_bytes) || !reader.u8(is_host)
			|| !reader.u8(away))
		{
			return std::nullopt;
		}
		entry.is_host = is_host != 0;
		entry.away = away != 0;
	}
	return roster;
}

std::vector<std::byte> encode_roster_stats(const std::vector<RosterStatsEntry>& stats)
{
	std::vector<std::byte> out;
	Writer writer(out);
	writer.enumeration(ControlKind::roster_stats);
	writer.varint(stats.size());
	for (const RosterStatsEntry& entry : stats)
	{
		writer.u8(entry.id);
		writer.u32(entry.rtt_ms);
		writer.f32(entry.loss);
	}
	return out;
}

std::optional<std::vector<RosterStatsEntry>> decode_roster_stats(Reader& reader)
{
	std::uint64_t count = 0;
	if (!reader.varint(count) || count > 255)
	{
		return std::nullopt;
	}
	std::vector<RosterStatsEntry> stats(static_cast<std::size_t>(count));
	for (RosterStatsEntry& entry : stats)
	{
		if (!reader.u8(entry.id) || !reader.u32(entry.rtt_ms) || !reader.f32(entry.loss))
		{
			return std::nullopt;
		}
	}
	return stats;
}

} // namespace e33::net::protocol
