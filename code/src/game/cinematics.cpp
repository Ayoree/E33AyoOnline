#include "cinematics.hpp"

#include <e33/core/log.hpp>
#include <e33/net/serialize.hpp>

#include <algorithm>
#include <cctype>
#include <format>
#include <utility>

namespace e33::game
{

namespace
{

using Type = Cinematics::Type;

template<typename Stream> bool serialize_flag(Stream& s, bool& value)
{
	std::uint8_t byte = value ? 1 : 0;
	if (!s.u8(byte) || byte > 1)
	{
		return false;
	}
	value = byte != 0;
	return true;
}

template<typename Stream> bool serialize_key(Stream& s, CinematicKey& key)
{
	return s.u32(key.battle) && s.u32(key.index);
}

template<typename Stream> bool serialize_players(Stream& s, std::vector<net::PlayerId>& list)
{
	if (list.size() > max_cinematic_participants)
	{
		return false;
	}
	auto count = static_cast<std::uint8_t>(list.size());
	if (!s.u8(count) || count > max_cinematic_participants)
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		list.resize(count);
	}
	return std::ranges::all_of(list,
		[&](net::PlayerId& player)
		{
			return s.u8(player);
		});
}

// None, or a lighting game action's scenario at the end
template<typename Stream> bool serialize_lighting(Stream& s, std::optional<std::string>& value)
{
	bool has = value.has_value();
	if (!serialize_flag(s, has))
	{
		return false;
	}
	if constexpr (Stream::reading)
	{
		value.reset();
		if (has)
		{
			value.emplace();
		}
	}
	return !has || s.string(*value, max_cinematic_text);
}

// A play's body, after the request's number or the event's key, origin and participants
template<typename Stream> bool serialize_body(Stream& s, CinematicPlay& play)
{
	return serialize_lighting(s, play.lighting) && s.string(play.sequence, max_cinematic_text)
		   && s.string(play.id, max_cinematic_text) && s.bytes(play.parameters, max_cinematic_parameters);
}

std::vector<std::byte> key_payload(CinematicKey key)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	serialize_key(writer, key);
	return out;
}

std::vector<std::byte> key_and_flag(CinematicKey key, bool value)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	serialize_key(writer, key);
	serialize_flag(writer, value);
	return out;
}

std::vector<std::byte> key_and_players(CinematicKey key, std::vector<net::PlayerId> list)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	serialize_key(writer, key);
	serialize_players(writer, list);
	return out;
}

bool same_text(std::string_view a, std::string_view b) noexcept
{
	return std::ranges::equal(a, b,
		[](char x, char y)
		{
			return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
		});
}

bool contains(const std::vector<net::PlayerId>& list, net::PlayerId player)
{
	return std::ranges::find(list, player) != list.end();
}

// Its identity alone, for a record that never sends it
CinematicPlay identity(const CinematicPlay& play)
{
	return { play.sequence, play.id, play.lighting, {} };
}

} // namespace

Cinematics::Cinematics(Replicator& replicator, CinematicGame& game, Context context)
	: m_replicator(replicator), m_game(game), m_context(std::move(context))
{}

Cinematics::Call Cinematics::triggered(const CinematicPlay& play)
{
	if (m_starting)
	{
		m_started = true;
		if (Taken* part = taken(*m_starting))
		{
			part->part = Part::starting;
		}
		m_current = Current{ Current::Kind::taken, *m_starting };
		return Call::copy;
	}
	if (m_current)
	{
		core::log::warn(
			"cinematics: {} set off while another plays here: the game takes it in its place", play.sequence);
		end_current(End::dropped);
	}
	if (m_replicator.role() != Replicator::Role::none)
	{
		if (const std::optional<std::uint32_t> battle = m_context.battle ? m_context.battle() : std::nullopt)
		{
			return battle_call(*battle);
		}
	}
	return own_call(play);
}

bool Cinematics::hold_start(CinematicStart start)
{
	if (m_pressing || !m_current)
	{
		return false;
	}
	if (m_current->kind == Current::Kind::asked)
	{
		const auto asked = m_asked.find(m_current->number);
		if (asked == m_asked.end() || asked->second.part != Part::starting)
		{
			return false;
		}
		// Its ready goes once the host's play gives it a key
		asked->second.part = Part::held;
		asked->second.held = start;
		return true;
	}
	Taken* part = current_taken();
	if (part == nullptr || part->part != Part::starting)
	{
		return false;
	}
	if (!part->go)
	{
		part->part = Part::held;
		part->held = start;
		const CinematicKey key = m_current->key;
		m_holding = true;
		send_ready(key);
		m_holding = false;
		part = taken(key);
		if (part == nullptr || !part->go)
		{
			core::log::info("cinematics: {} waits here for every player", describe(key));
			return true;
		}
	}
	part->part = Part::playing;
	return false;
}

