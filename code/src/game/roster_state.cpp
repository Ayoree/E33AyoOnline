#include "roster_state.hpp"

#include "roster.hpp"

#include <e33/core/log.hpp>
#include <e33/net/serialize.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <ranges>

namespace e33::game
{

namespace
{

enum class Type : std::uint8_t
{
	write = 1,
	removal, // a client's: the party its team page took a member out of
};

bool same_names(std::span<const std::string> a, std::span<const std::string> b) noexcept
{
	return std::ranges::equal(a, b,
		[](const std::string& x, const std::string& y)
		{
			return same_character(x, y);
		});
}

const CharacterRoster::Member* member_of(const CharacterRoster& roster, std::string_view name) noexcept
{
	const auto found = std::ranges::find_if(roster.members,
		[&](const CharacterRoster::Member& member)
		{
			return same_character(member.name, name);
		});
	return found != roster.members.end() ? &*found : nullptr;
}

// The kinds whose writers are the characters manager's: they wait for one
bool needs_manager(RosterKind kind) noexcept
{
	return kind == RosterKind::member || kind == RosterKind::exclusion || kind == RosterKind::health;
}

bool put_name(net::Writer& writer, const std::string& name)
{
	return !name.empty() && writer.string(name, max_character_name);
}

bool get_name(net::Reader& reader, std::string& name)
{
	return reader.string(name, max_character_name) && !name.empty();
}

bool put_names(net::Writer& writer, const std::vector<std::string>& names)
{
	if (names.size() > max_roster_names)
	{
		return false;
	}
	writer.u8(static_cast<std::uint8_t>(names.size()));
	return std::ranges::all_of(names,
		[&](const std::string& name)
		{
			return put_name(writer, name);
		});
}

bool get_names(net::Reader& reader, std::vector<std::string>& names)
{
	std::uint8_t count = 0;
	if (!reader.u8(count) || count > max_roster_names)
	{
		return false;
	}
	names.resize(count);
	return std::ranges::all_of(names,
		[&](std::string& name)
		{
			return get_name(reader, name);
		});
}

bool get_bool(net::Reader& reader, bool& value)
{
	std::uint8_t byte = 0;
	if (!reader.u8(byte) || byte > 1)
	{
		return false;
	}
	value = byte != 0;
	return true;
}

bool valid_hp(double hp) noexcept
{
	return std::isfinite(hp) && hp >= 0;
}

// The payload of a write. Empty when it cannot go: a name empty or over the limit, too many names, a joined member's
// state empty or over the limit, an HP not finite or below 0.
std::vector<std::byte> encode_write(const RosterWrite& write)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	writer.u8(static_cast<std::uint8_t>(write.kind));
	bool fits = true;
	switch (write.kind)
	{
		case RosterKind::member:
			fits = put_name(writer, write.name);
			writer.u8(write.in ? 1 : 0);
			if (write.in)
			{
				fits = fits && !write.state.empty() && writer.bytes(write.state, max_roster_state);
			}
			break;
		case RosterKind::party:
		case RosterKind::companions:
			fits = put_names(writer, write.names);
			break;
		case RosterKind::exclusion:
			fits = put_name(writer, write.name);
			writer.u8(write.in ? 1 : 0);
			break;
		case RosterKind::health:
			fits = put_name(writer, write.name) && valid_hp(write.hp);
			writer.f64(write.hp);
			break;
	}
	if (!fits)
	{
		out.clear();
	}
	return out;
}

std::optional<RosterWrite> decode_write(std::span<const std::byte> payload)
{
	net::Reader reader(payload);
	std::uint8_t kind = 0;
	if (!reader.u8(kind) || kind < static_cast<std::uint8_t>(RosterKind::member)
		|| kind > static_cast<std::uint8_t>(RosterKind::companions))
	{
		return std::nullopt;
	}
	RosterWrite write;
	write.kind = static_cast<RosterKind>(kind);
	bool read = false;
	switch (write.kind)
	{
		case RosterKind::member:
			read = get_name(reader, write.name) && get_bool(reader, write.in)
				   && (!write.in || (reader.bytes(write.state, max_roster_state) && !write.state.empty()));
			break;
		case RosterKind::party:
		case RosterKind::companions:
			read = get_names(reader, write.names);
			break;
		case RosterKind::exclusion:
			read = get_name(reader, write.name) && get_bool(reader, write.in);
			break;
		case RosterKind::health:
			read = get_name(reader, write.name) && reader.f64(write.hp) && valid_hp(write.hp);
			break;
	}
	if (!read || !reader.at_end())
	{
		return std::nullopt;
	}
	return write;
}

std::string names_text(const std::vector<std::string>& names)
{
	if (names.empty())
	{
		return "none";
	}
	std::string out;
	for (const std::string& name : names)
	{
		if (!out.empty())
		{
			out += ", ";
		}
		out += name;
	}
	return out;
}

} // namespace

