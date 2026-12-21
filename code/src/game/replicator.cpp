#include "replicator.hpp"

#include <e33/core/log.hpp>
#include <e33/net/serialize.hpp>

#include <algorithm>
#include <format>
#include <string>
#include <utility>

namespace e33::game
{

namespace
{

constexpr std::size_t max_link_seqs = 32;

// One of our messages the other side reports having received.
bool acknowledged(std::uint32_t seq, std::uint32_t ack, std::uint32_t ack_bits) noexcept
{
	if (ack == 0 || seq > ack)
	{
		return false;
	}
	const std::uint32_t back = ack - seq;
	return back == 0 || (back <= 32 && ((ack_bits >> (back - 1)) & 1u) != 0);
}

std::vector<std::byte> id_payload(NetId id, std::optional<net::PlayerId> player = std::nullopt)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	serialize(writer, id);
	if (player)
	{
		writer.u8(*player);
	}
	return out;
}

const std::vector<std::byte>& payload_of(const wire::Event& event) noexcept
{
	return event.payload;
}

const std::vector<std::byte>& payload_of(const wire::Forwarded& forwarded) noexcept
{
	return forwarded.request.payload;
}

} // namespace

Replicator::Replicator(Outbox& outbox) : m_outbox(outbox), m_decisions(*this)
{}

void Replicator::add(Subsystem& subsystem)
{
	m_subsystems[subsystem.id()] = &subsystem;
	std::bitset<256>& types = m_forwards[subsystem.id()];
	for (std::size_t type = 0; type < types.size(); ++type)
	{
		types[type] = subsystem.forwarded(static_cast<std::uint8_t>(type));
	}
}

net::Forward Replicator::forwarder() const
{
	return [forwards = std::make_shared<const Forwards>(m_forwards)](
			   net::PlayerId from, std::span<const std::byte> data) -> std::vector<std::byte>
	{
		if (data.size() < 3 || std::to_integer<std::uint8_t>(data[0]) != wire::request_type
			|| !(*forwards)[std::to_integer<std::uint8_t>(data[1])][std::to_integer<std::uint8_t>(data[2])])
		{
			return {};
		}
		return wire::forward(from, data);
	};
}

void Replicator::add_stream(std::uint8_t stream, Subsystem& subsystem)
{
	m_stream_owners[stream] = &subsystem;
}

std::string_view Replicator::subsystem_name(std::uint8_t id) const noexcept
{
	if (id == core_subsystem)
	{
		return "core";
	}
	const Subsystem* found = subsystem(id);
	return found != nullptr ? found->name() : "an unknown subsystem";
}

Subsystem* Replicator::subsystem(std::uint8_t id) const noexcept
{
	return id == core_subsystem ? nullptr : m_subsystems[id];
}

Replicator::Counters& Replicator::counters(std::uint8_t id) noexcept
{
	return m_counters[id];
}

void Replicator::reset_subsystems()
{
	for (Subsystem* subsystem : m_subsystems)
	{
		if (subsystem != nullptr)
		{
			subsystem->reset();
		}
	}
}

void Replicator::start_host(std::uint64_t seed)
{
	stop();
	m_role = Role::host;
	m_seed = seed;
	m_decisions.start(seed);
	core::log::info("replication: hosting");
}

void Replicator::start_client(net::PlayerId local)
{
	stop();
	m_role = Role::client;
	m_local = local;
	core::log::info("replication: a client, player {}", local);
}

void Replicator::stop()
{
	m_role = Role::none;
	m_mode = Mode::off;
	m_local = net::host_player;
	m_seq = 0;
	m_cut = 0;
	m_cut_known = false;
	m_held.clear();
	m_held_bytes = 0;
	m_overflowed = false;
	m_resync_requested = false;
	m_cut_dropped = 0;
	m_overflows = 0;
	m_malformed = 0;
	m_refused = 0;
	m_state_bytes = 0;
	m_counters = {};
	m_authority.clear();
	m_streams.clear();
	m_stale.clear();
	m_links.clear();
	m_seed = 0;
	m_decisions.start(0);
	reset_subsystems();
}