void Cinematics::post_transition()
{
	const Taken* part = current_taken();
	if (part != nullptr && part->copy && !part->matched && part->play.lighting)
	{
		m_lighting_due = *part->play.lighting;
	}
}

void Cinematics::ending()
{
	end_current(End::played);
}

void Cinematics::world_changed()
{
	end_current(End::dropped);
	m_lighting_due.reset();
}

void Cinematics::pause_changed(bool paused)
{
	Taken* part = m_pressing ? nullptr : current_taken();
	if (part == nullptr)
	{
		return;
	}
	part->paused = paused;
	part->paused_by = m_replicator.local();
	part->want_paused.reset();
	++m_counts.pauses;
	send_pause(m_current->key, paused);
}

void Cinematics::photo_mode_left()
{
	Taken* part = m_pressing ? nullptr : current_taken();
	if (part == nullptr)
	{
		return;
	}
	part->paused = false;
	part->paused_by = m_replicator.local();
	part->want_paused.reset();
	++m_counts.pauses;
	send_pause(m_current->key, false);
}

bool Cinematics::skip_pressed()
{
	const Taken* part = m_pressing ? nullptr : current_taken();
	if (part == nullptr || part->part != Part::playing)
	{
		return false;
	}
	core::log::info("cinematics: a vote to skip {}", describe(m_current->key));
	send_vote(m_current->key);
	return true;
}

bool Cinematics::in_copy() const noexcept
{
	if (!m_current || m_current->kind != Current::Kind::taken)
	{
		return false;
	}
	const auto part = m_taken.find(m_current->key);
	return part != m_taken.end() && part->second.copy;
}

void Cinematics::tick()
{
	if (is_host() && !m_shared.empty())
	{
		const std::optional<std::uint32_t> battle = m_context.battle ? m_context.battle() : std::nullopt;
		const std::vector<net::PlayerId> clients
			= m_context.clients_in_game ? m_context.clients_in_game() : std::vector<net::PlayerId>{};
		const std::vector<net::PlayerId> fighting
			= battle && m_context.battle_players ? m_context.battle_players() : std::vector<net::PlayerId>{};
		std::vector<std::pair<CinematicKey, net::PlayerId>> gone;
		for (const auto& [key, shared] : m_shared)
		{
			// Once a battle is over here, its cinematic is set off by no one, the host included
			const bool here = key.battle == 0 || battle == key.battle;
			for (const net::PlayerId player : shared.participants)
			{
				const bool in
					= here && (player == net::host_player || contains(key.battle == 0 ? clients : fighting, player));
				if (!in)
				{
					gone.emplace_back(key, player);
				}
			}
		}
		for (const auto& [key, player] : gone)
		{
			core::log::info("cinematics: player {} is no longer in {}", player, describe(key));
			drop_participant(key, player);
		}
		// Who watches is judged now: a watcher given a character is waited for from here, and the reverse
		std::vector<CinematicKey> keys;
		for (const auto& [key, shared] : m_shared)
		{
			keys.push_back(key);
		}
		for (const CinematicKey& key : keys)
		{
			settle(key);
		}
	}
	if (m_lighting_due)
	{
		const std::string scenario = *std::exchange(m_lighting_due, std::nullopt);
		core::log::info("cinematics: the lighting after the copy, to '{}'", scenario);
		m_game.make_lighting(scenario);
	}
	if (Taken* part = current_taken(); part != nullptr && part->part == Part::playing)
	{
		apply_controls(*part);
	}
	if (m_current || !m_replicator.live())
	{
		return;
	}
	const auto next = std::ranges::find_if(m_taken,
		[](const auto& entry)
		{
			return entry.second.part == Part::pending;
		});
	if (next != m_taken.end() && m_game.free())
	{
		start_copy(next->first);
	}
}

std::vector<Cinematics::Notice> Cinematics::take_notices()
{
	return std::exchange(m_notices, {});
}

