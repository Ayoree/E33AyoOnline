#include "decisions.hpp"

#include "replicator.hpp"

#include <e33/core/log.hpp>
#include <e33/net/hash.hpp>
#include <e33/net/serialize.hpp>

#include <algorithm>
#include <random>
#include <utility>

namespace e33::game
{

namespace
{

constexpr std::size_t outcomes_per_message = 200; // ~55 KiB at most, under the event limit

std::uint64_t random_seed()
{
	std::random_device device;
	return (static_cast<std::uint64_t>(device()) << 32) ^ device();
}

template<typename Stream>
bool serialize_outcome(Stream& s, std::uint32_t& point, std::uint16_t& epoch, NetId& context, std::uint32_t& ordinal,
	std::vector<std::byte>& bytes)
{
	auto size = static_cast<std::uint8_t>(bytes.size());
	if (!s.u32(point) || !s.u16(epoch) || !serialize(s, context) || !s.u32(ordinal) || !s.u8(size))
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		std::span<const std::byte> view;
		if (!s.raw(view, size))
		{
			return false;
		}
		bytes.assign(view.begin(), view.end());
		return true;
	}
	else
	{
		return s.raw(bytes);
	}
}

} // namespace

std::string_view to_string(Decider decider) noexcept
{
	switch (decider)
	{
		case Decider::host:
			return "host";
		case Decider::owner:
			return "owner";
		case Decider::seeded:
			return "seeded";
		case Decider::count:
			break;
	}
	return "?";
}

Decisions::Decisions(Replicator& replicator) : m_replicator(replicator)
{}

Point Decisions::declare(std::string_view name, Decider decider)
{
	const auto id = static_cast<std::uint32_t>(net::xxh64(std::as_bytes(std::span(name.data(), name.size()))));
	if (const auto found = m_points.find(id); found != m_points.end())
	{
		if (found->second.name != name)
		{
			core::log::error("replication: the decision points {} and {} have the same id", found->second.name, name);
		}
		return { id };
	}
	State& state = m_points[id];
	state.name = std::string(name);
	state.decider = decider;
	state.seed = m_session_seed;
	return { id };
}

bool Decisions::decides(const State& state, NetId context) const
{
	switch (state.decider)
	{
		case Decider::host:
			return m_replicator.role() == Replicator::Role::host;
		case Decider::owner:
			return m_replicator.authority().owner(context) == m_replicator.local();
		case Decider::seeded:
		case Decider::count:
			break;
	}
	return false;
}

void Decisions::clear(State& state)
{
	state.late += state.waiting_count;
	state.ordinals.clear();
	state.waiting.clear();
	state.waiting_count = 0;
}

std::optional<std::vector<std::byte>> Decisions::decide(Point point, NetId context, std::span<const std::byte> local)
{
	std::vector<std::byte> own(local.begin(), local.end());
	const auto found = m_points.find(point.id);
	if (found == m_points.end() || found->second.decider == Decider::seeded || own.size() > max_outcome)
	{
		core::log::error(
			"replication: decide() on an undeclared or seeded point, or an outcome over {} bytes", max_outcome);
		return own;
	}
	State& state = found->second;
	if (!m_replicator.live())
	{
		return own;
	}
	const std::uint32_t ordinal = state.ordinals[context]++;
	if (decides(state, context))
	{
		++state.decided;
		m_pending.push_back({ point.id, state.epoch, context, ordinal, own });
		return own;
	}
	std::deque<Outcome>& waiting = state.waiting[context];
	while (!waiting.empty() && waiting.front().ordinal < ordinal)
	{
		waiting.pop_front();
		--state.waiting_count;
		++state.late;
	}
	if (!waiting.empty() && waiting.front().ordinal == ordinal)
	{
		std::vector<std::byte> taken = std::move(waiting.front().bytes);
		waiting.pop_front();
		--state.waiting_count;
		++state.hits;
		return taken;
	}
	++state.misses;
	if (!std::exchange(state.warned, true))
	{
		core::log::warn("replication: point {} missed its outcome ({} #{}); the local one is used", state.name,
			to_string(context), ordinal);
	}
	else
	{
		core::log::debug("replication: point {} missed its outcome ({} #{})", state.name, to_string(context), ordinal);
	}
	return std::nullopt;
}

std::uint64_t Decisions::draw(Point point, NetId context)
{
	const auto found = m_points.find(point.id);
	if (found == m_points.end() || found->second.decider != Decider::seeded)
	{
		core::log::error("replication: draw() on an undeclared point or one that is not seeded");
		return 0;
	}
	State& state = found->second;
	const std::uint32_t ordinal = state.ordinals[context]++;
	++state.draws;
	net::Hasher hasher(state.seed);
	hasher.value(point.id);
	hasher.value(context.kind);
	hasher.value(context.value);
	hasher.value(ordinal);
	return hasher.digest();
}