void Replicator::player_left(net::PlayerId player)
{
	if (m_role != Role::host)
	{
		return;
	}
	const std::vector<NetId> released = m_authority.release(player);
	const auto gone = [&](const StreamKey& key)
	{
		return key.first == player_id(player) || std::ranges::find(released, key.first) != released.end();
	};
	std::erase_if(m_streams,
		[&](const auto& entry)
		{
			return !entry.second.own && gone(entry.first);
		});
	m_links.erase(player);
	for (auto& [to, link] : m_links)
	{
		std::erase_if(link.sent,
			[&](const auto& entry)
			{
				return gone(entry.first);
			});
	}
	m_decisions.flush();
	for (const NetId& id : released)
	{
		send_event(core_subsystem, static_cast<std::uint8_t>(Core::grant), id_payload(id, net::host_player),
			net::to_all, net::host_player);
		core::log::info("replication: {} passes from player {}, who left, to player 0", to_string(id), player);
	}
	for (Subsystem* subsystem : m_subsystems)
	{
		if (subsystem != nullptr)
		{
			subsystem->player_left(player);
		}
	}
}

void Replicator::message(net::PlayerId from, std::span<const std::byte> data)
{
	// A session that just ended may still deliver
	if (m_role == Role::none)
	{
		return;
	}
	auto decoded = wire::decode(data);
	if (!decoded)
	{
		++m_malformed;
		core::log::warn("replication: a malformed message from player {} was dropped", from);
		return;
	}
	if (auto* event = std::get_if<wire::Event>(&*decoded))
	{
		m_traffic.subsystems[event->subsystem].in += data.size();
		if (m_role == Role::client && from == net::host_player)
		{
			on_event(std::move(*event));
		}
		else
		{
			++m_malformed;
		}
	}
	else if (const auto* request = std::get_if<wire::Request>(&*decoded))
	{
		m_traffic.subsystems[request->subsystem].in += data.size();
		if (m_role == Role::host && from != net::host_player)
		{
			on_request(from, *request);
		}
		else
		{
			++m_malformed;
		}
	}
	else if (auto* forwarded = std::get_if<wire::Forwarded>(&*decoded))
	{
		m_traffic.subsystems[forwarded->request.subsystem].in += data.size();
		if (m_role == Role::client && from == net::host_player)
		{
			on_forwarded(std::move(*forwarded));
		}
		else
		{
			++m_malformed;
		}
	}
	else if (const auto* state = std::get_if<wire::State>(&*decoded))
	{
		m_traffic.state.in += data.size();
		for (const wire::StateEntry& entry : state->entries)
		{
			m_traffic.streams[entry.stream].in += wire::encoded_size(entry);
		}
		if ((m_role == Role::host && from != net::host_player) || (m_role == Role::client && from == net::host_player))
		{
			on_state(from, *state);
		}
		else
		{
			++m_malformed;
		}
	}
}

void Replicator::send_event(std::uint8_t subsystem, std::uint8_t type, std::span<const std::byte> payload,
	net::PlayerId to, net::PlayerId origin)
{
	if (payload.size() > wire::max_payload)
	{
		core::log::error("replication: an event of {} bytes is over the limit and was not sent", payload.size());
		return;
	}
	wire::Event event{ ++m_seq, origin, subsystem, type, std::vector<std::byte>(payload.begin(), payload.end()) };
	core::log::trace("replication: event {} of {} type {}, from player {} to {}, {} bytes", event.seq,
		subsystem_name(subsystem), type, origin, to == net::to_all ? std::string("all") : std::format("player {}", to),
		payload.size());
	const std::vector<std::byte> message = wire::encode(event);
	m_outbox.send(to, net::Channel::reliable, message);
	m_traffic.subsystems[subsystem].out += message.size();
	++counters(subsystem).events_out;
}

bool Replicator::send_request(std::uint8_t subsystem, std::uint8_t type, std::span<const std::byte> payload)
{
	if (payload.size() > wire::max_payload)
	{
		core::log::error("replication: a request of {} bytes is over the limit and was not sent", payload.size());
		return false;
	}
	wire::Request request{ subsystem, type, std::vector<std::byte>(payload.begin(), payload.end()) };
	core::log::trace(
		"replication: request of {} type {} to the host, {} bytes", subsystem_name(subsystem), type, payload.size());
	const std::vector<std::byte> message = wire::encode(request);
	const bool sent = m_outbox.send(net::host_player, net::Channel::reliable, message);
	m_traffic.subsystems[subsystem].out += message.size();
	++counters(subsystem).requests_out;
	return sent;
}