void Cinematics::on_event(const wire::Event& event)
{
	net::Reader reader(event.payload);
	CinematicKey key;
	bool ok = false;
	switch (static_cast<Type>(event.type))
	{
		case Type::play:
		{
			net::PlayerId origin = 0;
			std::uint32_t number = 0;
			std::vector<net::PlayerId> participants;
			CinematicPlay play;
			ok = serialize_key(reader, key) && reader.u8(origin) && reader.u32(number)
				 && serialize_players(reader, participants) && serialize_body(reader, play) && reader.at_end();
			if (ok)
			{
				on_play(origin, number, key, std::move(participants), std::move(play));
			}
			break;
		}
		case Type::refused:
		{
			net::PlayerId origin = 0;
			std::uint32_t number = 0;
			ok = reader.u8(origin) && reader.u32(number) && reader.at_end();
			if (ok)
			{
				on_refused(origin, number);
			}
			break;
		}
		case Type::go:
			ok = serialize_key(reader, key) && reader.at_end();
			if (Taken* part = ok ? taken(key) : nullptr)
			{
				core::log::info("cinematics: {} goes", describe(key));
				release(*part);
			}
			break;
		case Type::pause:
		{
			bool paused = false;
			ok = serialize_key(reader, key) && serialize_flag(reader, paused) && reader.at_end();
			if (Taken* part = ok ? taken(key) : nullptr)
			{
				apply_pause(*part, paused, event.origin);
			}
			break;
		}
		case Type::votes:
		case Type::waiting:
		{
			std::vector<net::PlayerId> list;
			ok = serialize_key(reader, key) && serialize_players(reader, list) && reader.at_end();
			if (Taken* part = ok ? taken(key) : nullptr)
			{
				(static_cast<Type>(event.type) == Type::votes ? part->voters : part->waiting) = std::move(list);
			}
			break;
		}
		case Type::skip:
			ok = serialize_key(reader, key) && reader.at_end();
			if (Taken* part = ok ? taken(key) : nullptr)
			{
				core::log::info("cinematics: every player voted to skip {}", describe(key));
				part->skip_due = true;
				part->want_paused.reset();
			}
			break;
		default:
			break;
	}
	if (!ok)
	{
		++m_counts.malformed;
		core::log::warn("cinematics: a malformed event of type {} from the host was dropped", event.type);
	}
}

void Cinematics::on_request(net::PlayerId from, const wire::Request& request)
{
	net::Reader reader(request.payload);
	CinematicKey key;
	bool ok = false;
	switch (static_cast<Type>(request.type))
	{
		case Type::play:
		{
			std::uint32_t number = 0;
			CinematicPlay play;
			if (!reader.u32(number))
			{
				break;
			}
			ok = serialize_body(reader, play) && reader.at_end();
			if (!ok)
			{
				// Its start waits for an answer: it plays alone
				emit_refused(from, number);
				break;
			}
			// The two plays crossed; the client takes the host's play as its part
			const auto crossed = std::ranges::find_if(m_shared,
				[&](const auto& entry)
				{
					const Shared& shared = entry.second;
					return entry.first.battle == 0 && contains(shared.participants, from)
						   && !shared.ended.contains(from) && same_cinematic(shared.play, play);
				});
			if (crossed != m_shared.end())
			{
				core::log::info("cinematics: player {}'s {} is its part of {}: dropped", from, play.sequence,
					describe(crossed->first));
				break;
			}
			if (std::ranges::any_of(m_shared,
					[](const auto& entry)
					{
						return !entry.second.go;
					}))
			{
				core::log::info("cinematics: player {}'s {} plays for them alone: another waits for its start", from,
					play.sequence);
				emit_refused(from, number);
				break;
			}
			host_play(from, number, play);
			break;
		}
		case Type::ready:
			ok = serialize_key(reader, key) && reader.at_end();
			if (ok)
			{
				mark_ready(key, from);
			}
			break;
		case Type::pause:
		{
			bool paused = false;
			ok = serialize_key(reader, key) && serialize_flag(reader, paused) && reader.at_end();
			if (ok)
			{
				relay_pause(key, from, paused);
			}
			break;
		}
		case Type::vote:
			ok = serialize_key(reader, key) && reader.at_end();
			if (ok)
			{
				mark_vote(key, from);
			}
			break;
		case Type::ended:
		{
			bool started = false;
			ok = serialize_key(reader, key) && serialize_flag(reader, started) && reader.at_end();
			if (ok)
			{
				core::log::info(
					"cinematics: {} ended for player {}{}", describe(key), from, started ? "" : ", unstarted");
				mark_ended(key, from);
			}
			break;
		}
		default:
			break;
	}
	if (!ok)
	{
		++m_counts.malformed;
		core::log::warn("cinematics: a malformed request of type {} from player {} was dropped", request.type, from);
	}
}

