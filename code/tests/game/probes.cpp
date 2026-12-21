#include "probes.hpp"

#include "domains.hpp"

#include <e33/core/log.hpp>
#include <e33/net/serialize.hpp>

#include <cstring>
#include <format>
#include <string>

namespace e33::game
{

namespace
{

constexpr std::size_t max_levels = 2048;

std::vector<std::byte> encode_digests(const std::vector<Registry::LevelDigest>& digests)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	writer.u16(static_cast<std::uint16_t>(std::min(digests.size(), max_levels)));
	for (std::size_t i = 0; i < digests.size() && i < max_levels; ++i)
	{
		writer.u64(digests[i].level);
		writer.u32(digests[i].count);
		writer.u64(digests[i].hash);
	}
	return out;
}

std::optional<std::vector<Registry::LevelDigest>> decode_digests(std::span<const std::byte> payload)
{
	net::Reader reader(payload);
	std::uint16_t count = 0;
	if (!reader.u16(count) || count > max_levels)
	{
		return std::nullopt;
	}
	std::vector<Registry::LevelDigest> digests(count);
	for (Registry::LevelDigest& digest : digests)
	{
		if (!reader.u64(digest.level) || !reader.u32(digest.count) || !reader.u64(digest.hash))
		{
			return std::nullopt;
		}
	}
	if (!reader.at_end())
	{
		return std::nullopt;
	}
	return digests;
}

std::vector<std::byte> encode_values(const std::vector<std::uint64_t>& values)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	writer.u8(static_cast<std::uint8_t>(values.size()));
	for (const std::uint64_t value : values)
	{
		writer.u64(value);
	}
	return out;
}

std::optional<std::vector<std::uint64_t>> decode_values(std::span<const std::byte> payload)
{
	net::Reader reader(payload);
	std::uint8_t count = 0;
	if (!reader.u8(count) || count > values_per_roll)
	{
		return std::nullopt;
	}
	std::vector<std::uint64_t> values(count);
	for (std::uint64_t& value : values)
	{
		if (!reader.u64(value))
		{
			return std::nullopt;
		}
	}
	return reader.at_end() ? std::optional(values) : std::nullopt;
}

// "party 0123456789abcdef, ..." or why there are none
std::string describe(const ProbeGame::HashesNow& now)
{
	if (!now.hashes)
	{
		return now.error.empty() ? std::string(to_string(now.busy)) : now.error;
	}
	std::string text;
	for (std::size_t d = 0; d < domain_count; ++d)
	{
		text += std::format("{}{} {:016x}", d == 0 ? "" : ", ", to_string(static_cast<Domain>(d)), (*now.hashes)[d]);
	}
	return text;
}

std::vector<std::byte> encode_hashes(const ProbeGame::HashesNow& now)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	writer.u8(static_cast<std::uint8_t>(now.hashes ? Busy::none : now.busy));
	writer.u8(now.hashes ? 1 : 0);
	if (now.hashes)
	{
		for (const std::uint64_t hash : *now.hashes)
		{
			writer.u64(hash);
		}
	}
	return out;
}

} // namespace

Probes::Probes(Replicator& replicator, ProbeGame& game)
	: m_replicator(replicator), m_game(game), m_roll(replicator.decisions().declare("probes.roll", Decider::host)),
	  m_seeded_roll(replicator.decisions().declare("probes.seeded_roll", Decider::seeded)),
	  m_token(named_id("probes.token"))
{
	m_replicator.allow_ownership(m_token,
		[](NetId, net::PlayerId)
		{
			return true;
		});
}

void Probes::ping()
{
	const std::uint32_t number = m_next_ping++;
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u32(number);
	if (m_replicator.request(*this, static_cast<std::uint8_t>(Type::ping), payload))
	{
		m_pings[number] = m_game.now_us();
	}
}

void Probes::take_token()
{
	if (m_replicator.role() == Replicator::Role::host)
	{
		m_replicator.grant(m_token, net::host_player);
	}
	else
	{
		m_replicator.ask_ownership(m_token);
	}
}

void Probes::roll()
{
	if (m_replicator.role() != Replicator::Role::host)
	{
		return;
	}
	Decisions& decisions = m_replicator.decisions();
	decisions.reset(m_roll);
	Roll roll;
	for (std::size_t i = 0; i < values_per_roll; ++i)
	{
		roll.host.push_back(decisions.decide<std::uint32_t>(m_roll, NetId{}, m_game.random()));
	}
	roll.here = roll.host;
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::roll), encode_values(roll.host));
	add_roll(std::move(roll));
}

void Probes::seeded_roll()
{
	if (m_replicator.role() != Replicator::Role::host)
	{
		return;
	}
	Decisions& decisions = m_replicator.decisions();
	decisions.reset(m_seeded_roll);
	Roll roll;
	roll.seeded = true;
	for (std::size_t i = 0; i < values_per_roll; ++i)
	{
		roll.host.push_back(decisions.draw(m_seeded_roll, NetId{}));
	}
	roll.here = roll.host;
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::seeded_roll), encode_values(roll.host));
	add_roll(std::move(roll));
}

void Probes::compare_placed()
{
	m_sent_levels = m_game.levels();
	std::vector<Registry::LevelDigest> digests;
	for (const ProbeGame::Level& level : m_sent_levels)
	{
		digests.push_back(level.digest);
	}
	m_levels.clear();
	m_levels_compared = false;
	m_replicator.request(*this, static_cast<std::uint8_t>(Type::placed_ids), encode_digests(digests));
}