void Replicator::emit(const Subsystem& from, std::uint8_t type, std::span<const std::byte> payload, net::PlayerId to,
	net::PlayerId origin)
{
	if (m_role != Role::host)
	{
		return;
	}
	// Outcomes decided before this event go first: the event may be what makes the others decide
	m_decisions.flush();
	send_event(from.id(), type, payload, to, origin);
}

bool Replicator::request(const Subsystem& from, std::uint8_t type, std::span<const std::byte> payload)
{
	if (!can_request())
	{
		return false;
	}
	m_decisions.flush();
	return send_request(from.id(), type, payload);
}

void Replicator::on_event(wire::Event event)
{
	if (m_mode == Mode::off)
	{
		return;
	}
	if (m_cut_known && event.seq <= m_cut)
	{
		++m_cut_dropped;
		core::log::trace("replication: event {} dropped: the host's snapshot has it", event.seq);
		// The events held before it are the cut's too, so only forwarded messages are held: the snapshot covers them
		m_cut_dropped += std::erase_if(m_held,
			[](const Held& held)
			{
				return std::holds_alternative<wire::Forwarded>(held);
			});
		count_held_bytes();
		return;
	}
	if (m_mode == Mode::live)
	{
		apply(event);
		return;
	}
	core::log::trace("replication: event {} of {} type {} waits for the host's game", event.seq,
		subsystem_name(event.subsystem), event.type);
	const std::size_t bytes = event.payload.size();
	keep(std::move(event), bytes);
}

void Replicator::keep(Held held, std::size_t bytes)
{
	if (m_overflowed)
	{
		return;
	}
	if (m_held.size() >= max_held_events || m_held_bytes + bytes > max_held_bytes)
	{
		core::log::warn(
			"replication: over {} events waited for the host's game; a fresh snapshot follows", m_held.size());
		m_held.clear();
		m_held_bytes = 0;
		m_overflowed = true;
		++m_overflows;
		return;
	}
	m_held_bytes += bytes;
	m_held.push_back(std::move(held));
}

void Replicator::count_held_bytes() noexcept
{
	m_held_bytes = 0;
	for (const Held& held : m_held)
	{
		m_held_bytes += std::visit(
			[](const auto& message)
			{
				return payload_of(message).size();
			},
			held);
	}
}

void Replicator::on_forwarded(wire::Forwarded forwarded)
{
	if (m_mode == Mode::off)
	{
		return;
	}
	const wire::Request& request = forwarded.request;
	if (!m_forwards[request.subsystem][request.type])
	{
		++m_malformed;
		core::log::warn("replication: player {}'s request of {} type {} came forwarded, which it does not declare",
			forwarded.origin, subsystem_name(request.subsystem), request.type);
		return;
	}
	if (m_mode == Mode::live)
	{
		apply(forwarded);
		return;
	}
	core::log::trace("replication: player {}'s forwarded request of {} type {} waits for the host's game",
		forwarded.origin, subsystem_name(request.subsystem), request.type);
	const std::size_t bytes = request.payload.size();
	keep(std::move(forwarded), bytes);
}

void Replicator::apply(const wire::Forwarded& forwarded)
{
	const wire::Request& request = forwarded.request;
	core::log::trace("replication: applies player {}'s forwarded request of {} type {}", forwarded.origin,
		subsystem_name(request.subsystem), request.type);
	++counters(request.subsystem).forwarded_in;
	if (Subsystem* target = subsystem(request.subsystem))
	{
		target->on_forwarded(forwarded.origin, request);
	}
	else
	{
		++counters(request.subsystem).dropped;
	}
}

void Replicator::apply(const wire::Event& event)
{
	core::log::trace("replication: applies event {} of {} type {} from player {}", event.seq,
		subsystem_name(event.subsystem), event.type, event.origin);
	m_seq = event.seq;
	++counters(event.subsystem).events_in;
	if (event.subsystem == core_subsystem)
	{
		core_event(event);
	}
	else if (Subsystem* target = subsystem(event.subsystem))
	{
		target->on_event(event);
	}
	else
	{
		++counters(event.subsystem).dropped;
	}
}

void Replicator::on_request(net::PlayerId from, const wire::Request& request)
{
	core::log::trace("replication: request of {} type {} from player {}, {} bytes", subsystem_name(request.subsystem),
		request.type, from, request.payload.size());
	++counters(request.subsystem).requests_in;
	if (request.subsystem == core_subsystem)
	{
		core_request(from, request);
	}
	else if (Subsystem* target = subsystem(request.subsystem))
	{
		target->on_request(from, request);
	}
	else
	{
		++counters(request.subsystem).dropped;
	}
}