void Cinematics::reset()
{
	// A start held at the barrier plays on alone: nobody is left to release it
	if (m_current)
	{
		std::optional<CinematicStart> held;
		if (m_current->kind == Current::Kind::taken)
		{
			if (const Taken* part = current_taken(); part != nullptr && part->part == Part::held)
			{
				held = part->held;
			}
		}
		else if (const auto asked = m_asked.find(m_current->number);
			m_current->kind == Current::Kind::asked && asked != m_asked.end() && asked->second.part == Part::held)
		{
			held = asked->second.held;
		}
		m_current = Current{ Current::Kind::own, {}, 0 };
		if (held)
		{
			core::log::info("cinematics: the replication stopped or starts over: the cinematic held here plays on");
			m_pressing = true;
			m_game.release_start(*held);
			m_pressing = false;
		}
	}
	m_taken.clear();
	m_asked.clear();
	m_shared.clear();
	m_battle.reset();
	m_battle_count = 0;
	m_lighting_due.reset();
}

void Cinematics::player_left(net::PlayerId player)
{
	std::vector<CinematicKey> keys;
	for (const auto& [key, shared] : m_shared)
	{
		if (contains(shared.participants, player))
		{
			keys.push_back(key);
		}
	}
	for (const CinematicKey& key : keys)
	{
		core::log::info("cinematics: player {} left {}", player, describe(key));
		drop_participant(key, player);
	}
}

Cinematics::View Cinematics::view() const
{
	View view = m_counts;
	for (const auto& [key, part] : m_taken)
	{
		Taking taking{ key, part.origin, part.play.sequence, part.play.id, part.part, part.copy, part.matched,
			part.paused, part.paused_by, {}, part.waiting };
		if (const auto shared = m_shared.find(key); shared != m_shared.end())
		{
			taking.waiting = shared->second.waiting;
			for (const net::PlayerId player : shared->second.participants)
			{
				taking.participants.push_back({ player, shared->second.ready.contains(player),
					shared->second.ended.contains(player), shared->second.voters.contains(player) });
			}
		}
		else
		{
			for (const net::PlayerId player : part.participants)
			{
				taking.participants.push_back(
					{ player, part.go || !contains(part.waiting, player), false, contains(part.voters, player) });
			}
		}
		view.taking.push_back(std::move(taking));
	}
	view.asked = m_asked.size();
	view.last.assign(m_last.begin(), m_last.end());
	view.here = m_current.has_value();
	return view;
}

bool Cinematics::is_host() const noexcept
{
	return m_replicator.role() == Replicator::Role::host;
}

Cinematics::Taken* Cinematics::taken(const CinematicKey& key)
{
	const auto part = m_taken.find(key);
	return part != m_taken.end() ? &part->second : nullptr;
}

Cinematics::Taken* Cinematics::current_taken()
{
	return m_current && m_current->kind == Current::Kind::taken ? taken(m_current->key) : nullptr;
}

Cinematics::Call Cinematics::battle_call(std::uint32_t battle)
{
	if (m_battle != battle)
	{
		m_battle = battle;
		m_battle_count = 0;
	}
	const CinematicKey key{ battle, ++m_battle_count };
	Taken part;
	part.part = Part::starting;
	m_taken.insert_or_assign(key, std::move(part));
	m_current = Current{ Current::Kind::taken, key };
	core::log::info("cinematics: {} starts here", describe(key));
	if (is_host())
	{
		// A client's ready may have come first, or the host passed the battle's players' wait already
		if (const Shared* shared = shared_for(key, net::host_player); shared != nullptr && shared->go)
		{
			m_taken[key].go = true;
		}
	}
	return Call::battle;
}

