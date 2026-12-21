#include "transitions.hpp"

#include <e33/core/log.hpp>
#include <e33/net/serialize.hpp>

#include <algorithm>
#include <format>
#include <span>
#include <utility>

namespace e33::game
{

namespace
{

enum class Type : std::uint8_t
{
	transition = 1,
	started,
	dropped,
	sleep, // a client's request with no payload; the host's event with the sleeper
	woke, // the same, for a sleep no travel follows
};

template<typename Stream> bool name(Stream& s, std::string& value)
{
	return s.string(value, max_transition_name);
}

template<typename Stream, std::size_t N> bool numbers(Stream& s, std::array<double, N>& values)
{
	return std::ranges::all_of(values,
		[&](double& value)
		{
			return s.f64(value);
		});
}

template<typename Stream> bool flag(Stream& s, bool& value)
{
	std::uint8_t byte = value ? 1 : 0;
	if (!s.u8(byte) || byte > 1)
	{
		return false;
	}
	value = byte != 0;
	return true;
}

// The request's payload
template<typename Stream> bool serialize(Stream& s, TransitionRequest& r)
{
	bool returns = r.returns.has_value();
	if (!s.enumeration(r.call) || (r.call != MapCall::by_name && r.call != MapCall::by_asset_name) || !name(s, r.level)
		|| !name(s, r.tag) || !s.u64(r.from) || !flag(s, returns))
	{
		return false;
	}
	if (!returns)
	{
		return true;
	}
	if constexpr (Stream::reading)
	{
		r.returns.emplace();
	}
	ReturnPoints& points = *r.returns;
	return name(s, points.tag) && numbers(s, points.world_map.rotation) && numbers(s, points.world_map.location)
		   && numbers(s, points.world_map.scale) && name(s, points.after_camp) && name(s, points.manor_level)
		   && name(s, points.manor_tag);
}

// Empty when a name is over the limit.
std::vector<std::byte> encode(TransitionRequest request)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	if (!serialize(writer, request))
	{
		out.clear();
	}
	return out;
}

std::optional<TransitionRequest> decode_request(std::span<const std::byte> payload)
{
	net::Reader reader(payload);
	TransitionRequest request;
	if (!serialize(reader, request) || !reader.at_end())
	{
		return std::nullopt;
	}
	return request;
}

std::vector<std::byte> one_byte(std::uint8_t value)
{
	return { static_cast<std::byte>(value) };
}

} // namespace

Transitions::Transitions(Replicator& replicator, TransitionGame& game) : m_replicator(replicator), m_game(game)
{}

void Transitions::requested(MapCall call, std::string level, std::string tag)
{
	if (m_requested)
	{
		core::log::info("transitions: a map change to {} while another waits for the host: skipped", level);
		return;
	}
	TransitionRequest request{ call, std::move(level), std::move(tag), m_game.map(), m_game.return_points() };
	if (!request.returns)
	{
		core::log::warn("transitions: the return points could not be read; the host keeps its own");
	}
	const std::vector<std::byte> payload = encode(request);
	if (payload.empty())
	{
		core::log::warn("transitions: a map change with a name over {} bytes was not sent", max_transition_name);
		m_game.let_go();
		woke_unsent();
		return;
	}
	if (!m_replicator.request(*this, static_cast<std::uint8_t>(Type::transition), payload))
	{
		m_game.let_go();
		woke_unsent();
		return;
	}
	core::log::info(
		"transitions: asked the host to change map to {} ({}, '{}')", request.level, to_string(call), request.tag);
	m_requested = true;
	m_slept = false;
	++m_counts.requests;
}

void Transitions::skipped()
{
	m_game.let_go();
	woke_unsent();
}

void Transitions::slept()
{
	if (m_replicator.role() == Replicator::Role::host)
	{
		core::log::info("transitions: this player went to sleep; the others are shown it");
		m_replicator.emit(*this, static_cast<std::uint8_t>(Type::sleep), one_byte(net::host_player));
		return;
	}
	if (m_replicator.request(*this, static_cast<std::uint8_t>(Type::sleep), {}))
	{
		core::log::info("transitions: this player went to sleep; told the host");
		m_slept = true;
	}
}

void Transitions::link_lost()
{
	m_slept = false;
	m_shown.clear();
	const bool requested = std::exchange(m_requested, false);
	if (std::exchange(m_faded, false) || requested)
	{
		m_game.let_go();
	}
}

void Transitions::map_changing(bool travellers)
{
	if (m_replicator.role() != Replicator::Role::host)
	{
		return;
	}
	// The GameInstance's ChangeMap lets the held fade go itself, and every client's load ends its own
	clear_sleeps();
	if (m_carrying)
	{
		if (std::exchange(m_reached, true))
		{
			return;
		}
		if (m_carrying->request.returns && !m_game.set_return_points(*m_carrying->request.returns))
		{
			core::log::warn(
				"transitions: the return points of player {}'s map change could not be written", m_carrying->requester);
		}
		if (travellers)
		{
			started(m_carrying->requester);
		}
		return;
	}
	if (m_pending)
	{
		core::log::info("transitions: player {}'s map change gave way to the host's own, which takes it along",
			m_pending->requester);
		m_pending.reset();
		++m_counts.taken_along;
	}
	if (travellers)
	{
		started(net::host_player);
	}
}

