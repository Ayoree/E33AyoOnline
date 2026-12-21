#include "world_hits.hpp"

#include <e33/core/log.hpp>
#include <e33/net/serialize.hpp>

#include <algorithm>
#include <utility>

namespace e33::game
{

namespace
{

void write_vector(net::Writer& writer, const std::array<float, 3>& vector)
{
	for (const float value : vector)
	{
		writer.f32(value);
	}
}

bool read_vector(net::Reader& reader, std::array<float, 3>& vector)
{
	return std::ranges::all_of(vector,
		[&](float& value)
		{
			return reader.f32(value);
		});
}

std::string subject(const WorldHit& hit)
{
	return hit.by_path() ? hit.path : to_string(hit.target);
}

} // namespace

std::string_view to_string(WorldHit::Kind kind) noexcept
{
	switch (kind)
	{
		case WorldHit::Kind::damage:
			return "break";
		case WorldHit::Kind::prop:
			return "prop hit";
		case WorldHit::Kind::crush:
			return "crush";
		case WorldHit::Kind::aim:
			return "aim hit";
		case WorldHit::Kind::obstacle:
			return "obstacle";
		case WorldHit::Kind::animation:
			return "animation";
		case WorldHit::Kind::bark:
			return "bark";
	}
	return "?";
}

std::vector<std::byte> encode(const WorldHit& hit)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	if (hit.by_path())
	{
		writer.string(hit.path, WorldHit::max_path_bytes);
		return out;
	}
	NetId target = hit.target;
	serialize(writer, target);
	switch (hit.kind)
	{
		case WorldHit::Kind::damage:
			write_vector(writer, hit.point);
			break;
		case WorldHit::Kind::prop:
			write_vector(writer, hit.point);
			write_vector(writer, hit.rotation);
			break;
		case WorldHit::Kind::crush:
		case WorldHit::Kind::obstacle:
		case WorldHit::Kind::animation:
		case WorldHit::Kind::bark:
			break;
		case WorldHit::Kind::aim:
			write_vector(writer, hit.point);
			writer.u8(hit.disabled ? 1 : 0);
			break;
	}
	return out;
}

std::optional<WorldHit> decode_hit(std::uint8_t type, std::span<const std::byte> payload)
{
	if (type == 0 || type > WorldHit::kinds)
	{
		return std::nullopt;
	}
	WorldHit hit;
	hit.kind = static_cast<WorldHit::Kind>(type);
	net::Reader reader(payload);
	if (hit.by_path())
	{
		if (!reader.string(hit.path, WorldHit::max_path_bytes) || hit.path.empty() || !reader.at_end())
		{
			return std::nullopt;
		}
		return hit;
	}
	if (!serialize(reader, hit.target) || hit.target.kind != Kind::placed)
	{
		return std::nullopt;
	}
	bool ok = true;
	switch (hit.kind)
	{
		case WorldHit::Kind::damage:
			ok = read_vector(reader, hit.point);
			break;
		case WorldHit::Kind::prop:
			ok = read_vector(reader, hit.point) && read_vector(reader, hit.rotation);
			break;
		case WorldHit::Kind::crush:
		case WorldHit::Kind::obstacle:
		case WorldHit::Kind::animation:
		case WorldHit::Kind::bark:
			break;
		case WorldHit::Kind::aim:
		{
			std::uint8_t disabled = 0;
			ok = read_vector(reader, hit.point) && reader.u8(disabled) && disabled <= 1;
			hit.disabled = disabled != 0;
			break;
		}
	}
	if (!ok || !reader.at_end())
	{
		return std::nullopt;
	}
	return hit;
}

WorldHits::WorldHits(Replicator& replicator, WorldHitGame& game, Callbacks callbacks)
	: m_replicator(replicator), m_game(game), m_callbacks(std::move(callbacks))
{}

WorldHits::KindCounts& WorldHits::counts(WorldHit::Kind kind) noexcept
{
	return m_view.kinds[static_cast<std::size_t>(kind) - 1];
}

void WorldHits::set_in_game(bool in_game)
{
	m_in_game = in_game;
}

