#include "progression.hpp"

#include "roster.hpp"

#include <e33/core/log.hpp>
#include <e33/net/serialize.hpp>

#include <format>
#include <limits>

namespace e33::game
{

namespace
{

enum class Type : std::uint8_t
{
	call = 1,
};

// The kinds whose owner is a character's data or its skill graph, named first in the payload
bool on_character(ProgressionKind kind) noexcept
{
	return kind <= ProgressionKind::skill_off;
}

bool put_character(net::Writer& writer, const std::string& name)
{
	return !name.empty() && writer.string(name, max_character_name);
}

bool get_character(net::Reader& reader, std::string& name)
{
	return reader.string(name, max_character_name) && !name.empty();
}

// A name that may not be empty: a Lumina's, a gear's, a skill's or a shard's
bool put_name(net::Writer& writer, const std::string& name)
{
	return !name.empty() && writer.string(name, max_progression_name);
}

bool get_name(net::Reader& reader, std::string& name)
{
	return reader.string(name, max_progression_name) && !name.empty();
}

bool read_int(net::Reader& reader, std::int32_t& out)
{
	std::int64_t value = 0;
	if (!reader.svarint(value) || value < std::numeric_limits<std::int32_t>::min()
		|| value > std::numeric_limits<std::int32_t>::max())
	{
		return false;
	}
	out = static_cast<std::int32_t>(value);
	return true;
}

// The number, the kind, then the kind's parameters. Empty when the call cannot go: a name empty where it may not be or
// over the limit, too many pairs or Luminas, an attribute out of range.
std::vector<std::byte> encode(std::uint32_t number, const ProgressionCall& call)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	writer.u32(number);
	writer.u8(static_cast<std::uint8_t>(call.kind));
	bool fits = !on_character(call.kind) || put_character(writer, call.character);
	switch (call.kind)
	{
		case ProgressionKind::attributes:
			fits = fits && call.points.size() <= max_attribute_pairs;
			writer.u8(static_cast<std::uint8_t>(call.points.size()));
			for (const auto& [attribute, points] : call.points)
			{
				fits = fits && attribute <= max_attribute;
				writer.u8(attribute);
				writer.svarint(points);
			}
			break;
		case ProgressionKind::attributes_reset:
		case ProgressionKind::lumina_point:
		case ProgressionKind::skills_reset:
			break;
		case ProgressionKind::lumina_worn:
		case ProgressionKind::lumina_off:
		case ProgressionKind::skill_learnt:
		case ProgressionKind::skill_off:
			fits = fits && put_name(writer, call.name);
			break;
		case ProgressionKind::luminas_off:
			fits = fits && call.luminas.size() <= max_lumina_list;
			writer.u8(static_cast<std::uint8_t>(call.luminas.size()));
			for (const std::string& lumina : call.luminas)
			{
				fits = put_name(writer, lumina) && fits;
			}
			break;
		case ProgressionKind::equip:
			writer.u8(call.slot_type);
			writer.svarint(call.index);
			fits = fits && put_name(writer, call.name);
			break;
		case ProgressionKind::unequip:
			writer.u8(call.slot_type);
			writer.svarint(call.index);
			break;
		case ProgressionKind::customization:
			fits = fits && writer.string(call.name, max_progression_name)
				   && writer.string(call.other, max_progression_name);
			break;
		case ProgressionKind::skill_slotted:
			fits = fits && put_name(writer, call.name);
			writer.svarint(call.index);
			break;
		case ProgressionKind::set_saved:
		case ProgressionKind::set_worn:
			fits = writer.string(call.name, max_progression_name) && put_character(writer, call.character);
			break;
		case ProgressionKind::set_renamed:
			fits = writer.string(call.name, max_progression_name) && writer.string(call.other, max_progression_name);
			break;
		case ProgressionKind::set_deleted:
			fits = writer.string(call.name, max_progression_name);
			break;
		case ProgressionKind::weapon_upgrade:
		case ProgressionKind::tint_upgrade:
			fits = put_name(writer, call.name);
			break;
	}
	if (!fits)
	{
		out.clear();
	}
	return out;
}

struct Decoded
{
	std::uint32_t number = 0;
	ProgressionCall call;
};

std::optional<Decoded> decode(std::uint8_t type, std::span<const std::byte> payload)
{
	net::Reader reader(payload);
	Decoded out;
	std::uint8_t kind = 0;
	if (type != static_cast<std::uint8_t>(Type::call) || !reader.u32(out.number) || out.number == 0 || !reader.u8(kind)
		|| kind < static_cast<std::uint8_t>(ProgressionKind::attributes)
		|| kind > static_cast<std::uint8_t>(ProgressionKind::tint_upgrade))
	{
		return std::nullopt;
	}
	ProgressionCall& call = out.call;
	call.kind = static_cast<ProgressionKind>(kind);
	bool read = !on_character(call.kind) || get_character(reader, call.character);
	switch (call.kind)
	{
		case ProgressionKind::attributes:
		{
			std::uint8_t pairs = 0;
			read = read && reader.u8(pairs) && pairs <= max_attribute_pairs;
			for (std::uint8_t i = 0; read && i < pairs; ++i)
			{
				auto& [attribute, points] = call.points.emplace_back();
				read = reader.u8(attribute) && attribute <= max_attribute && read_int(reader, points);
			}
			break;
		}
		case ProgressionKind::attributes_reset:
		case ProgressionKind::lumina_point:
		case ProgressionKind::skills_reset:
			break;
		case ProgressionKind::lumina_worn:
		case ProgressionKind::lumina_off:
		case ProgressionKind::skill_learnt:
		case ProgressionKind::skill_off:
			read = read && get_name(reader, call.name);
			break;
		case ProgressionKind::luminas_off:
		{
			std::uint8_t count = 0;
			read = read && reader.u8(count) && count <= max_lumina_list;
			call.luminas.resize(read ? count : 0);
			for (std::string& lumina : call.luminas)
			{
				read = read && get_name(reader, lumina);
			}
			break;
		}
		case ProgressionKind::equip:
			read = read && reader.u8(call.slot_type) && read_int(reader, call.index) && get_name(reader, call.name);
			break;
		case ProgressionKind::unequip:
			read = read && reader.u8(call.slot_type) && read_int(reader, call.index);
			break;
		case ProgressionKind::customization:
			read = read && reader.string(call.name, max_progression_name)
				   && reader.string(call.other, max_progression_name);
			break;
		case ProgressionKind::skill_slotted:
			read = read && get_name(reader, call.name) && read_int(reader, call.index);
			break;
		case ProgressionKind::set_saved:
		case ProgressionKind::set_worn:
			read = reader.string(call.name, max_progression_name) && get_character(reader, call.character);
			break;
		case ProgressionKind::set_renamed:
			read = reader.string(call.name, max_progression_name) && reader.string(call.other, max_progression_name);
			break;
		case ProgressionKind::set_deleted:
			read = reader.string(call.name, max_progression_name);
			break;
		case ProgressionKind::weapon_upgrade:
		case ProgressionKind::tint_upgrade:
			read = get_name(reader, call.name);
			break;
	}
	if (!read || !reader.at_end())
	{
		return std::nullopt;
	}
	return out;
}

std::string joined(const std::vector<std::string>& names)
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

// "/Game/Skills/DA_Skill_A.DA_Skill_A": "DA_Skill_A"
std::string_view asset_name(std::string_view path) noexcept
{
	const std::size_t at = path.find_last_of("./");
	return at == std::string_view::npos ? path : path.substr(at + 1);
}

} // namespace