void Replicator::on_state(net::PlayerId from, const wire::State& state)
{
	if (!live())
	{
		return;
	}
	Link& link = m_links[from];
	if (state.seq == 1 && link.received != 0)
	{
		// The other side started its link over (a client entering the host's game again): what it had is gone
		link = Link{};
	}
	if (state.seq > link.received)
	{
		const std::uint32_t shift = state.seq - link.received;
		const std::uint64_t had
			= (static_cast<std::uint64_t>(link.received_bits) << 1) | (link.received != 0 ? 1u : 0u);
		link.received_bits = shift > 32 ? 0 : static_cast<std::uint32_t>(had << (shift - 1));
		link.received = state.seq;
	}
	// An empty message only acknowledges and needs no answer, unless it is a client saying it is there
	link.ack_due = link.ack_due || !state.entries.empty() || state.ack == 0;
	for (auto& [key, sent] : link.sent)
	{
		if (!sent.acked
			&& std::ranges::any_of(sent.seqs,
				[&](std::uint32_t seq)
				{
					return acknowledged(seq, state.ack, state.ack_bits);
				}))
		{
			sent.acked = true;
		}
	}
	for (const wire::StateEntry& entry : state.entries)
	{
		Subsystem* owner = m_stream_owners[entry.stream];
		if (owner == nullptr)
		{
			++m_malformed;
			continue;
		}
		const net::PlayerId player = m_authority.owner(entry.id);
		// The host takes only what the sender owns; a client skips its own streams coming back
		if ((m_role == Role::host && player != from) || (m_role == Role::client && player == m_local))
		{
			if (m_role == Role::host)
			{
				++counters(owner->id()).dropped;
			}
			continue;
		}
		const StreamKey key{ entry.id, entry.stream };
		if (const auto known = m_streams.find(key);
			known != m_streams.end() && known->second.entries != 0 && entry.host_time_us <= known->second.host_time_us)
		{
			// The same stamp is a resend; an older one is not
			if (entry.host_time_us < known->second.host_time_us && m_stale[key]++ == 0)
			{
				core::log::debug("replication: {} stream {} from player {} is stamped {} us, older than the {} us kept",
					to_string(entry.id), entry.stream, from, entry.host_time_us, known->second.host_time_us);
			}
			continue;
		}
		if (const auto stale = m_stale.find(key); stale != m_stale.end())
		{
			core::log::debug("replication: {} stream {} is newer again after {} older entries", to_string(entry.id),
				entry.stream, stale->second);
			m_stale.erase(stale);
		}
		store(key, entry.bytes, entry.host_time_us, false);
		owner->on_state(entry.id, entry.stream, entry.bytes, entry.host_time_us);
	}
}

void Replicator::core_event(const wire::Event& event)
{
	net::Reader reader(event.payload);
	switch (static_cast<Core>(event.type))
	{
		case Core::grant:
		{
			NetId id;
			std::uint8_t player = 0;
			if (serialize(reader, id) && reader.u8(player) && reader.at_end())
			{
				m_authority.set(id, player);
				// As the host's grant: the new owner's first entry may be stamped before the old one's last
				std::erase_if(m_streams,
					[&](const auto& entry)
					{
						return entry.first.first == id;
					});
				return;
			}
			break;
		}
		case Core::refused:
			++m_refused;
			return;
		case Core::outcomes:
			m_decisions.outcomes(net::host_player, event.payload);
			return;
		case Core::reset:
			m_decisions.reset_from_host(event.payload);
			return;
		case Core::own:
			break;
	}
	++m_malformed;
}

void Replicator::core_request(net::PlayerId from, const wire::Request& request)
{
	net::Reader reader(request.payload);
	switch (static_cast<Core>(request.type))
	{
		case Core::own:
		{
			NetId id;
			if (!serialize(reader, id) || !reader.at_end())
			{
				break;
			}
			const Policy* policy = nullptr;
			if (const auto found = m_id_policies.find(id); found != m_id_policies.end())
			{
				policy = &found->second;
			}
			else if (const auto by_kind = m_kind_policies.find(id.kind); by_kind != m_kind_policies.end())
			{
				policy = &by_kind->second;
			}
			if (policy != nullptr && (*policy)(id, from))
			{
				grant(id, from);
			}
			else
			{
				++m_refused;
				m_decisions.flush();
				send_event(core_subsystem, static_cast<std::uint8_t>(Core::refused), id_payload(id), from, from);
			}
			return;
		}
		case Core::outcomes:
			m_decisions.outcomes(from, request.payload);
			return;
		case Core::grant:
		case Core::refused:
		case Core::reset:
			break;
	}
	++m_malformed;
}

