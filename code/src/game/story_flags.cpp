#include "story_flags.hpp"

#include <e33/core/log.hpp>
#include <e33/net/serialize.hpp>

#include <cstring>

namespace e33::game
{

namespace
{

std::vector<std::byte> encode_write(const Guid& flag, bool value)
{
	std::vector<std::byte> out(flag.begin(), flag.end());
	out.push_back(std::byte{ static_cast<std::uint8_t>(value ? 1 : 0) });
	return out;
}

std::optional<std::pair<Guid, bool>> decode_write(std::span<const std::byte> payload)
{
	if (payload.size() != 17 || std::to_integer<std::uint8_t>(payload[16]) > 1)
	{
		return std::nullopt;
	}
	Guid flag;
	std::memcpy(flag.data(), payload.data(), flag.size());
	return std::pair{ flag, std::to_integer<std::uint8_t>(payload[16]) == 1 };
}

} // namespace

StoryFlags::StoryFlags(Replicator& replicator, FlagGame& game, std::function<bool()> in_copy)
	: m_replicator(replicator), m_game(game), m_in_copy(std::move(in_copy))
{}

void StoryFlags::record(const Guid& flag, bool value, net::PlayerId origin, bool applied)
{
	m_changes.push_front({ flag, value, origin, applied });
	if (m_changes.size() > flag_changes_kept)
	{
		m_changes.pop_back();
	}
}

std::optional<bool> StoryFlags::apply(const Guid& flag, bool value)
{
	const std::optional<bool> current = m_game.value(flag);
	if (!current)
	{
		++m_counts.unknown;
		core::log::warn("story flags: this game has no flag with the host's GUID");
		return std::nullopt;
	}
	if (*current == value)
	{
		++m_counts.equal;
		return false;
	}
	m_applying = true;
	const bool written = m_game.write(flag, value);
	m_applying = false;
	if (written)
	{
		++m_counts.applied;
	}
	return written;
}

void StoryFlags::written(const Guid& flag, bool value)
{
	if (m_applying || m_in_copy())
	{
		return;
	}
	const std::vector<std::byte> payload = encode_write(flag, value);
	if (m_replicator.role() == Replicator::Role::host)
	{
		m_replicator.emit(*this, static_cast<std::uint8_t>(Type::write), payload);
		++m_counts.sent;
		record(flag, value, net::host_player, true);
	}
	else if (m_replicator.request(*this, static_cast<std::uint8_t>(Type::write), payload))
	{
		++m_counts.sent;
		record(flag, value, m_replicator.local(), true);
	}
}

void StoryFlags::on_event(const wire::Event& event)
{
	const auto write
		= event.type == static_cast<std::uint8_t>(Type::write) ? decode_write(event.payload) : std::nullopt;
	if (!write)
	{
		return;
	}
	if (const auto applied = apply(write->first, write->second))
	{
		record(write->first, write->second, event.origin, *applied);
	}
}

void StoryFlags::on_request(net::PlayerId from, const wire::Request& request)
{
	const auto write
		= request.type == static_cast<std::uint8_t>(Type::write) ? decode_write(request.payload) : std::nullopt;
	if (!write)
	{
		return;
	}
	const std::optional<bool> applied = apply(write->first, write->second);
	if (!applied)
	{
		return;
	}
	record(write->first, write->second, from, *applied);
	if (*applied)
	{
		m_replicator.emit(*this, static_cast<std::uint8_t>(Type::write), encode_write(write->first, write->second),
			net::to_all, from);
		++m_counts.sent;
	}
}

StoryFlags::View StoryFlags::view() const
{
	View view = m_counts;
	view.changes.assign(m_changes.begin(), m_changes.end());
	return view;
}

} // namespace e33::game