bool is_relative(ProgressionKind kind) noexcept
{
	return kind == ProgressionKind::lumina_point || kind == ProgressionKind::weapon_upgrade
		   || kind == ProgressionKind::tint_upgrade;
}

bool menu_change(ProgressionKind kind) noexcept
{
	return (kind <= ProgressionKind::skill_off && kind != ProgressionKind::customization)
		   || kind == ProgressionKind::set_worn;
}

Progression::Progression(Replicator& replicator, ProgressionGame& game, Context context)
	: m_replicator(replicator), m_game(game), m_context(std::move(context))
{}

void Progression::call_started(std::optional<ProgressionCall> call, bool dispatch)
{
	if (m_depth++ != 0)
	{
		return;
	}
	m_context.scope_started();
	m_outermost.reset();
	// What a shared battle or another machine's cinematic writes, every machine makes itself; an inventory writer's
	// call is run again whole by inventory replay
	if (call && dispatch && !m_applying && !m_context.in_inventory_writer() && !m_context.in_battle()
		&& !m_context.in_copy())
	{
		m_outermost = std::move(call);
	}
}

void Progression::call_ended(bool success)
{
	if (m_depth == 0 || --m_depth != 0)
	{
		return;
	}
	m_context.scope_ended();
	const std::optional<ProgressionCall> call = std::exchange(m_outermost, std::nullopt);
	if (call && success)
	{
		send(*call);
	}
}

