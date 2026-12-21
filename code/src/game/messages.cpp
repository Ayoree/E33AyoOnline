#include "messages.hpp"

#include <e33/net/serialize.hpp>

namespace e33::game
{

namespace
{

enum class Type : std::uint8_t
{
	prepared = 1,
	status,
	loaded,
	verdict,
	resync,
	travel,
	check,
	checked,
};

template<typename E> bool in_range(E value) noexcept
{
	return static_cast<std::uint8_t>(value) < static_cast<std::uint8_t>(E::count);
}

template<typename Stream> bool serialize_hashes(Stream& s, Hashes& hashes)
{
	for (std::uint64_t& hash : hashes)
	{
		if (!s.u64(hash))
		{
			return false;
		}
	}
	return true;
}

template<typename Stream> bool serialize_cut(Stream& s, SnapshotCut& cut)
{
	auto count = static_cast<std::uint16_t>(cut.owners.size());
	if (!s.u32(cut.events_through) || !s.u64(cut.seed) || !s.u16(count) || count > max_snapshot_owners)
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		cut.owners.resize(count);
	}
	for (Owner& owner : cut.owners)
	{
		if (!serialize(s, owner.id) || !s.u8(owner.player))
		{
			return false;
		}
	}
	auto subsystems = static_cast<std::uint8_t>(cut.subsystems.size());
	if (!s.u8(subsystems))
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		cut.subsystems.resize(subsystems);
	}
	for (SubsystemCut& subsystem : cut.subsystems)
	{
		if (!s.u8(subsystem.subsystem) || !s.bytes(subsystem.bytes, max_subsystem_cut))
		{
			return false;
		}
	}
	return true;
}

template<typename Stream> bool serialize(Stream&, Prepared&)
{
	return true;
}

template<typename Stream> bool serialize(Stream& s, Status& m)
{
	std::uint8_t held = m.held ? 1 : 0;
	if (!s.enumeration(m.state) || !s.enumeration(m.busy) || !in_range(m.state) || !in_range(m.busy) || !s.u8(held)
		|| held > 1)
	{
		return false;
	}
	m.held = held == 1;
	return true;
}

template<typename Stream> bool serialize(Stream& s, Loaded& m)
{
	return s.u32(m.snapshot) && s.enumeration(m.result) && in_range(m.result) && serialize_hashes(s, m.hashes);
}

template<typename Stream> bool serialize(Stream& s, Verdict& m)
{
	std::uint8_t out_of_sync = m.out_of_sync ? 1 : 0;
	if (!s.u32(m.snapshot) || !s.u8(m.differing) || !s.u8(out_of_sync) || out_of_sync > 1)
	{
		return false;
	}
	m.out_of_sync = out_of_sync == 1;
	return true;
}

template<typename Stream> bool serialize(Stream&, Resync&)
{
	return true;
}

template<typename Stream> bool serialize(Stream& s, Travel& m)
{
	return s.u32(m.snapshot);
}

template<typename Stream> bool serialize(Stream& s, Check& m)
{
	std::uint8_t whole = m.whole ? 1 : 0;
	if (!s.u32(m.id) || !s.u32(m.events_through) || !s.u8(whole) || whole > 1)
	{
		return false;
	}
	m.whole = whole == 1;
	return true;
}

template<typename Stream> bool serialize(Stream& s, Checked& m)
{
	return s.u32(m.id) && serialize_hashes(s, m.hashes) && s.u32(m.events_through);
}

template<typename T> constexpr Type type_of() noexcept
{
	if constexpr (std::is_same_v<T, Prepared>)
	{
		return Type::prepared;
	}
	else if constexpr (std::is_same_v<T, Status>)
	{
		return Type::status;
	}
	else if constexpr (std::is_same_v<T, Loaded>)
	{
		return Type::loaded;
	}
	else if constexpr (std::is_same_v<T, Verdict>)
	{
		return Type::verdict;
	}
	else if constexpr (std::is_same_v<T, Resync>)
	{
		return Type::resync;
	}
	else if constexpr (std::is_same_v<T, Travel>)
	{
		return Type::travel;
	}
	else if constexpr (std::is_same_v<T, Check>)
	{
		return Type::check;
	}
	else
	{
		return Type::checked;
	}
}

template<typename T> std::optional<Message> read_body(net::Reader& reader)
{
	T message;
	if (!serialize(reader, message) || !reader.at_end())
	{
		return std::nullopt;
	}
	return message;
}

} // namespace