void Decisions::reset(Point point)
{
	const auto found = m_points.find(point.id);
	if (found == m_points.end() || m_replicator.role() != Replicator::Role::host)
	{
		return;
	}
	State& state = found->second;
	// Outcomes of the old scope go first
	flush();
	++state.epoch;
	clear(state);
	if (state.decider == Decider::seeded)
	{
		state.seed = random_seed();
	}
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u32(point.id);
	writer.u16(state.epoch);
	writer.u64(state.seed);
	m_replicator.send_event(
		core_subsystem, static_cast<std::uint8_t>(Replicator::Core::reset), payload, net::to_all, net::host_player);
}

void Decisions::start(std::uint64_t seed)
{
	m_session_seed = seed;
	m_pending.clear();
	for (auto& [id, state] : m_points)
	{
		clear(state);
		state.epoch = 0;
		state.seed = seed;
		state.decided = 0;
		state.hits = 0;
		state.misses = 0;
		state.late = 0;
		state.draws = 0;
		state.warned = false;
	}
}

void Decisions::outcomes(net::PlayerId from, std::span<const std::byte> payload)
{
	net::Reader reader(payload);
	std::uint16_t count = 0;
	if (!reader.u16(count))
	{
		return;
	}
	const bool relay = m_replicator.role() == Replicator::Role::host && from != net::host_player;
	std::vector<std::byte> relayed;
	net::Writer relay_writer(relayed);
	relay_writer.u16(0);
	std::uint16_t relayed_count = 0;
	for (std::uint16_t i = 0; i < count; ++i)
	{
		Outcome outcome;
		if (!serialize_outcome(reader, outcome.point, outcome.epoch, outcome.context, outcome.ordinal, outcome.bytes))
		{
			core::log::warn("replication: malformed outcomes from player {}", from);
			return;
		}
		const auto found = m_points.find(outcome.point);
		if (found == m_points.end())
		{
			continue;
		}
		State& state = found->second;
		// The host takes an owner's outcomes only for what that player owns
		if (relay && (state.decider != Decider::owner || m_replicator.authority().owner(outcome.context) != from))
		{
			++state.late;
			continue;
		}
		if (relay)
		{
			serialize_outcome(
				relay_writer, outcome.point, outcome.epoch, outcome.context, outcome.ordinal, outcome.bytes);
			++relayed_count;
		}
		if (decides(state, outcome.context))
		{
			continue;
		}
		const auto next = state.ordinals.find(outcome.context);
		if (outcome.epoch != state.epoch || (next != state.ordinals.end() && outcome.ordinal < next->second))
		{
			++state.late;
			continue;
		}
		std::deque<Outcome>& waiting = state.waiting[outcome.context];
		waiting.push_back(std::move(outcome));
		if (++state.waiting_count > max_waiting)
		{
			waiting.pop_front();
			--state.waiting_count;
			++state.late;
		}
	}
	if (relay && relayed_count != 0)
	{
		std::memcpy(relayed.data(), &relayed_count, sizeof(relayed_count));
		m_replicator.send_event(
			core_subsystem, static_cast<std::uint8_t>(Replicator::Core::outcomes), relayed, net::to_all, from);
	}
}

void Decisions::reset_from_host(std::span<const std::byte> payload)
{
	net::Reader reader(payload);
	std::uint32_t id = 0;
	std::uint16_t epoch = 0;
	std::uint64_t seed = 0;
	if (!reader.u32(id) || !reader.u16(epoch) || !reader.u64(seed) || !reader.at_end())
	{
		return;
	}
	const auto found = m_points.find(id);
	if (found == m_points.end())
	{
		return;
	}
	State& state = found->second;
	clear(state);
	state.epoch = epoch;
	if (state.decider == Decider::seeded)
	{
		state.seed = seed;
	}
}

void Decisions::flush()
{
	if (m_pending.empty() || m_replicator.role() == Replicator::Role::none)
	{
		m_pending.clear();
		return;
	}
	const std::vector<Outcome> pending = std::exchange(m_pending, {});
	for (std::size_t first = 0; first < pending.size(); first += outcomes_per_message)
	{
		const std::size_t count = std::min(outcomes_per_message, pending.size() - first);
		std::vector<std::byte> payload;
		net::Writer writer(payload);
		writer.u16(static_cast<std::uint16_t>(count));
		for (std::size_t i = first; i < first + count; ++i)
		{
			Outcome outcome = pending[i];
			serialize_outcome(writer, outcome.point, outcome.epoch, outcome.context, outcome.ordinal, outcome.bytes);
		}
		const auto type = static_cast<std::uint8_t>(Replicator::Core::outcomes);
		if (m_replicator.role() == Replicator::Role::host)
		{
			m_replicator.send_event(core_subsystem, type, payload, net::to_all, net::host_player);
		}
		else
		{
			m_replicator.send_request(core_subsystem, type, payload);
		}
	}
}

std::vector<Decisions::PointView> Decisions::view() const
{
	std::vector<PointView> out;
	out.reserve(m_points.size());
	for (const auto& [id, state] : m_points)
	{
		out.push_back({ state.name, state.decider, state.epoch, state.seed, state.decided, state.hits, state.misses,
			state.late, state.draws, state.waiting_count });
	}
	return out;
}

} // namespace e33::game