void Progression::send(const ProgressionCall& call)
{
	const std::vector<std::byte> payload = encode(m_next, call);
	if (payload.empty())
	{
		core::log::warn(
			"progression: {} was not sent: a name empty or over its limit, over {} attributes or {} Luminas, "
			"or an attribute above {}",
			describe(call), max_attribute_pairs, max_lumina_list, max_attribute);
		return;
	}
	const auto type = static_cast<std::uint8_t>(Type::call);
	if (m_replicator.role() == Replicator::Role::host)
	{
		m_replicator.emit(*this, type, payload);
	}
	else if (!m_replicator.request(*this, type, payload))
	{
		return;
	}
	core::log::trace("progression: sent {} {}", m_next, describe(call));
	record({ m_replicator.local(), m_next, call }, State::sent);
	if (m_replicator.role() == Replicator::Role::client)
	{
		m_made.push_back({ m_next, m_runs });
	}
	++m_next;
	++m_counts.sent;
}

void Progression::on_event(const wire::Event& event)
{
	std::optional<Decoded> decoded = decode(event.type, event.payload);
	if (!decoded)
	{
		++m_counts.malformed;
		core::log::warn("progression: a malformed event of type {} from the host was dropped", event.type);
		return;
	}
	// Echoes too: whether one runs again is decided at its turn, after the calls waiting before it
	receive({ event.origin, decoded->number, std::move(decoded->call) });
}

void Progression::on_request(net::PlayerId from, const wire::Request& request)
{
	std::optional<Decoded> decoded = decode(request.type, request.payload);
	if (!decoded)
	{
		++m_counts.malformed;
		core::log::warn("progression: a malformed request of type {} from player {} was dropped", request.type, from);
		return;
	}
	receive({ from, decoded->number, std::move(decoded->call) });
}

void Progression::receive(Pending pending)
{
	if (m_overflowed)
	{
		++m_counts.dropped;
		record(pending, State::dropped);
		return;
	}
	if (m_waiting.empty() && !m_context.must_wait())
	{
		settle(pending);
		return;
	}
	if (m_waiting.size() >= max_waiting_calls)
	{
		core::log::warn(
			"progression: over {} calls waited behind the inventory and the roster and were dropped", m_waiting.size());
		drop_waiting();
		++m_counts.dropped;
		record(pending, State::dropped);
		// A host's dropped calls reached no one; a client's later ones would apply out of order
		if (m_replicator.role() == Replicator::Role::client)
		{
			m_overflowed = true;
			m_resync = true;
		}
		return;
	}
	record(pending, State::waiting);
	m_waiting.push_back(std::move(pending));
}

void Progression::tick()
{
	while (!m_waiting.empty() && !m_context.must_wait())
	{
		const Pending next = std::move(m_waiting.front());
		m_waiting.pop_front();
		settle(next);
	}
}

bool Progression::take_resync_request() noexcept
{
	return std::exchange(m_resync, false);
}

bool Progression::overtaken(const Pending& pending)
{
	// Made before this machine last started over from a snapshot, whose load wiped it here
	if (pending.number < m_mark)
	{
		return true;
	}
	// The host sends on only what it ran: those before this one failed or were refused there
	while (!m_made.empty() && m_made.front().number < pending.number)
	{
		m_made.pop_front();
	}
	if (m_made.empty() || m_made.front().number != pending.number)
	{
		return false;
	}
	const std::uint64_t runs = m_made.front().runs;
	m_made.pop_front();
	// A call run here since this one was made came before it in host order: this one runs again after it, as there
	return !is_relative(pending.call.kind) && runs != m_runs;
}