void WorldHits::started(const std::optional<WorldHit>& hit)
{
	if (m_depth++ == 0 && !m_replaying && hit && !loaded_replay(*hit))
	{
		send(*hit);
	}
}

void WorldHits::ended(const std::optional<WorldHit>& hit)
{
	if (m_depth > 0 && --m_depth == 0 && !m_replaying && hit && !loaded_replay(*hit))
	{
		send(*hit);
	}
}

bool WorldHits::loaded_replay(const WorldHit& hit)
{
	const auto loading = std::ranges::find(m_loading, hit);
	if (loading == m_loading.end())
	{
		return false;
	}
	m_loading.erase(loading);
	core::log::trace(
		"world hits: another player's {} of {} started here once loaded", to_string(hit.kind), subject(hit));
	return true;
}

void WorldHits::send(const WorldHit& hit)
{
	const auto type = static_cast<std::uint8_t>(hit.kind);
	if (m_replicator.role() == Replicator::Role::host)
	{
		++counts(hit.kind).sent;
		core::log::trace("world hits: this machine's {} of {} sent", to_string(hit.kind), subject(hit));
		m_replicator.emit(*this, type, encode(hit));
	}
	else if (m_replicator.role() == Replicator::Role::client && m_in_game
			 && m_replicator.request(*this, type, encode(hit)))
	{
		++counts(hit.kind).sent;
		core::log::trace("world hits: this machine's {} of {} sent", to_string(hit.kind), subject(hit));
	}
}

void WorldHits::replay(const WorldHit& hit)
{
	m_replaying = true;
	const WorldHitGame::Replayed replayed = m_game.replay(hit);
	m_replaying = false;
	KindCounts& count = counts(hit.kind);
	switch (replayed)
	{
		case WorldHitGame::Replayed::done:
			++count.replayed;
			core::log::trace("world hits: another player's {} of {} replayed", to_string(hit.kind), subject(hit));
			return;
		case WorldHitGame::Replayed::not_loaded:
			++count.not_loaded;
			return;
		case WorldHitGame::Replayed::broken:
			++count.broken;
			core::log::trace(
				"world hits: another player's {} of {}: broken here already", to_string(hit.kind), subject(hit));
			return;
		case WorldHitGame::Replayed::failed:
			++count.failed;
			core::log::warn(
				"world hits: another player's {} of {} could not be replayed", to_string(hit.kind), subject(hit));
			return;
		case WorldHitGame::Replayed::busy:
			++count.busy;
			core::log::debug("world hits: another player's {} of {}: this game cannot show it now", to_string(hit.kind),
				subject(hit));
			return;
		case WorldHitGame::Replayed::loading:
			++count.replayed;
			// A load that never ends leaves its entry until newer ones push it out
			if (m_loading.size() == max_loading)
			{
				m_loading.erase(m_loading.begin());
			}
			m_loading.push_back(hit);
			core::log::trace(
				"world hits: another player's {} of {} loads here first", to_string(hit.kind), subject(hit));
			return;
	}
}

void WorldHits::on_event(const wire::Event& event)
{
	const auto hit = decode_hit(event.type, event.payload);
	if (!hit)
	{
		++m_view.malformed;
		core::log::warn("world hits: a malformed event of type {} was dropped", event.type);
		return;
	}
	// Its origin's own: played there already
	if (event.origin != m_replicator.local())
	{
		replay(*hit);
	}
}

void WorldHits::on_request(net::PlayerId from, const wire::Request& request)
{
	const auto hit = decode_hit(request.type, request.payload);
	if (!hit)
	{
		++m_view.malformed;
		core::log::warn("world hits: a malformed request of type {} from player {} was dropped", request.type, from);
		return;
	}
	const std::vector<net::PlayerId> in_game = m_callbacks.clients_in_game();
	if (std::ranges::find(in_game, from) == in_game.end())
	{
		return;
	}
	replay(*hit);
	m_replicator.emit(*this, request.type, request.payload, net::to_all, from);
}

} // namespace e33::game