std::vector<RosterWrite> roster_changes(const CharacterRoster& before, const CharacterRoster& after,
	std::span<const std::pair<std::string, std::vector<std::byte>>> joining)
{
	std::vector<RosterWrite> out;
	for (const CharacterRoster::Member& member : before.members)
	{
		if (member_of(after, member.name) == nullptr)
		{
			out.push_back(member_left(member.name));
		}
	}
	for (const CharacterRoster::Member& member : after.members)
	{
		if (member_of(before, member.name) != nullptr)
		{
			continue;
		}
		const auto latest = joining | std::views::reverse;
		const auto state = std::ranges::find_if(latest,
			[&](const auto& joined)
			{
				return same_character(joined.first, member.name);
			});
		if (state == latest.end())
		{
			core::log::warn("roster: {} joined with no state read from its call: not sent", member.name);
			continue;
		}
		out.push_back(member_joined(member.name, state->second));
	}
	// Those brought back first: one at a time, a receiver never has every character excluded, which its
	// ValidateCharacterExclusions would answer by bringing the first back
	for (const bool excluded : { false, true })
	{
		for (const CharacterRoster::Member& member : after.members)
		{
			const CharacterRoster::Member* earlier = member_of(before, member.name);
			if (earlier != nullptr && earlier->excluded != member.excluded && member.excluded == excluded)
			{
				out.push_back(exclusion_write(member.name, excluded));
			}
		}
	}
	if (!same_names(before.party, after.party))
	{
		out.push_back(party_write(after.party));
	}
	for (const CharacterRoster::Member& member : after.members)
	{
		const CharacterRoster::Member* earlier = member_of(before, member.name);
		if (earlier != nullptr && earlier->hp != member.hp)
		{
			out.push_back(health_write(member.name, member.hp));
		}
	}
	if (!same_names(before.companions, after.companions))
	{
		out.push_back(companions_write(after.companions));
	}
	return out;
}

bool roster_holds(const CharacterRoster& roster, const RosterWrite& write)
{
	switch (write.kind)
	{
		case RosterKind::member:
			return (member_of(roster, write.name) != nullptr) == write.in;
		case RosterKind::party:
			return same_names(roster.party, write.names);
		case RosterKind::exclusion:
		{
			const CharacterRoster::Member* member = member_of(roster, write.name);
			return member != nullptr && member->excluded == write.in;
		}
		case RosterKind::health:
		{
			const CharacterRoster::Member* member = member_of(roster, write.name);
			return member != nullptr && member->hp == write.hp;
		}
		case RosterKind::companions:
			return same_names(roster.companions, write.names);
	}
	return false;
}

bool toggle_takes_out(const CharacterRoster& roster, std::string_view character) noexcept
{
	return roster.party.size() > 1 && contains_character(roster.party, character)
		   && std::ranges::any_of(roster.party,
			   [&](const std::string& other)
			   {
				   const CharacterRoster::Member* member = member_of(roster, other);
				   return !same_character(other, character) && member != nullptr && member->hp > 0;
			   });
}

RosterState::RosterState(Replicator& replicator, RosterGame& game, std::function<bool()> in_battle,
	std::function<bool()> in_copy, std::function<void()> distribute)
	: m_replicator(replicator), m_game(game), m_in_battle(std::move(in_battle)), m_in_copy(std::move(in_copy)),
	  m_distribute(std::move(distribute))
{}

void RosterState::writer_started(Writer writer)
{
	if (m_depth++ != 0)
	{
		return;
	}
	m_span = Span{};
	m_span.writer = writer;
	// What a shared battle writes, every machine in it makes itself; a cinematic's copy, its origin sends
	m_span.own = m_applying || m_heals != 0 || m_in_battle() || m_in_copy();
	if (!m_span.own)
	{
		m_span.before = m_game.read();
	}
}

void RosterState::member_joining(std::string name, std::vector<std::byte> state)
{
	if (m_depth != 0 && !m_span.own)
	{
		m_span.joining.emplace_back(std::move(name), std::move(state));
	}
}