std::optional<std::string> Progression::forbidden(const Pending& pending)
{
	if (menu_change(pending.call.kind) && !m_context.may_change(pending.origin, pending.call.character))
	{
		return pending.call.character;
	}
	if (pending.call.kind != ProgressionKind::equip)
	{
		return std::nullopt;
	}
	// The pictos panel first takes the gear off another wearer, which the rule above refuses: the equip left would have
	// it worn twice
	for (std::string& wearer : m_game.wearers(pending.call.name))
	{
		if (!m_context.may_change(pending.origin, wearer))
		{
			return std::move(wearer);
		}
	}
	return std::nullopt;
}

bool Progression::run(const ProgressionCall& call)
{
	m_applying = true;
	const bool applied = m_game.apply(call);
	m_applying = false;
	++m_runs;
	return applied;
}

void Progression::settle(const Pending& pending)
{
	if (pending.origin == m_replicator.local())
	{
		if (!overtaken(pending))
		{
			++m_counts.echoes_skipped;
			record(pending, State::echo_skipped);
			return;
		}
		// Whatever it returns: run again after another's, it may find its work done
		run(pending.call);
		core::log::trace("progression: ran {} {} again", pending.number, describe(pending.call));
		++m_counts.echoes_run;
		record(pending, State::echo_run);
		return;
	}
	// Its panel refuses it on the client; only a client without that hook sends one, which differs until its next check
	if (const std::optional<std::string> character
		= m_replicator.role() == Replicator::Role::host ? forbidden(pending) : std::nullopt)
	{
		++m_counts.refused;
		core::log::info("progression: {} {} from player {} was refused: that player does not control {}",
			pending.number, describe(pending.call), pending.origin, *character);
		record(pending, State::refused);
		return;
	}
	if (!run(pending.call))
	{
		++m_counts.failed;
		core::log::warn(
			"progression: {} {} from player {} failed here", pending.number, describe(pending.call), pending.origin);
		record(pending, State::failed);
		return;
	}
	core::log::trace(
		"progression: applied {} {} from player {}", pending.number, describe(pending.call), pending.origin);
	++m_counts.applied;
	record(pending, State::applied);
	if (m_replicator.role() == Replicator::Role::host)
	{
		m_replicator.emit(*this, static_cast<std::uint8_t>(Type::call), encode(pending.number, pending.call),
			net::to_all, pending.origin);
	}
}

void Progression::drop_waiting()
{
	for (const Pending& pending : m_waiting)
	{
		record(pending, State::dropped);
	}
	m_counts.dropped += m_waiting.size();
	m_waiting.clear();
}

void Progression::reset()
{
	// The snapshot this machine starts over from holds the waiting calls: the host applied each before sending it
	drop_waiting();
	m_overflowed = false;
	m_resync = false;
	// Replication stopped: the next session counts from 1. A client starting over keeps counting, so that the echo of
	// a call it made before can be told from a later one's
	if (m_replicator.role() == Replicator::Role::none)
	{
		m_next = 1;
	}
	m_mark = m_next;
	m_made.clear();
}

void Progression::record(const Pending& pending, State state)
{
	// A line still open, waiting or this machine's own sent one, takes what became of its call. Another origin's sent
	// line is from an earlier session, in which this machine was that player
	if (state != State::sent)
	{
		const bool own = pending.origin == m_replicator.local();
		for (Record& line : m_records)
		{
			if ((line.state == State::waiting || (own && line.state == State::sent)) && line.origin == pending.origin
				&& line.number == pending.number)
			{
				line.state = state;
				return;
			}
		}
	}
	m_records.push_front({ pending.origin, pending.number, pending.call, state });
	if (m_records.size() > progression_calls_kept)
	{
		m_records.pop_back();
	}
}

Progression::View Progression::view() const
{
	View view = m_counts;
	view.calls.assign(m_records.begin(), m_records.end());
	view.waiting = m_waiting.size();
	return view;
}