void Replicator::allow_ownership(NetId id, Policy policy)
{
	m_id_policies[id] = std::move(policy);
}

void Replicator::allow_ownership(Kind kind, Policy policy)
{
	m_kind_policies[kind] = std::move(policy);
}

void Replicator::grant(NetId id, net::PlayerId player)
{
	if (m_role != Role::host || m_authority.owner(id) == player)
	{
		return;
	}
	const net::PlayerId previous = m_authority.owner(id);
	m_authority.set(id, player);
	std::erase_if(m_streams,
		[&](const auto& entry)
		{
			return entry.first.first == id;
		});
	m_decisions.flush();
	send_event(
		core_subsystem, static_cast<std::uint8_t>(Core::grant), id_payload(id, player), net::to_all, net::host_player);
	core::log::info("replication: {} passes from player {} to player {}", to_string(id), previous, player);
}

void Replicator::ask_ownership(NetId id)
{
	if (can_request())
	{
		m_decisions.flush();
		send_request(core_subsystem, static_cast<std::uint8_t>(Core::own), id_payload(id));
	}
}

SnapshotCut Replicator::cut()
{
	SnapshotCut cut{ m_seq, m_seed, m_authority.entries(), {} };
	for (const Subsystem* subsystem : m_subsystems)
	{
		if (subsystem == nullptr)
		{
			continue;
		}
		std::vector<std::byte> bytes;
		subsystem->write_cut(bytes);
		if (!bytes.empty())
		{
			cut.subsystems.push_back({ subsystem->id(), std::move(bytes) });
		}
	}
	return cut;
}

void Replicator::hold()
{
	if (m_role != Role::client)
	{
		return;
	}
	m_mode = Mode::holding;
	m_cut_known = false;
	m_held.clear();
	m_held_bytes = 0;
	m_overflowed = false;
}

void Replicator::cut_received(const SnapshotCut& cut)
{
	if (m_role != Role::client)
	{
		return;
	}
	m_mode = Mode::holding;
	m_cut = cut.events_through;
	m_cut_known = true;
	// Everything held up to the last event the snapshot has: a forwarded message among them came before its time
	auto last = m_held.end();
	for (auto held = m_held.begin(); held != m_held.end(); ++held)
	{
		if (const auto* event = std::get_if<wire::Event>(&*held); event != nullptr && event->seq <= m_cut)
		{
			last = held;
		}
	}
	if (last != m_held.end())
	{
		m_cut_dropped += static_cast<std::uint64_t>(std::distance(m_held.begin(), last) + 1);
		m_held.erase(m_held.begin(), std::next(last));
	}
	count_held_bytes();
	m_authority.load(cut.owners);
	m_seed = cut.seed;
	m_decisions.start(cut.seed);
	m_streams.clear();
	m_stale.clear();
	m_links.clear();
	reset_subsystems();
	for (const SubsystemCut& state : cut.subsystems)
	{
		if (Subsystem* subsystem = this->subsystem(state.subsystem))
		{
			subsystem->read_cut(state.bytes);
		}
	}
}

void Replicator::in_game()
{
	if (m_role != Role::client)
	{
		return;
	}
	m_mode = Mode::live;
	std::vector<Held> held = std::exchange(m_held, {});
	m_held_bytes = 0;
	for (const Held& message : held)
	{
		std::visit(
			[this](const auto& kept)
			{
				apply(kept);
			},
			message);
	}
	if (std::exchange(m_overflowed, false))
	{
		m_resync_requested = true;
	}
}

void Replicator::out_of_game()
{
	if (m_role != Role::client)
	{
		return;
	}
	m_mode = Mode::off;
	m_cut_known = false;
	m_held.clear();
	m_held_bytes = 0;
	m_overflowed = false;
	m_streams.clear();
	m_stale.clear();
	m_links.clear();
}

void Replicator::store(const StreamKey& key, std::span<const std::byte> bytes, std::uint64_t host_time_us, bool own)
{
	Entry& stored = m_streams[key];
	if (stored.entries != 0 && !std::ranges::equal(stored.bytes, bytes))
	{
		std::swap(stored.previous, stored.bytes);
		stored.previous_time_us = stored.host_time_us;
		stored.has_previous = true;
	}
	stored.bytes.assign(bytes.begin(), bytes.end());
	stored.host_time_us = host_time_us;
	stored.own = own;
	++stored.entries;
}