void RosterState::writer_ended()
{
	if (m_depth == 0 || --m_depth != 0)
	{
		return;
	}
	const Span span = std::exchange(m_span, Span{});
	if (span.own)
	{
		return;
	}
	const std::optional<CharacterRoster> after = m_game.read();
	if (!span.before || !after)
	{
		core::log::warn("roster: a writer's call with no GameInstance to read: nothing sent");
		return;
	}
	bool shared_out = false;
	for (const RosterWrite& write : roster_changes(*span.before, *after, span.joining))
	{
		send(write, span.writer);
		shared_out = shared_out || (write.kind != RosterKind::health && write.kind != RosterKind::companions);
	}
	if (shared_out && m_replicator.role() == Replicator::Role::host)
	{
		m_distribute();
	}
}

void RosterState::heal_started()
{
	++m_heals;
}

void RosterState::heal_ended()
{
	if (m_heals != 0)
	{
		--m_heals;
	}
}

void RosterState::send(const RosterWrite& write, Writer writer)
{
	const std::vector<std::byte> payload = encode_write(write);
	if (payload.empty())
	{
		core::log::warn("roster: {} was not sent: a name empty or over {} bytes, over {} names, a state empty or over "
						"{} bytes, or an HP below 0",
			describe(write), max_character_name, max_roster_names, max_roster_state);
		return;
	}
	if (m_replicator.role() == Replicator::Role::host)
	{
		m_replicator.emit(*this, static_cast<std::uint8_t>(Type::write), payload);
	}
	else
	{
		const Type type
			= writer == Writer::party_removal && write.kind == RosterKind::party ? Type::removal : Type::write;
		if (!m_replicator.request(*this, static_cast<std::uint8_t>(type), payload))
		{
			return;
		}
	}
	core::log::trace("roster: sent {}", describe(write));
	record(m_replicator.local(), write, State::sent);
	++m_counts.sent;
}

void RosterState::on_event(const wire::Event& event)
{
	auto write = event.type == static_cast<std::uint8_t>(Type::write) ? decode_write(event.payload) : std::nullopt;
	if (!write)
	{
		++m_counts.malformed;
		core::log::warn("roster: a malformed event of type {} from the host was dropped", event.type);
		return;
	}
	// Echoes included, so that the host's order wins
	receive({ event.origin, std::move(*write) });
}

void RosterState::on_request(net::PlayerId from, const wire::Request& request)
{
	const bool taken_out = request.type == static_cast<std::uint8_t>(Type::removal);
	auto write = request.type == static_cast<std::uint8_t>(Type::write) || taken_out ? decode_write(request.payload)
																					 : std::nullopt;
	if (!write || (taken_out && write->kind != RosterKind::party))
	{
		++m_counts.malformed;
		core::log::warn("roster: a malformed request of type {} from player {} was dropped", request.type, from);
		return;
	}
	if (taken_out)
	{
		removal({ from, std::move(*write) });
		return;
	}
	receive({ from, std::move(*write) });
}

void RosterState::removal(Pending pending)
{
	const std::optional<CharacterRoster> now = m_game.read();
	const bool takes_out = now
						   && std::ranges::any_of(now->party,
							   [&](const std::string& member)
							   {
								   return !contains_character(pending.write.names, member);
							   });
	if (!takes_out)
	{
		receive(std::move(pending));
		return;
	}
	core::log::info("roster: player {}'s team page took a member out of the party ({}): refused, only the host does",
		pending.origin, describe(pending.write));
	count(State::refused);
	record(pending.origin, pending.write, State::refused);
	// Its own game took the member out already: the host's party puts it back
	m_replicator.emit(
		*this, static_cast<std::uint8_t>(Type::write), encode_write(party_write(now->party)), pending.origin);
}

void RosterState::receive(Pending pending)
{
	// The party and the companions are the GameInstance's, but go in order behind what waits
	if (m_held.empty() && (!needs_manager(pending.write.kind) || m_game.ready()))
	{
		settle(pending, false);
		return;
	}
	core::log::trace(
		"roster: {} from player {} held for a characters manager", describe(pending.write), pending.origin);
	record(pending.origin, pending.write, State::held);
	m_held.push_back(std::move(pending));
}

void RosterState::tick()
{
	while (!m_held.empty() && (!needs_manager(m_held.front().write.kind) || m_game.ready()))
	{
		const Pending next = std::move(m_held.front());
		m_held.pop_front();
		settle(next, true);
	}
}