std::string_view to_string(ProgressionKind kind) noexcept
{
	switch (kind)
	{
		case ProgressionKind::attributes:
			return "attributes";
		case ProgressionKind::attributes_reset:
			return "attributes reset";
		case ProgressionKind::lumina_worn:
			return "Lumina worn";
		case ProgressionKind::lumina_off:
			return "Lumina off";
		case ProgressionKind::luminas_off:
			return "Luminas off";
		case ProgressionKind::lumina_point:
			return "Lumina point";
		case ProgressionKind::equip:
			return "equip";
		case ProgressionKind::unequip:
			return "unequip";
		case ProgressionKind::customization:
			return "customization";
		case ProgressionKind::skill_learnt:
			return "skill learnt";
		case ProgressionKind::skills_reset:
			return "skills reset";
		case ProgressionKind::skill_slotted:
			return "skill slotted";
		case ProgressionKind::skill_off:
			return "skill off";
		case ProgressionKind::set_saved:
			return "set saved";
		case ProgressionKind::set_renamed:
			return "set renamed";
		case ProgressionKind::set_deleted:
			return "set deleted";
		case ProgressionKind::set_worn:
			return "set worn";
		case ProgressionKind::weapon_upgrade:
			return "weapon upgrade";
		case ProgressionKind::tint_upgrade:
			return "tint upgrade";
	}
	return "unknown";
}

std::string_view to_string(Progression::State state) noexcept
{
	switch (state)
	{
		case Progression::State::sent:
			return "sent";
		case Progression::State::applied:
			return "applied";
		case Progression::State::echo_skipped:
			return "echo, skipped";
		case Progression::State::echo_run:
			return "echo, run again";
		case Progression::State::waiting:
			return "waiting";
		case Progression::State::failed:
			return "failed";
		case Progression::State::dropped:
			return "dropped";
		case Progression::State::refused:
			return "refused";
	}
	return "unknown";
}

std::string parameters_text(const ProgressionCall& call)
{
	switch (call.kind)
	{
		case ProgressionKind::attributes:
		{
			if (call.points.empty())
			{
				return "none";
			}
			std::string out;
			for (const auto& [attribute, points] : call.points)
			{
				out += std::format("{}{} = {}", out.empty() ? "" : ", ", attribute, points);
			}
			return out;
		}
		case ProgressionKind::lumina_worn:
		case ProgressionKind::lumina_off:
		case ProgressionKind::weapon_upgrade:
		case ProgressionKind::tint_upgrade:
			return call.name;
		case ProgressionKind::luminas_off:
			return joined(call.luminas);
		case ProgressionKind::equip:
			return std::format("slot {}:{} = {}", call.slot_type, call.index, call.name);
		case ProgressionKind::unequip:
			return std::format("slot {}:{}", call.slot_type, call.index);
		case ProgressionKind::customization:
		{
			const std::string skin = call.name.empty() ? std::string{} : "skin " + call.name;
			const std::string face = call.other.empty() ? std::string{} : "face " + call.other;
			return skin.empty() || face.empty() ? skin + face : skin + ", " + face;
		}
		case ProgressionKind::skill_learnt:
		case ProgressionKind::skill_off:
			return std::string(asset_name(call.name));
		case ProgressionKind::skill_slotted:
			return std::format("{} at {}", asset_name(call.name), call.index);
		case ProgressionKind::set_saved:
		case ProgressionKind::set_deleted:
		case ProgressionKind::set_worn:
			return std::format("\"{}\"", call.name);
		case ProgressionKind::set_renamed:
			return std::format("\"{}\" to \"{}\"", call.name, call.other);
		case ProgressionKind::attributes_reset:
		case ProgressionKind::lumina_point:
		case ProgressionKind::skills_reset:
			break;
	}
	return {};
}

std::string describe(const ProgressionCall& call)
{
	std::string out(to_string(call.kind));
	for (const std::string& part : { call.character, parameters_text(call) })
	{
		if (!part.empty())
		{
			out += ' ';
			out += part;
		}
	}
	return out;
}

} // namespace e33::game