void Replicator::forget_sent(NetId id, std::uint8_t stream, net::PlayerId to)
{
	if (const auto link = m_links.find(to); m_role == Role::host && link != m_links.end())
	{
		link->second.sent.erase({ id, stream });
	}
}

void Replicator::forget_received(NetId id, std::uint8_t stream)
{
	if (m_role != Role::client)
	{
		return;
	}
	if (const auto kept = m_streams.find({ id, stream }); kept != m_streams.end() && !kept->second.own)
	{
		m_streams.erase(kept);
		m_stale.erase({ id, stream });
	}
}

// The streams `to` lacks: a changed value until acknowledged, an unchanged acknowledged one never. A link that
// carries nothing still acknowledges what it received, and a client says it is there until the host answers.
void Replicator::send_state(net::PlayerId to, Link& link)
{
	std::vector<wire::StateEntry> entries;
	std::vector<StreamKey> keys;
	link.left_out = 0;
	for (const auto& [key, stored] : m_streams)
	{
		const bool sends = stored.own || (m_role == Role::host && m_authority.owner(key.first) != to);
		if (!sends || (m_role == Role::host && !m_stream_owners[key.second]->sends_to(key.first, key.second, to)))
		{
			continue;
		}
		Sent& sent = link.sent[key];
		const bool same = std::ranges::equal(sent.bytes, stored.bytes);
		if (same && sent.acked)
		{
			sent.left_out = true;
			++link.left_out;
			continue;
		}
		if (!same)
		{
			// Resuming after a quiet time: the old value held until its last stamp
			if (sent.acked && sent.left_out && stored.has_previous && std::ranges::equal(stored.previous, sent.bytes))
			{
				entries.push_back({ key.first, key.second, stored.previous_time_us, stored.previous });
				keys.push_back(key);
			}
			sent.bytes = stored.bytes;
			sent.seqs.clear();
			sent.acked = false;
		}
		sent.left_out = false;
		entries.push_back({ key.first, key.second, stored.host_time_us, stored.bytes });
		keys.push_back(key);
	}
	const bool hello = m_role == Role::client && link.received == 0;
	if (entries.empty() && !link.ack_due && !hello)
	{
		return;
	}
	std::vector<std::span<const wire::StateEntry>> parts = wire::split_states(entries);
	if (parts.empty())
	{
		parts.emplace_back();
		++link.empty;
	}
	std::size_t at = 0;
	for (const std::span<const wire::StateEntry> part : parts)
	{
		const wire::State state{ link.next_seq++, link.received, link.received_bits,
			std::vector<wire::StateEntry>(part.begin(), part.end()) };
		for (std::size_t i = 0; i < part.size(); ++i, ++at)
		{
			std::vector<std::uint32_t>& seqs = link.sent[keys[at]].seqs;
			if (seqs.size() == max_link_seqs)
			{
				seqs.erase(seqs.begin());
			}
			seqs.push_back(state.seq);
			m_traffic.streams[part[i].stream].out += wire::encoded_size(part[i]);
		}
		const std::vector<std::byte> message = wire::encode(state);
		m_outbox.send(to, net::Channel::state, message);
		m_state_bytes += message.size();
		m_traffic.state.out += message.size();
	}
	link.ack_due = false;
}

void Replicator::roll_traffic(std::uint64_t now_us)
{
	if (!m_second_us)
	{
		m_second_us = now_us;
		m_traffic_at_second = m_traffic;
		return;
	}
	if (now_us < *m_second_us + 1'000'000)
	{
		return;
	}
	const std::uint64_t elapsed_us = now_us - *m_second_us;
	const auto per_second = [&](const Bytes& total, const Bytes& at)
	{
		return Bytes{ (total.out - at.out) * 1'000'000 / elapsed_us, (total.in - at.in) * 1'000'000 / elapsed_us };
	};
	for (std::size_t i = 0; i < m_traffic.subsystems.size(); ++i)
	{
		m_rates.subsystems[i] = per_second(m_traffic.subsystems[i], m_traffic_at_second.subsystems[i]);
		m_rates.streams[i] = per_second(m_traffic.streams[i], m_traffic_at_second.streams[i]);
	}
	m_rates.state = per_second(m_traffic.state, m_traffic_at_second.state);
	m_traffic_at_second = m_traffic;
	m_second_us = now_us;
}