Cinematics::Call Cinematics::own_call(const CinematicPlay& play)
{
	const Replicator::Role role = m_replicator.role();
	if (role != Replicator::Role::none)
	{
		// This machine's part of an equal shared cinematic it has yet to start
		for (auto& [key, part] : m_taken)
		{
			if (part.part == Part::pending && same_cinematic(part.play, play))
			{
				part.part = Part::starting;
				part.matched = true;
				part.play.parameters = {};
				m_current = Current{ Current::Kind::taken, key };
				++m_counts.matched;
				core::log::info(
					"cinematics: {} set off here is this machine's part of {}", play.sequence, describe(key));
				return Call::matched;
			}
		}
	}
	m_current = Current{ Current::Kind::own, {}, 0 };
	const bool readable = !play.parameters.empty() && play.parameters.size() <= max_cinematic_parameters
						  && play.sequence.size() <= max_cinematic_text && play.id.size() <= max_cinematic_text
						  && (!play.lighting || play.lighting->size() <= max_cinematic_text);
	if (role == Replicator::Role::host)
	{
		if (!m_context.clients_in_game || m_context.clients_in_game().empty())
		{
			return Call::own;
		}
		if (std::ranges::any_of(m_shared,
				[](const auto& entry)
				{
					return !entry.second.go;
				}))
		{
			core::log::info("cinematics: {} plays here alone: another waits for its start", play.sequence);
			++m_counts.refused;
			emit_refused(net::host_player, 0);
			return Call::own;
		}
		if (!readable)
		{
			core::log::warn("cinematics: {} plays here alone: its parameters could not be read", play.sequence);
			return Call::own;
		}
		host_play(net::host_player, 0, play);
		m_current = Current{ Current::Kind::taken, CinematicKey{ 0, m_next } };
		++m_counts.shared;
		return Call::shared;
	}
	if (role != Replicator::Role::client || !m_replicator.live())
	{
		return Call::own;
	}
	if (!readable)
	{
		core::log::warn("cinematics: {} plays here alone: its parameters could not be read", play.sequence);
		return Call::own;
	}
	const std::uint32_t number = m_next + 1;
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u32(number);
	CinematicPlay sent = play;
	serialize_body(writer, sent);
	if (!m_replicator.request(*this, static_cast<std::uint8_t>(Type::play), payload))
	{
		return Call::own;
	}
	m_next = number;
	m_asked[number] = Asked{ identity(play), Part::starting, std::nullopt, false };
	m_current = Current{ Current::Kind::asked, {}, number };
	++m_counts.shared;
	core::log::info("cinematics: {} set off here, sent to the host as play {}", play.sequence, number);
	return Call::shared;
}

void Cinematics::host_play(net::PlayerId origin, std::uint32_t number, const CinematicPlay& play)
{
	const CinematicKey key{ 0, ++m_next };
	std::vector<net::PlayerId> participants{ net::host_player };
	const std::vector<net::PlayerId> clients
		= m_context.clients_in_game ? m_context.clients_in_game() : std::vector<net::PlayerId>{};
	for (const net::PlayerId client : clients)
	{
		if (!contains(participants, client) && participants.size() < max_cinematic_participants)
		{
			participants.push_back(client);
		}
	}
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	CinematicKey sent_key = key;
	std::vector<net::PlayerId> sent_players = participants;
	CinematicPlay sent = play;
	serialize_key(writer, sent_key);
	writer.u8(origin);
	writer.u32(number);
	serialize_players(writer, sent_players);
	serialize_body(writer, sent);

	Shared& shared = m_shared[key];
	shared.play = identity(play);
	shared.participants = participants;
	shared.waiting = participants;
	Taken& part = m_taken[key];
	part.origin = origin;
	part.play = play;
	part.participants = participants;
	part.waiting = participants;
	if (origin == net::host_player)
	{
		part.part = Part::starting;
		part.play.parameters = {};
	}
	else
	{
		part.part = Part::pending;
		part.copy = true;
	}
	core::log::info("cinematics: player {}'s {} is {}, with {} player(s)", origin, play.sequence, describe(key),
		participants.size());
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::play), payload, net::to_all, origin);
}

void Cinematics::emit_refused(net::PlayerId origin, std::uint32_t number)
{
	std::vector<std::byte> payload;
	net::Writer writer(payload);
	writer.u8(origin);
	writer.u32(number);
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::refused), payload, net::to_all, origin);
	m_notices.push_back({ Notice::Kind::refused, origin });
}

void Cinematics::on_play(net::PlayerId origin, std::uint32_t number, const CinematicKey& key,
	std::vector<net::PlayerId> participants, CinematicPlay play)
{
	const net::PlayerId local = m_replicator.local();
	// This machine's own play, or its own unanswered one equal to it: its call is its part
	auto asked = m_asked.end();
	if (origin == local)
	{
		asked = m_asked.find(number);
		if (asked == m_asked.end())
		{
			// Made before this machine started over: nothing plays it here
			send_ended(key, false);
			return;
		}
	}
	else if (contains(participants, local))
	{
		asked = std::ranges::find_if(m_asked,
			[&](const auto& entry)
			{
				return same_cinematic(entry.second.play, play);
			});
	}
	else
	{
		return;
	}
	Taken part;
	part.origin = origin;
	part.participants = std::move(participants);
	part.waiting = part.participants;
	if (asked == m_asked.end())
	{
		part.play = std::move(play);
		part.part = Part::pending;
		part.copy = true;
		core::log::info("cinematics: player {}'s {} is {}: it plays here once this game is free", origin,
			part.play.sequence, describe(key));
		m_taken.insert_or_assign(key, std::move(part));
		return;
	}
	part.play = identity(play);
	part.part = asked->second.part;
	part.held = asked->second.held;
	if (origin != local)
	{
		part.copy = true;
		part.matched = true;
		++m_counts.matched;
		core::log::info(
			"cinematics: this machine's play {} is its part of player {}'s {}", asked->first, origin, describe(key));
	}
	const bool ended = asked->second.ended;
	const bool current = m_current && m_current->kind == Current::Kind::asked && m_current->number == asked->first;
	m_asked.erase(asked);
	if (ended)
	{
		record(key, part, End::played);
		send_ended(key, true);
		return;
	}
	const bool held = part.part == Part::held;
	m_taken.insert_or_assign(key, std::move(part));
	if (current)
	{
		m_current = Current{ Current::Kind::taken, key };
		if (origin != local)
		{
			m_game.leave_out_game_action();
		}
	}
	if (held)
	{
		send_ready(key);
	}
}