std::vector<std::byte> encode(const Message& message)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	std::visit(
		[&]<typename T>(const T& body)
		{
			T copy = body;
			writer.u8(static_cast<std::uint8_t>(type_of<T>()));
			serialize(writer, copy);
		},
		message);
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
	switch (static_cast<Type>(type))
	{
		case Type::prepared:
			return read_body<Prepared>(reader);
		case Type::status:
			return read_body<Status>(reader);
		case Type::loaded:
			return read_body<Loaded>(reader);
		case Type::verdict:
			return read_body<Verdict>(reader);
		case Type::resync:
			return read_body<Resync>(reader);
		case Type::travel:
			return read_body<Travel>(reader);
		case Type::check:
			return read_body<Check>(reader);
		case Type::checked:
			return read_body<Checked>(reader);
	}
	return std::nullopt;
}

std::vector<std::byte> encode_snapshot(const SnapshotHeader& header, std::span<const std::byte> gvas)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	SnapshotHeader copy = header;
	writer.u32(copy.id);
	serialize_hashes(writer, copy.hashes);
	writer.string(copy.map, max_map_name);
	serialize_cut(writer, copy.cut);
	writer.u8(copy.travel ? 1 : 0);
	if (copy.travel)
	{
		writer.string(copy.travel->level, max_map_name);
		writer.string(copy.travel->spawn_point, max_map_name);
		writer.u8(copy.travel->load ? 1 : 0);
	}
	writer.u32(static_cast<std::uint32_t>(gvas.size()));
	writer.raw(gvas);
	return out;
}

std::optional<SnapshotView> decode_snapshot(std::span<const std::byte> blob)
{
	if (blob.size() > max_snapshot_bytes)
	{
		return std::nullopt;
	}
	net::Reader reader(blob);
	SnapshotView view;
	std::uint32_t size = 0;
	std::uint8_t travel = 0;
	if (!reader.u32(view.header.id) || !serialize_hashes(reader, view.header.hashes)
		|| !reader.string(view.header.map, max_map_name) || !serialize_cut(reader, view.header.cut)
		|| !reader.u8(travel) || travel > 1)
	{
		return std::nullopt;
	}
	if (travel == 1)
	{
		Destination destination;
		std::uint8_t load = 0;
		if (!reader.string(destination.level, max_map_name) || !reader.string(destination.spawn_point, max_map_name)
			|| !reader.u8(load) || load > 1)
		{
			return std::nullopt;
		}
		destination.load = load == 1;
		view.header.travel = std::move(destination);
	}
	if (!reader.u32(size) || size == 0 || !reader.raw(view.gvas, size) || !reader.at_end())
	{
		return std::nullopt;
	}
	return view;
}

std::string_view to_string(HostState state) noexcept
{
	switch (state)
	{
		case HostState::preparing:
			return "preparing";
		case HostState::waiting_safe:
			return "waiting for a safe moment";
		case HostState::loading:
			return "loading";
		case HostState::in_game:
			return "in game";
		case HostState::out_of_sync:
			return "out of sync";
		case HostState::count:
			break;
	}
	return "?";
}

std::string_view to_string(Busy busy) noexcept
{
	switch (busy)
	{
		case Busy::none:
			return "none";
		case Busy::no_game:
			return "no game loaded";
		case Busy::battle:
			return "in battle";
		case Busy::map_change:
			return "changing map";
		case Busy::area_change:
			return "changing area";
		case Busy::save_or_load:
			return "saving or loading";
		case Busy::game_action:
			return "in a scene";
		case Busy::dialogue:
			return "in a dialogue";
		case Busy::menu:
			return "in a menu";
		case Busy::not_on_ground:
			return "not on the ground";
		case Busy::count:
			break;
	}
	return "?";
}

std::string_view to_string(LoadResult result) noexcept
{
	switch (result)
	{
		case LoadResult::ok:
			return "ok";
		case LoadResult::bad_header:
			return "the host's save does not match this game";
		case LoadResult::rejected:
			return "the game could not read the host's save";
		case LoadResult::failed:
			return "loading failed";
		case LoadResult::content_missing:
			return "the host's save needs content this game does not have";
		case LoadResult::timeout:
			return "loading took too long";
		case LoadResult::count:
			break;
	}
	return "?";
}

} // namespace e33::game