void Replicator::tick(std::uint64_t host_time_us, std::uint64_t now_us)
{
	roll_traffic(now_us);
	m_state_bytes = 0;
	if (m_role == Role::none)
	{
		return;
	}
	m_decisions.flush();
	if (!live())
	{
		return;
	}

	std::vector<wire::StateEntry> entries;
	for (Subsystem* subsystem : m_subsystems)
	{
		if (subsystem == nullptr)
		{
			continue;
		}
		const std::size_t first = entries.size();
		subsystem->write_state(entries);
		for (std::size_t i = first; i < entries.size();)
		{
			const wire::StateEntry& entry = entries[i];
			if (m_stream_owners[entry.stream] != subsystem || entry.bytes.size() > wire::max_state_bytes
				|| m_authority.owner(entry.id) != m_local)
			{
				core::log::warn("replication: {} wrote a stream entry it may not send ({}, stream {})",
					subsystem->name(), to_string(entry.id), entry.stream);
				entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(i));
				continue;
			}
			store({ entry.id, entry.stream }, entry.bytes, host_time_us, true);
			++i;
		}
	}
	if (m_role == Role::host)
	{
		for (auto& [to, link] : m_links)
		{
			send_state(to, link);
		}
	}
	else
	{
		send_state(net::host_player, m_links[net::host_player]);
	}
}

bool Replicator::take_resync_request() noexcept
{
	return std::exchange(m_resync_requested, false);
}

Replicator::View Replicator::view() const
{
	View view;
	view.role = m_role;
	view.mode = m_mode;
	view.seq = m_seq;
	view.cut = m_cut;
	view.held = m_held.size();
	view.cut_dropped = m_cut_dropped;
	view.overflows = m_overflows;
	view.malformed = m_malformed;
	view.refused = m_refused;
	view.state_bytes = m_state_bytes;
	view.owners = m_authority.entries();
	for (std::size_t id = 0; id < m_counters.size(); ++id)
	{
		const Counters& counters = m_counters[id];
		const Subsystem* subsystem = m_subsystems[id];
		if (id != core_subsystem && subsystem == nullptr)
		{
			continue;
		}
		view.subsystems.push_back({ id == core_subsystem ? std::string("core") : std::string(subsystem->name()),
			counters.events_in, counters.events_out, counters.requests_in, counters.requests_out, counters.forwarded_in,
			counters.dropped });
		view.traffic.push_back(
			{ view.subsystems.back().name, std::nullopt, { m_traffic.subsystems[id], m_rates.subsystems[id] } });
	}
	for (std::size_t stream = 0; stream < m_stream_owners.size(); ++stream)
	{
		const Subsystem* owner = m_stream_owners[stream];
		if (owner == nullptr && m_traffic.streams[stream] == Bytes{})
		{
			continue;
		}
		view.traffic.push_back({ owner != nullptr ? std::string(owner->name()) : std::string("an unknown subsystem"),
			static_cast<std::uint8_t>(stream), { m_traffic.streams[stream], m_rates.streams[stream] } });
	}
	view.state = { m_traffic.state, m_rates.state };
	for (const auto& [key, stored] : m_streams)
	{
		view.streams.push_back(
			{ key.first, key.second, stored.own, stored.bytes.size(), stored.entries, stored.host_time_us });
	}
	for (const auto& [player, link] : m_links)
	{
		const auto acknowledged = static_cast<std::size_t>(std::ranges::count_if(link.sent,
			[](const auto& entry)
			{
				return entry.second.acked;
			}));
		view.links.push_back({ player, link.next_seq - 1, link.received, acknowledged, link.left_out, link.empty });
	}
	view.points = m_decisions.view();
	return view;
}

std::string_view to_string(Replicator::Role role) noexcept
{
	switch (role)
	{
		case Replicator::Role::none:
			return "none";
		case Replicator::Role::host:
			return "host";
		case Replicator::Role::client:
			return "client";
	}
	return "?";
}

std::string_view to_string(Replicator::Mode mode) noexcept
{
	switch (mode)
	{
		case Replicator::Mode::off:
			return "off";
		case Replicator::Mode::holding:
			return "holding";
		case Replicator::Mode::live:
			return "live";
	}
	return "?";
}

} // namespace e33::game