void Cinematics::on_refused(net::PlayerId origin, std::uint32_t number)
{
	m_notices.push_back({ Notice::Kind::refused, origin });
	if (origin != m_replicator.local())
	{
		return;
	}
	const auto asked = m_asked.find(number);
	if (asked == m_asked.end())
	{
		return;
	}
	core::log::info("cinematics: the host refused play {}: it plays here alone", number);
	++m_counts.refused;
	const std::optional<CinematicStart> held
		= !asked->second.ended && asked->second.part == Part::held ? asked->second.held : std::nullopt;
	if (m_current && m_current->kind == Current::Kind::asked && m_current->number == number)
	{
		m_current = Current{ Current::Kind::own, {}, 0 };
	}
	m_asked.erase(asked);
	if (held)
	{
		m_pressing = true;
		m_game.release_start(*held);
		m_pressing = false;
	}
}

void Cinematics::start_copy(CinematicKey key)
{
	Taken& part = m_taken.at(key);
	core::log::info("cinematics: starting the copy of player {}'s {}", part.origin, describe(key));
	m_starting = key;
	m_started = false;
	const bool started = m_game.start_copy(part.play.parameters, part.play.lighting.has_value());
	m_starting.reset();
	Taken* copy = taken(key);
	if (copy == nullptr)
	{
		return;
	}
	copy->play.parameters = {};
	if (started && m_started)
	{
		++m_counts.copies;
		return;
	}
	core::log::warn("cinematics: the copy of {} did not start{}", describe(key),
		started ? ": its call did not reach the hook" : ": its parameters could not be decoded");
	++m_counts.failed;
	if (m_current && m_current->kind == Current::Kind::taken && m_current->key == key)
	{
		m_current.reset();
	}
	record(key, *copy, End::failed);
	m_taken.erase(key);
	send_ended(key, false);
}

void Cinematics::release(Taken& part)
{
	part.go = true;
	if (part.part != Part::held || m_holding)
	{
		return;
	}
	part.part = Part::playing;
	m_pressing = true;
	m_game.release_start(*part.held);
	m_pressing = false;
}

void Cinematics::end_current(End end)
{
	if (!m_current)
	{
		return;
	}
	const Current current = *std::exchange(m_current, std::nullopt);
	if (current.kind == Current::Kind::asked)
	{
		// Its answer is yet to come: the host learns it ended then
		if (const auto asked = m_asked.find(current.number); asked != m_asked.end())
		{
			asked->second.ended = true;
		}
		return;
	}
	if (current.kind != Current::Kind::taken)
	{
		return;
	}
	const auto part = m_taken.find(current.key);
	if (part == m_taken.end())
	{
		return;
	}
	record(current.key, part->second, part->second.skipped && end == End::played ? End::skipped : end);
	m_taken.erase(part);
	send_ended(current.key, true);
}

void Cinematics::send_ready(const CinematicKey& key)
{
	if (is_host())
	{
		mark_ready(key, net::host_player);
		return;
	}
	m_replicator.request(*this, static_cast<std::uint8_t>(Type::ready), key_payload(key));
}

void Cinematics::send_ended(const CinematicKey& key, bool started)
{
	if (is_host())
	{
		mark_ended(key, net::host_player);
		return;
	}
	m_replicator.request(*this, static_cast<std::uint8_t>(Type::ended), key_and_flag(key, started));
}

void Cinematics::send_pause(const CinematicKey& key, bool paused)
{
	if (is_host())
	{
		relay_pause(key, net::host_player, paused);
		return;
	}
	if (m_replicator.request(*this, static_cast<std::uint8_t>(Type::pause), key_and_flag(key, paused)))
	{
		if (Taken* part = taken(key))
		{
			++part->pauses_in_flight;
		}
	}
}

void Cinematics::send_vote(const CinematicKey& key)
{
	if (is_host())
	{
		mark_vote(key, net::host_player);
		return;
	}
	m_replicator.request(*this, static_cast<std::uint8_t>(Type::vote), key_payload(key));
}