void Transitions::tick()
{
	if (!m_pending || m_replicator.role() != Replicator::Role::host)
	{
		return;
	}
	TransitionWait wait = m_game.wait();
	if (wait == TransitionWait::gameplay_paused && holds_shown_fade())
	{
		// A shown sleep's own fade, which the requester's travel ends
		wait = TransitionWait::none;
	}
	if (wait == TransitionWait::none && !m_game.in_game(m_pending->requester))
	{
		wait = TransitionWait::requester;
	}
	m_pending->wait = wait;
	if (wait != TransitionWait::none)
	{
		return;
	}
	Pending pending = *std::exchange(m_pending, std::nullopt);
	if (m_game.map() != pending.request.from)
	{
		drop(pending.requester, TransitionDrop::left);
		return;
	}
	core::log::info("transitions: changing map to {} for player {}", pending.request.level, pending.requester);
	const TransitionRequest& request = m_carrying.emplace(std::move(pending)).request;
	m_reached = false;
	m_game.change_map(request.call, request.level, request.tag);
	const net::PlayerId requester = std::exchange(m_carrying, std::nullopt)->requester;
	if (!std::exchange(m_reached, false))
	{
		drop(requester, TransitionDrop::destination);
		return;
	}
	++m_counts.carried_out;
}

std::vector<Transitions::Notice> Transitions::take_notices()
{
	return std::exchange(m_notices, {});
}

void Transitions::on_event(const wire::Event& event)
{
	const auto type = static_cast<Type>(event.type);
	if (event.payload.size() == 1)
	{
		const auto value = std::to_integer<std::uint8_t>(event.payload.front());
		if (type == Type::started)
		{
			m_notices.push_back({ Notice::Kind::started, value });
			m_counts.last_started = value;
			return;
		}
		if (type == Type::sleep)
		{
			show(value);
			return;
		}
		if (type == Type::woke)
		{
			woken(value);
			return;
		}
		if (type == Type::dropped && value >= static_cast<std::uint8_t>(TransitionDrop::busy)
			&& value <= static_cast<std::uint8_t>(TransitionDrop::destination))
		{
			const auto reason = static_cast<TransitionDrop>(value);
			++m_counts.dropped[value - 1];
			core::log::info("transitions: the host dropped this map change: {}", to_string(reason));
			if (std::exchange(m_requested, false))
			{
				m_notices.push_back({ Notice::Kind::dropped, net::host_player, reason });
				m_game.let_go();
			}
			return;
		}
	}
	++m_counts.malformed;
	core::log::warn("transitions: a malformed event of type {} from the host was dropped", event.type);
}

void Transitions::on_request(net::PlayerId from, const wire::Request& request)
{
	const auto type = static_cast<Type>(request.type);
	if ((type == Type::sleep || type == Type::woke) && request.payload.empty())
	{
		if (type == Type::woke)
		{
			wake(from);
			return;
		}
		if (!m_game.in_game(from))
		{
			core::log::info("transitions: player {} went to sleep outside the host's game; not shown", from);
			return;
		}
		if (m_game.traveling())
		{
			// Its event would reach the travellers after their load, on the new map, where nothing ends its fade
			core::log::info("transitions: player {} went to sleep during the host's travel; not shown", from);
			return;
		}
		if (std::ranges::find(m_sleepers, from) == m_sleepers.end())
		{
			core::log::info("transitions: player {} went to sleep; the others are shown it", from);
			m_sleepers.push_back(from);
			m_replicator.emit(*this, static_cast<std::uint8_t>(Type::sleep), one_byte(from));
			show(from);
		}
		return;
	}
	auto transition
		= static_cast<Type>(request.type) == Type::transition ? decode_request(request.payload) : std::nullopt;
	if (!transition)
	{
		++m_counts.malformed;
		core::log::warn("transitions: a malformed request of type {} from player {} was dropped", request.type, from);
		return;
	}
	++m_counts.requests;
	core::log::info("transitions: player {} asks to change map to {} ({}, '{}')", from, transition->level,
		to_string(transition->call), transition->tag);
	if (m_pending || m_carrying || m_game.traveling())
	{
		drop(from, TransitionDrop::busy);
		return;
	}
	if (!m_game.in_game(from))
	{
		drop(from, TransitionDrop::not_in_game);
		return;
	}
	m_pending = Pending{ from, std::move(*transition) };
}