void RosterState::settle(const Pending& pending, bool was_held)
{
	const State state = apply(pending.write);
	if (state == State::failed)
	{
		core::log::warn("roster: {} from player {} failed here", describe(pending.write), pending.origin);
	}
	else
	{
		core::log::trace("roster: {} from player {}: {}", describe(pending.write), pending.origin, to_string(state));
	}
	count(state);
	record(pending.origin, pending.write, state, was_held);
	// What the host holds already, it sent when it changed or its snapshot carried
	if (m_replicator.role() != Replicator::Role::host || state != State::applied)
	{
		return;
	}
	m_replicator.emit(
		*this, static_cast<std::uint8_t>(Type::write), encode_write(pending.write), net::to_all, pending.origin);
	if (pending.write.kind != RosterKind::health && pending.write.kind != RosterKind::companions)
	{
		m_distribute();
	}
}

RosterState::State RosterState::apply(const RosterWrite& write)
{
	if (const std::optional<CharacterRoster> now = m_game.read(); now && roster_holds(*now, write))
	{
		return State::equal;
	}
	m_applying = true;
	const bool called = m_game.write(write);
	m_applying = false;
	// A member the manager could not spawn
	const std::optional<CharacterRoster> after = m_game.read();
	return called && after && roster_holds(*after, write) ? State::applied : State::failed;
}

void RosterState::count(State state)
{
	switch (state)
	{
		case State::applied:
			++m_counts.applied;
			break;
		case State::equal:
			++m_counts.equal;
			break;
		case State::failed:
			++m_counts.failed;
			break;
		case State::dropped:
			++m_counts.dropped;
			break;
		case State::refused:
			++m_counts.refused;
			break;
		case State::sent:
		case State::held:
			break;
	}
}

void RosterState::reset()
{
	// The snapshot this machine starts over from holds them: the host applied each before sending it
	for (const Pending& pending : m_held)
	{
		count(State::dropped);
		record(pending.origin, pending.write, State::dropped, true);
	}
	m_held.clear();
}

void RosterState::record(net::PlayerId origin, const RosterWrite& write, State state, bool was_held)
{
	RosterWrite change{ write.kind, write.name, write.in, {}, write.names, write.hp };
	if (was_held)
	{
		// Its held line is the oldest: held changes settle in order
		auto oldest = m_records | std::views::reverse;
		const auto line = std::ranges::find_if(oldest,
			[&](const Record& held)
			{
				return held.state == State::held && held.origin == origin && held.change == change;
			});
		if (line != oldest.end())
		{
			line->state = state;
			return;
		}
	}
	m_records.push_front({ origin, std::move(change), state });
	if (m_records.size() > roster_changes_kept)
	{
		m_records.pop_back();
	}
}

RosterState::View RosterState::view() const
{
	View view = m_counts;
	view.changes.assign(m_records.begin(), m_records.end());
	view.held = m_held.size();
	return view;
}

std::string_view to_string(RosterKind kind) noexcept
{
	switch (kind)
	{
		case RosterKind::member:
			return "member";
		case RosterKind::party:
			return "party";
		case RosterKind::exclusion:
			return "exclusion";
		case RosterKind::health:
			return "health";
		case RosterKind::companions:
			return "external companions";
	}
	return "unknown";
}

std::string_view to_string(RosterState::State state) noexcept
{
	switch (state)
	{
		case RosterState::State::sent:
			return "sent";
		case RosterState::State::applied:
			return "applied";
		case RosterState::State::equal:
			return "equal";
		case RosterState::State::failed:
			return "failed";
		case RosterState::State::held:
			return "held";
		case RosterState::State::dropped:
			return "dropped";
		case RosterState::State::refused:
			return "refused";
	}
	return "unknown";
}

std::string value_text(const RosterWrite& write)
{
	switch (write.kind)
	{
		case RosterKind::member:
			return write.in ? "joined" : "left";
		case RosterKind::party:
		case RosterKind::companions:
			return names_text(write.names);
		case RosterKind::exclusion:
			return write.in ? "excluded" : "back";
		case RosterKind::health:
			return std::format("{}", write.hp);
	}
	return {};
}

std::string describe(const RosterWrite& write)
{
	switch (write.kind)
	{
		case RosterKind::member:
		case RosterKind::exclusion:
			return std::format("{} {}", write.name, value_text(write));
		case RosterKind::health:
			return std::format("{} HP {}", write.name, value_text(write));
		case RosterKind::party:
		case RosterKind::companions:
			return std::format("{} = {}", to_string(write.kind), value_text(write));
	}
	return {};
}

} // namespace e33::game