void Probes::hashes_now()
{
	m_own_hashes = m_game.hashes();
	m_hashes = {};
	core::log::info("probes: hashes now, here: {}", describe(m_own_hashes));
	m_replicator.request(*this, static_cast<std::uint8_t>(Type::hashes), {});
}

void Probes::add_roll(Roll roll)
{
	m_rolls.push_front(std::move(roll));
	if (m_rolls.size() > rolls_kept)
	{
		m_rolls.pop_back();
	}
}

void Probes::on_event(const wire::Event& event)
{
	net::Reader reader(event.payload);
	switch (static_cast<Type>(event.type))
	{
		case Type::ping:
		{
			std::uint32_t number = 0;
			if (!reader.u32(number))
			{
				return;
			}
			++m_pings_seen;
			if (event.origin == m_replicator.local())
			{
				if (const auto sent = m_pings.find(number); sent != m_pings.end())
				{
					m_ping_us = m_game.now_us() - sent->second;
					m_pings.erase(sent);
				}
			}
			return;
		}
		case Type::roll:
		case Type::seeded_roll:
		{
			const auto host = decode_values(event.payload);
			if (!host)
			{
				return;
			}
			Roll roll;
			roll.seeded = static_cast<Type>(event.type) == Type::seeded_roll;
			roll.host = *host;
			Decisions& decisions = m_replicator.decisions();
			for (std::size_t i = 0; i < host->size(); ++i)
			{
				roll.here.push_back(roll.seeded ? decisions.draw(m_seeded_roll, NetId{})
												: decisions.decide<std::uint32_t>(m_roll, NetId{}, m_game.random()));
			}
			add_roll(std::move(roll));
			return;
		}
		case Type::placed_ids:
		{
			const auto host = decode_digests(event.payload);
			if (!host)
			{
				return;
			}
			m_levels.clear();
			for (const ProbeGame::Level& level : m_sent_levels)
			{
				for (const Registry::LevelDigest& theirs : *host)
				{
					if (theirs.level == level.digest.level)
					{
						m_levels.push_back({ level.name, theirs == level.digest, level.digest.count, theirs.count });
					}
				}
			}
			m_levels_compared = true;
			return;
		}
		case Type::hashes:
		{
			std::uint8_t busy = 0;
			std::uint8_t has = 0;
			Hashes theirs{};
			if (!reader.u8(busy) || !reader.u8(has) || busy >= static_cast<std::uint8_t>(Busy::count))
			{
				return;
			}
			for (std::uint64_t& hash : theirs)
			{
				if (has == 1 && !reader.u64(hash))
				{
					return;
				}
			}
			m_hashes.done = true;
			if (!m_own_hashes.hashes)
			{
				m_hashes.reason
					= "here: "
					  + (m_own_hashes.error.empty() ? std::string(to_string(m_own_hashes.busy)) : m_own_hashes.error);
			}
			else if (has != 1)
			{
				m_hashes.reason = "the host: " + std::string(to_string(static_cast<Busy>(busy)));
			}
			else
			{
				m_hashes.differing = differing(*m_own_hashes.hashes, theirs);
			}
			return;
		}
	}
}

void Probes::on_request(net::PlayerId from, const wire::Request& request)
{
	net::Reader reader(request.payload);
	switch (static_cast<Type>(request.type))
	{
		case Type::ping:
		{
			std::uint32_t number = 0;
			if (reader.u32(number) && reader.at_end())
			{
				m_replicator.emit(*this, request.type, request.payload, net::to_all, from);
			}
			return;
		}
		case Type::placed_ids:
		{
			std::vector<Registry::LevelDigest> digests;
			for (const ProbeGame::Level& level : m_game.levels())
			{
				digests.push_back(level.digest);
			}
			m_replicator.emit(*this, request.type, encode_digests(digests), from, from);
			return;
		}
		case Type::hashes:
		{
			const ProbeGame::HashesNow now = m_game.hashes();
			core::log::info("probes: hashes now for player {}, the host: {}", from, describe(now));
			m_replicator.emit(*this, request.type, encode_hashes(now), from, from);
			return;
		}
		case Type::roll:
		case Type::seeded_roll:
			return;
	}
}

void Probes::on_state(NetId id, std::uint8_t stream, std::span<const std::byte> bytes, std::uint64_t host_time_us)
{
	if (stream != position_stream || id.kind != Kind::player || bytes.size() != sizeof(Position))
	{
		return;
	}
	PlayerPosition& entry = m_positions[static_cast<net::PlayerId>(id.value)];
	entry.player = static_cast<net::PlayerId>(id.value);
	std::memcpy(entry.position.data(), bytes.data(), sizeof(Position));
	entry.host_time_us = host_time_us;
}

void Probes::write_state(std::vector<wire::StateEntry>& out)
{
	m_local = m_game.position();
	if (!m_local)
	{
		return;
	}
	const auto bytes = std::as_bytes(std::span(*m_local));
	out.push_back({ player_id(m_replicator.local()), position_stream, 0, { bytes.begin(), bytes.end() } });
}

void Probes::reset()
{
	m_positions.clear();
	m_pings.clear();
}

void Probes::player_left(net::PlayerId player)
{
	m_positions.erase(player);
}

Probes::View Probes::view() const
{
	View view;
	view.local = m_local;
	for (const auto& [player, position] : m_positions)
	{
		view.positions.push_back(position);
	}
	view.ping_us = m_ping_us;
	view.pings_seen = m_pings_seen;
	view.token_owner = m_replicator.authority().owner(m_token);
	view.rolls.assign(m_rolls.begin(), m_rolls.end());
	view.levels = m_levels;
	view.levels_compared = m_levels_compared;
	view.hashes = m_hashes;
	return view;
}

} // namespace e33::game