void Transitions::reset()
{
	// The game the request was made in is gone: a client starts over from a snapshot (its travel's included), or the
	// replication stopped
	m_requested = false;
	m_slept = false;
	m_pending.reset();
	m_sleepers.clear();
	m_shown.clear();
	// A client's snapshot is loaded next, which ends a held fade its own way; a stopped replication loads nothing
	if (std::exchange(m_faded, false) && m_replicator.role() == Replicator::Role::none)
	{
		m_game.let_go();
	}
}

void Transitions::player_left(net::PlayerId player)
{
	if (m_pending && m_pending->requester == player)
	{
		core::log::info("transitions: player {} left; its map change is dropped", player);
		m_pending.reset();
	}
	wake(player);
}

void Transitions::write_cut(std::vector<std::byte>& out) const
{
	// A requester resynced while its request waits here goes on waiting for it, sending no other
	if (m_pending)
	{
		net::Writer writer(out);
		writer.u8(m_pending->requester);
	}
}

void Transitions::read_cut(std::span<const std::byte> bytes)
{
	net::Reader reader(bytes);
	std::uint8_t requester = 0;
	if (!reader.u8(requester) || !reader.at_end())
	{
		core::log::warn("transitions: the snapshot's pending request is malformed");
		return;
	}
	m_requested = requester == m_replicator.local();
}

bool Transitions::holds_shown_fade()
{
	return m_faded && m_game.holding();
}

Transitions::View Transitions::view() const
{
	View view = m_counts;
	view.pending = m_pending;
	view.requested = m_requested;
	view.sleeping = m_shown;
	view.faded = m_faded;
	return view;
}

void Transitions::drop(net::PlayerId requester, TransitionDrop reason)
{
	core::log::info("transitions: player {}'s map change dropped: {}", requester, to_string(reason));
	++m_counts.dropped[static_cast<std::size_t>(reason) - 1];
	m_replicator.emit(
		*this, static_cast<std::uint8_t>(Type::dropped), one_byte(static_cast<std::uint8_t>(reason)), requester);
	// A travel under way still takes the sleeper along; any other drop leaves its sleep with none
	if (!m_game.traveling())
	{
		wake(requester);
	}
}

void Transitions::woke_unsent()
{
	if (std::exchange(m_slept, false))
	{
		(void)m_replicator.request(*this, static_cast<std::uint8_t>(Type::woke), {});
	}
}

void Transitions::show(net::PlayerId sleeper)
{
	if (sleeper == m_replicator.local() || std::ranges::find(m_shown, sleeper) != m_shown.end())
	{
		return;
	}
	m_shown.push_back(sleeper);
	++m_counts.sleeps;
	if (!m_faded)
	{
		m_faded = m_game.show_sleep();
		core::log::info("transitions: player {} went to sleep; {}", sleeper,
			m_faded ? "its sound and fade play here" : "this machine is not free for its fade");
	}
}

void Transitions::woken(net::PlayerId sleeper)
{
	const auto erased = std::erase(m_shown, sleeper);
	if (erased != 0 && m_shown.empty() && std::exchange(m_faded, false))
	{
		core::log::info("transitions: player {}'s sleep led to no travel; its fade is let go", sleeper);
		m_game.let_go();
	}
}

void Transitions::wake(net::PlayerId sleeper)
{
	if (std::erase(m_sleepers, sleeper) == 0)
	{
		return;
	}
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::woke), one_byte(sleeper));
	woken(sleeper);
}

void Transitions::clear_sleeps()
{
	m_sleepers.clear();
	m_shown.clear();
	m_faded = false;
}

void Transitions::started(net::PlayerId player)
{
	core::log::info("transitions: player {} led the party to another area", player);
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::started), one_byte(player));
	m_notices.push_back({ Notice::Kind::started, player });
	m_counts.last_started = player;
}

std::string_view to_string(MapCall call) noexcept
{
	switch (call)
	{
		case MapCall::by_name:
			return "by name";
		case MapCall::by_asset_name:
			return "by asset name";
	}
	return "unknown";
}

std::string_view to_string(TransitionDrop reason) noexcept
{
	switch (reason)
	{
		case TransitionDrop::busy:
			return "another is under way";
		case TransitionDrop::not_in_game:
			return "not in the host's game";
		case TransitionDrop::left:
			return "the host left that map";
		case TransitionDrop::destination:
			return "the host's game cannot go there";
	}
	return "unknown";
}

std::string_view to_string(TransitionWait wait) noexcept
{
	switch (wait)
	{
		case TransitionWait::none:
			return "nothing";
		case TransitionWait::busy:
			return "busy";
		case TransitionWait::paused:
			return "paused";
		case TransitionWait::gameplay_paused:
			return "gameplay paused";
		case TransitionWait::flow:
			return "a snapshot or a check";
		case TransitionWait::requester:
			return "the requester";
	}
	return "unknown";
}

std::string wait_text(TransitionWait wait, Busy busy)
{
	if (wait == TransitionWait::busy)
	{
		return std::format("busy: {}", to_string(busy));
	}
	return std::string(to_string(wait));
}

} // namespace e33::game