Cinematics::Shared* Cinematics::shared_for(const CinematicKey& key, net::PlayerId asking)
{
	if (const auto shared = m_shared.find(key); shared != m_shared.end())
	{
		return &shared->second;
	}
	if (key.battle == 0)
	{
		return nullptr;
	}
	// A battle's cinematic the host learns of first: every player of the battle waits for it, unless the host's own
	// count passed it already or its battle is over, when the asking player plays it alone
	const std::optional<std::uint32_t> battle = m_context.battle ? m_context.battle() : std::nullopt;
	const bool ahead
		= battle == key.battle && (asking == net::host_player || m_battle != key.battle || m_battle_count < key.index);
	Shared& shared = m_shared[key];
	if (ahead && m_context.battle_players)
	{
		for (const net::PlayerId player : m_context.battle_players())
		{
			if (!contains(shared.participants, player) && shared.participants.size() < max_cinematic_participants)
			{
				shared.participants.push_back(player);
			}
		}
	}
	if (!contains(shared.participants, asking))
	{
		shared.participants.push_back(asking);
	}
	return &shared;
}

void Cinematics::mark_ready(const CinematicKey& key, net::PlayerId player)
{
	Shared* shared = shared_for(key, player);
	if (shared == nullptr || shared->go || !contains(shared->participants, player))
	{
		// Not waited for: it plays on
		if (player != net::host_player)
		{
			m_replicator.emit(*this, static_cast<std::uint8_t>(Type::go), key_payload(key), player);
		}
		else if (Taken* part = taken(key))
		{
			part->go = true;
		}
		return;
	}
	shared->ready.insert(player);
	settle(key);
}

void Cinematics::mark_ended(const CinematicKey& key, net::PlayerId player)
{
	if (const auto shared = m_shared.find(key); shared != m_shared.end())
	{
		shared->second.ended.insert(player);
		settle(key);
	}
}

void Cinematics::mark_vote(const CinematicKey& key, net::PlayerId player)
{
	const auto shared = m_shared.find(key);
	if (shared == m_shared.end() || !shared->second.go || !contains(shared->second.participants, player)
		|| !shared->second.voters.insert(player).second)
	{
		return;
	}
	emit_votes(key, shared->second);
	settle(key);
}

void Cinematics::relay_pause(const CinematicKey& key, net::PlayerId from, bool paused)
{
	const auto shared = m_shared.find(key);
	if (shared == m_shared.end())
	{
		return;
	}
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::pause), key_and_flag(key, paused), net::to_all, from);
	if (from != net::host_player)
	{
		if (Taken* part = taken(key))
		{
			apply_pause(*part, paused, from);
		}
	}
	// An unpause clears the votes
	if (!paused && !shared->second.voters.empty())
	{
		shared->second.voters.clear();
		emit_votes(key, shared->second);
	}
}

void Cinematics::drop_participant(const CinematicKey& key, net::PlayerId player)
{
	const auto shared = m_shared.find(key);
	if (shared == m_shared.end())
	{
		return;
	}
	std::erase(shared->second.participants, player);
	shared->second.ready.erase(player);
	if (shared->second.voters.erase(player) > 0)
	{
		emit_votes(key, shared->second);
	}
	settle(key);
}

bool Cinematics::waited(const CinematicKey& key, net::PlayerId player) const
{
	return player == net::host_player || !m_context.watches || !m_context.watches(player, key.battle != 0);
}

void Cinematics::settle(const CinematicKey& key)
{
	const auto entry = m_shared.find(key);
	if (entry == m_shared.end())
	{
		return;
	}
	Shared& shared = entry->second;
	const auto out = [&](net::PlayerId player)
	{
		return shared.ended.contains(player);
	};
	if (!shared.go)
	{
		std::vector<net::PlayerId> waiting;
		for (const net::PlayerId player : shared.participants)
		{
			if (!shared.ready.contains(player) && !out(player) && waited(key, player))
			{
				waiting.push_back(player);
			}
		}
		const bool changed = waiting != shared.waiting;
		shared.waiting = waiting;
		if (Taken* part = taken(key))
		{
			part->waiting = waiting;
		}
		if (waiting.empty())
		{
			// The release calls into the game: the rest looks the cinematic up again
			emit_go(key, shared);
			settle(key);
			return;
		}
		if (changed)
		{
			m_replicator.emit(*this, static_cast<std::uint8_t>(Type::waiting), key_and_players(key, waiting));
		}
	}
	// An ended participant counts as voted, and so does a watcher
	if (shared.go && !shared.skip && !shared.voters.empty()
		&& std::ranges::all_of(shared.participants,
			[&](net::PlayerId player)
			{
				return shared.voters.contains(player) || out(player) || !waited(key, player);
			}))
	{
		shared.skip = true;
		core::log::info("cinematics: every player voted to skip {}", describe(key));
		m_replicator.emit(*this, static_cast<std::uint8_t>(Type::skip), key_payload(key));
		if (Taken* part = taken(key))
		{
			part->skip_due = true;
			part->want_paused.reset();
		}
	}
	if (std::ranges::all_of(shared.participants, out))
	{
		m_shared.erase(entry);
	}
}

void Cinematics::emit_go(const CinematicKey& key, Shared& shared)
{
	shared.go = true;
	core::log::info("cinematics: every player is ready for {}", describe(key));
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::go), key_payload(key));
	if (Taken* part = taken(key))
	{
		release(*part);
	}
}

void Cinematics::emit_votes(const CinematicKey& key, const Shared& shared)
{
	std::vector<net::PlayerId> voters(shared.voters.begin(), shared.voters.end());
	m_replicator.emit(*this, static_cast<std::uint8_t>(Type::votes), key_and_players(key, voters));
	if (Taken* part = taken(key))
	{
		part->voters = std::move(voters);
	}
}

void Cinematics::apply_controls(Taken& part)
{
	const bool photo = m_game.in_photo_mode();
	if (part.skip_due)
	{
		// The game skips only while paused and out of the photo mode; a pause the cooldown refuses is tried again
		if (photo)
		{
			press(&CinematicGame::exit_photo_mode);
			return;
		}
		if (!m_game.paused())
		{
			press(&CinematicGame::press_pause);
			if (!m_game.paused())
			{
				return;
			}
		}
		// The skip calls into the game, which may end the cinematic and its part within it
		part.skip_due = false;
		part.skipped = true;
		++m_counts.skipped;
		press(&CinematicGame::press_skip);
		return;
	}
	if (!part.want_paused)
	{
		return;
	}
	const bool want = *part.want_paused;
	// The photo mode counts as paused
	if (want != (m_game.paused() || photo))
	{
		press(!want && photo ? &CinematicGame::exit_photo_mode : &CinematicGame::press_pause);
	}
	if (want == (m_game.paused() || m_game.in_photo_mode()))
	{
		part.want_paused.reset();
	}
}

void Cinematics::apply_pause(Taken& part, bool paused, net::PlayerId from)
{
	part.paused = paused;
	part.paused_by = from;
	// The last of this machine's own pauses in host order decides, unless a newer one is on its way
	if (from == m_replicator.local() && part.pauses_in_flight > 0 && --part.pauses_in_flight > 0)
	{
		return;
	}
	part.want_paused = paused;
}

void Cinematics::press(void (CinematicGame::*call)())
{
	m_pressing = true;
	(m_game.*call)();
	m_pressing = false;
}

void Cinematics::record(const CinematicKey& key, const Taken& part, End end)
{
	m_last.push_front({ key, part.origin, part.play.sequence, end });
	if (m_last.size() > cinematics_kept)
	{
		m_last.pop_back();
	}
}

std::string_view to_string(Cinematics::Call call) noexcept
{
	switch (call)
	{
		case Cinematics::Call::own:
			return "own";
		case Cinematics::Call::shared:
			return "shared";
		case Cinematics::Call::copy:
			return "copy";
		case Cinematics::Call::matched:
			return "matched";
		case Cinematics::Call::battle:
			return "battle";
	}
	return "unknown";
}

std::string_view to_string(Cinematics::Part part) noexcept
{
	switch (part)
	{
		case Cinematics::Part::pending:
			return "to start";
		case Cinematics::Part::starting:
			return "starting";
		case Cinematics::Part::held:
			return "ready";
		case Cinematics::Part::playing:
			return "playing";
	}
	return "unknown";
}

std::string_view to_string(Cinematics::End end) noexcept
{
	switch (end)
	{
		case Cinematics::End::played:
			return "played";
		case Cinematics::End::skipped:
			return "skipped";
		case Cinematics::End::failed:
			return "not started";
		case Cinematics::End::dropped:
			return "dropped";
	}
	return "unknown";
}

std::string describe(const CinematicKey& key)
{
	if (key.battle == 0)
	{
		return std::format("cinematic {}", key.index);
	}
	return std::format("battle {}'s cinematic {}", key.battle, key.index);
}

bool same_cinematic(const CinematicPlay& a, const CinematicPlay& b) noexcept
{
	return !a.sequence.empty() && same_text(a.sequence, b.sequence) && same_text(a.id, b.id);
}

} // namespace e33::game
