#include "world_enemies.hpp"

#include <e33/core/log.hpp>
#include <e33/net/serialize.hpp>

#include <algorithm>
#include <array>
#include <utility>

namespace e33::game
{

namespace
{

// Within one message: far under wire::max_payload
constexpr std::size_t max_ids_per_message = 1000;

// A puppet in one of these may be taken: it reacts to no player and is not out of play.
bool askable(std::uint8_t state) noexcept
{
	return state == ai_state::roaming || state == ai_state::random_roaming || state == ai_state::waiting
		   || state == ai_state::waiting_trigger || state == ai_state::invalid;
}

// UpdateCharacterDetection does not react in WaitingTrigger; an aggro room's chase does.
bool askable(std::uint8_t state, Reaction reaction) noexcept
{
	return askable(state) && (reaction == Reaction::vision || state != ai_state::waiting_trigger);
}

std::vector<std::byte> id_bytes(NetId id)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	serialize(writer, id);
	return out;
}

std::optional<NetId> read_id(std::span<const std::byte> payload)
{
	net::Reader reader(payload);
	NetId id;
	if (!serialize(reader, id) || !reader.at_end())
	{
		return std::nullopt;
	}
	return id;
}

std::optional<std::vector<NetId>> read_ids(net::Reader& reader)
{
	std::uint16_t count = 0;
	if (!reader.u16(count))
	{
		return std::nullopt;
	}
	std::vector<NetId> ids(count);
	for (NetId& id : ids)
	{
		if (!serialize(reader, id))
		{
			return std::nullopt;
		}
	}
	return ids;
}

void write_ids(net::Writer& writer, std::span<const NetId> ids)
{
	writer.u16(static_cast<std::uint16_t>(ids.size()));
	for (NetId id : ids)
	{
		serialize(writer, id);
	}
}

} // namespace

bool reacting(std::uint8_t state) noexcept
{
	return state == ai_state::chasing || state == ai_state::fleeing || state == ai_state::detect_player
		   || state == ai_state::stun;
}

std::string_view ai_state_name(std::uint8_t state) noexcept
{
	static constexpr std::array<std::string_view, 11> names{ "roaming", "random roaming", "chasing", "fleeing",
		"waiting", "waiting for a trigger", "detecting", "stunned", "custom script", "waiting for a reset", "invalid" };
	return state < names.size() ? names[state] : "?";
}

WorldEnemies::WorldEnemies(Replicator& replicator, WorldEnemyGame& game, Callbacks callbacks)
	: m_replicator(replicator), m_game(game), m_callbacks(std::move(callbacks))
{}

bool WorldEnemies::is_host() const noexcept
{
	return m_replicator.role() == Replicator::Role::host;
}

bool WorldEnemies::is_client() const noexcept
{
	return m_replicator.role() == Replicator::Role::client;
}

bool WorldEnemies::drives(NetId enemy) const
{
	return m_replicator.role() == Replicator::Role::none
		   || m_replicator.authority().owner(enemy) == m_replicator.local();
}

void WorldEnemies::set_in_game(bool in_game)
{
	if (in_game == m_in_game)
	{
		return;
	}
	m_in_game = in_game;
	if (!in_game)
	{
		// The host forgets this machine's loads and answers none of its takes
		m_sent.clear();
		for (auto& [id, enemy] : m_loaded)
		{
			enemy.asking.reset();
		}
	}
}

void WorldEnemies::loaded(NetId enemy)
{
	const auto [found, added] = m_loaded.try_emplace(enemy);
	if (!added)
	{
		return;
	}
	found->second.driven = drives(enemy);
	if (!found->second.driven)
	{
		// As a turn into a puppet: its begin play's brain never started, but its movement ticks
		m_game.to_puppet(enemy);
	}
	core::log::trace(
		"world enemies: {} loaded here, {}", to_string(enemy), found->second.driven ? "driven" : "a puppet");
}

void WorldEnemies::unloaded(NetId enemy)
{
	if (m_loaded.erase(enemy) == 0)
	{
		return;
	}
	core::log::trace("world enemies: {} unloaded here", to_string(enemy));
	if (const auto remote = m_remotes.find(enemy); remote != m_remotes.end())
	{
		remote->second.buffer.trim();
	}
}

void WorldEnemies::reacted(NetId enemy, Reaction reaction)
{
	const auto found = m_loaded.find(enemy);
	if (found == m_loaded.end() || found->second.driven || found->second.asking
		|| (found->second.shown_state && !askable(*found->second.shown_state, reaction)))
	{
		return;
	}
	if (is_client() && (!m_in_game || !m_replicator.can_request()))
	{
		return;
	}
	if (!is_host() && !is_client())
	{
		return;
	}
	found->second.asking = reaction;
	++m_counts.takes_sent;
	core::log::debug("world enemies: this machine's player drew {}, a puppet here: asking for it", to_string(enemy));
	if (is_host())
	{
		decide_take(net::host_player, enemy);
	}
	else
	{
		m_replicator.request(*this, static_cast<std::uint8_t>(Type::take), id_bytes(enemy));
	}
}

void WorldEnemies::stunned(NetId enemy, float duration)
{
	const auto found = m_loaded.find(enemy);
	if (found == m_loaded.end() || found->second.driven)
	{
		return;
	}
	if (is_host())
	{
		++m_counts.stuns_sent;
		relay_stun(enemy, duration);
	}
	else if (is_client() && m_in_game && m_replicator.can_request())
	{
		++m_counts.stuns_sent;
		std::vector<std::byte> payload = id_bytes(enemy);
		net::Writer(payload).f32(duration);
		m_replicator.request(*this, static_cast<std::uint8_t>(Type::stun), payload);
	}
}

void WorldEnemies::relay_stun(NetId enemy, float duration)
{
	const net::PlayerId driver = m_replicator.authority().owner(enemy);
	if (driver != net::host_player)
	{
		std::vector<std::byte> payload = id_bytes(enemy);
		net::Writer(payload).f32(duration);
		m_replicator.emit(*this, static_cast<std::uint8_t>(Type::stun), payload, driver);
		return;
	}
	if (const auto found = m_loaded.find(enemy); found != m_loaded.end() && found->second.driven)
	{
		++m_counts.stuns_run;
		m_game.stun(enemy, duration);
	}
}

bool WorldEnemies::has_loaded(net::PlayerId player, NetId enemy) const
{
	if (player == net::host_player)
	{
		return m_loaded.contains(enemy);
	}
	const auto loads = m_loads.find(player);
	return loads != m_loads.end() && loads->second.contains(enemy);
}

void WorldEnemies::decide_take(net::PlayerId requester, NetId enemy)
{
	Record& record = m_records[enemy];
	const net::PlayerId driver = m_replicator.authority().owner(enemy);
	const bool busy = record.taken || (record.state && reacting(*record.state));
	if (has_loaded(requester, enemy) && !busy)
	{
		if (driver != requester)
		{
			record.taken = true;
			++m_counts.takes_granted;
			core::log::debug("world enemies: {} goes to player {}, whom it reacts to", to_string(enemy), requester);
			m_replicator.grant(enemy, requester);
		}
		return;
	}
	++m_counts.takes_refused;
	core::log::debug("world enemies: player {}'s take of {} refused: {}", requester, to_string(enemy),
		busy ? "it reacts to another player" : "not loaded there");
	if (requester == net::host_player)
	{
		take_answered(enemy, false);
	}
	else
	{
		m_replicator.emit(*this, static_cast<std::uint8_t>(Type::refused), id_bytes(enemy), requester);
	}
}

void WorldEnemies::take_answered(NetId enemy, bool granted)
{
	if (const auto found = m_loaded.find(enemy); found != m_loaded.end() && !granted)
	{
		found->second.asking.reset();
	}
}

void WorldEnemies::send_loads()
{
	std::vector<NetId> added;
	std::vector<NetId> removed;
	for (const auto& [id, enemy] : m_loaded)
	{
		if (!m_sent.contains(id))
		{
			added.push_back(id);
		}
	}
	for (const NetId id : m_sent)
	{
		if (!m_loaded.contains(id))
		{
			removed.push_back(id);
		}
	}
	const auto send = [&](Type type, std::span<const NetId> ids)
	{
		for (std::size_t at = 0; at < ids.size(); at += max_ids_per_message)
		{
			std::vector<std::byte> payload;
			net::Writer writer(payload);
			write_ids(writer, ids.subspan(at, std::min(max_ids_per_message, ids.size() - at)));
			if (!m_replicator.request(*this, static_cast<std::uint8_t>(type), payload))
			{
				return false;
			}
		}
		return true;
	};
	if (send(Type::unloaded, removed) && send(Type::loaded, added))
	{
		for (const NetId id : removed)
		{
			m_sent.erase(id);
			m_remotes.erase(id);
			m_replicator.forget_received(id, enemy_stream);
		}
		m_sent.insert(added.begin(), added.end());
	}
}

void WorldEnemies::assign_drivers()
{
	const std::vector<net::PlayerId> in_game = m_callbacks.clients_in_game();
	std::erase_if(m_loads,
		[&](const auto& entry)
		{
			return std::ranges::find(in_game, entry.first) == in_game.end();
		});
	for (auto it = m_records.begin(); it != m_records.end();)
	{
		const NetId id = it->first;
		const net::PlayerId driver = m_replicator.authority().owner(id);
		if (has_loaded(driver, id))
		{
			++it;
			continue;
		}
		std::optional<net::PlayerId> next;
		if (!m_loaded.contains(id))
		{
			for (const auto& [player, loads] : m_loads)
			{
				if (loads.contains(id))
				{
					next = player;
					break;
				}
			}
		}
		const net::PlayerId target = next.value_or(net::host_player);
		if (target == net::host_player && driver == net::host_player)
		{
			// Loaded nowhere: forgotten until a machine loads it
			it = m_records.erase(it);
			continue;
		}
		if (target != driver)
		{
			core::log::debug(
				"world enemies: {} goes from player {}, who has it not, to player {}", to_string(id), driver, target);
			it->second.taken = false;
			m_replicator.grant(id, target);
		}
		++it;
	}
}

void WorldEnemies::turn(NetId id, Enemy& enemy, bool driven)
{
	enemy.driven = driven;
	enemy.track = {};
	enemy.written.reset();
	if (!driven)
	{
		core::log::debug("world enemies: {} is driven elsewhere from now on", to_string(id));
		enemy.asking.reset();
		m_game.to_puppet(id);
		return;
	}
	const motion::EnemySample* shown = nullptr;
	if (const auto remote = m_remotes.find(id); remote != m_remotes.end())
	{
		shown = remote->second.buffer.newest();
	}
	core::log::debug("world enemies: {} is driven here from now on{}", to_string(id), enemy.asking ? ", taken" : "");
	m_game.to_driver(id);
	if (shown != nullptr && shown->roaming != motion::no_index)
	{
		m_game.restore_roaming(id, shown->roaming);
	}
	if (enemy.shown_state == ai_state::wait_for_reset || m_game.withdrawn(id))
	{
		// Out of the world as on its last driver: a state entered would bring it back
		m_game.withdraw(id, true);
		enemy.asking.reset();
	}
	else
	{
		m_game.set_current_state(id, ai_state::invalid);
		if (const auto reaction = std::exchange(enemy.asking, std::nullopt))
		{
			if (is_client())
			{
				++m_counts.takes_granted;
			}
			m_game.react(id, *reaction);
		}
		else
		{
			std::optional<std::uint8_t> state;
			if (enemy.shown_state && askable(*enemy.shown_state) && *enemy.shown_state != ai_state::invalid)
			{
				state = *enemy.shown_state;
			}
			m_game.enter_state(id, state);
		}
	}
	enemy.shown_state.reset();
	enemy.extrapolating = false;
}

void WorldEnemies::show_puppets()
{
	const std::uint64_t now_us = m_callbacks.host_time_us();
	for (auto& [id, enemy] : m_loaded)
	{
		if (enemy.driven)
		{
			continue;
		}
		const auto remote = m_remotes.find(id);
		if (remote == m_remotes.end())
		{
			continue;
		}
		const auto shown = remote->second.buffer.at(now_us);
		if (!shown)
		{
			continue;
		}
		const std::optional<std::uint8_t> was = std::exchange(enemy.shown_state, shown->sample.ai_state);
		enemy.extrapolating = shown->extrapolating;
		// Out of the world or back as on its driver; a first sample in the world leaves this machine's load as it is
		if (const bool out = shown->sample.ai_state == ai_state::wait_for_reset;
			out != (was == ai_state::wait_for_reset))
		{
			m_game.withdraw(id, out);
		}
		m_game.show(id, shown->sample);
		// A chase another player held ended: this machine's player, still seen, is next
		if (was && reacting(*was) && !reacting(shown->sample.ai_state) && m_game.draws(id))
		{
			reacted(id, Reaction::detection);
		}
	}
}

void WorldEnemies::update()
{
	if (is_client() && m_in_game)
	{
		send_loads();
	}
	if (is_host())
	{
		assign_drivers();
	}
	if (is_client() && !m_in_game)
	{
		return;
	}
	for (auto& [id, enemy] : m_loaded)
	{
		if (const bool driven = drives(id); driven != enemy.driven)
		{
			turn(id, enemy, driven);
		}
	}
	show_puppets();
}

void WorldEnemies::on_event(const wire::Event& event)
{
	net::Reader reader(event.payload);
	NetId id;
	switch (static_cast<Type>(event.type))
	{
		case Type::refused:
			if (const auto enemy = read_id(event.payload))
			{
				++m_counts.takes_refused;
				core::log::debug("world enemies: the host refused this machine's take of {}", to_string(*enemy));
				take_answered(*enemy, false);
				return;
			}
			break;
		case Type::stun:
		{
			float duration = 0;
			if (serialize(reader, id) && reader.f32(duration) && reader.at_end())
			{
				if (const auto found = m_loaded.find(id); found != m_loaded.end() && found->second.driven)
				{
					++m_counts.stuns_run;
					m_game.stun(id, duration);
				}
				return;
			}
			break;
		}
		case Type::loaded:
		case Type::unloaded:
		case Type::take:
			break;
	}
	++m_counts.malformed;
	core::log::warn("world enemies: a malformed event of type {} was dropped", event.type);
}

void WorldEnemies::on_request(net::PlayerId from, const wire::Request& request)
{
	const auto type = static_cast<Type>(request.type);
	net::Reader reader(request.payload);
	bool ok = false;
	std::vector<NetId> ids;
	float duration = 0;
	NetId id;
	switch (type)
	{
		case Type::loaded:
		case Type::unloaded:
			if (auto read = read_ids(reader); read && reader.at_end())
			{
				ids = std::move(*read);
				ok = true;
			}
			break;
		case Type::take:
			ok = serialize(reader, id) && reader.at_end();
			break;
		case Type::stun:
			ok = serialize(reader, id) && reader.f32(duration) && reader.at_end();
			break;
		case Type::refused:
			break;
	}
	if (!ok)
	{
		++m_counts.malformed;
		core::log::warn("world enemies: a malformed request of type {} from player {} was dropped", request.type, from);
		return;
	}
	// One that left the host's game, or not yet in it: what it says of its loads is no longer, or not yet, so
	const std::vector<net::PlayerId> in_game = m_callbacks.clients_in_game();
	if (std::ranges::find(in_game, from) == in_game.end())
	{
		return;
	}
	switch (type)
	{
		case Type::loaded:
			for (const NetId enemy : ids)
			{
				m_loads[from].insert(enemy);
				m_records.try_emplace(enemy);
			}
			break;
		case Type::unloaded:
			// The client forgets its samples here; its next `loaded`, in this tick or later, gets the current one
			for (const NetId enemy : ids)
			{
				m_loads[from].erase(enemy);
				m_replicator.forget_sent(enemy, enemy_stream, from);
			}
			break;
		case Type::take:
			decide_take(from, id);
			break;
		case Type::stun:
			relay_stun(id, duration);
			break;
		case Type::refused:
			break;
	}
}

void WorldEnemies::on_state(NetId id, std::uint8_t stream, std::span<const std::byte> bytes, std::uint64_t)
{
	if (stream != enemy_stream)
	{
		return;
	}
	const auto sample = motion::decode_enemy(bytes);
	if (!sample)
	{
		++m_counts.malformed;
		core::log::warn("world enemies: a malformed sample of {} was dropped", to_string(id));
		return;
	}
	if (is_client() && !m_loaded.contains(id) && !m_sent.contains(id))
	{
		// Sent before the host took this machine's unload: forgotten as at the unload, so a load starts from the host's
		// current sample, not from this one played on
		m_remotes.erase(id);
		m_replicator.forget_received(id, stream);
		return;
	}
	const net::PlayerId driver = m_replicator.authority().owner(id);
	Remote& remote = m_remotes[id];
	const std::uint64_t arrival_us = m_callbacks.host_time_us();
	if (remote.buffer.samples() != 0 && remote.driver != driver)
	{
		remote.buffer.add_from_new_driver(*sample, arrival_us);
	}
	else
	{
		remote.buffer.add(*sample, arrival_us);
	}
	remote.driver = driver;
	if (!m_loaded.contains(id))
	{
		remote.buffer.trim();
	}
	if (is_host())
	{
		Record& record = m_records[id];
		record.state = sample->ai_state;
		record.taken = false;
	}
}

bool WorldEnemies::sends_to(NetId id, std::uint8_t stream, net::PlayerId player) const
{
	return stream != enemy_stream || has_loaded(player, id);
}

void WorldEnemies::write_state(std::vector<wire::StateEntry>& out)
{
	if (is_client() && !m_in_game)
	{
		return;
	}
	const std::uint64_t now_us = m_callbacks.host_time_us();
	for (auto& [id, enemy] : m_loaded)
	{
		if (!enemy.driven || !drives(id))
		{
			continue;
		}
		if (const auto read = m_game.sample(id))
		{
			const auto sample = enemy.track.sample(*read, now_us);
			const motion::EnemyChange change
				= enemy.written ? motion::enemy_change(*enemy.written, sample) : motion::EnemyChange::none;
			if (!enemy.written || change != motion::EnemyChange::none)
			{
				enemy.written = sample;
				enemy.last_change = change;
				++enemy.samples;
				++m_counts.samples_written;
				++m_counts.samples_by_change[static_cast<std::size_t>(change)];
			}
		}
		if (!enemy.written)
		{
			continue;
		}
		// The same bytes again once nothing changed: not sent again once acknowledged
		out.push_back({ id, enemy_stream, 0, motion::encode(*enemy.written) });
		if (is_host())
		{
			Record& record = m_records[id];
			record.state = enemy.written->ai_state;
			record.taken = false;
		}
	}
}

void WorldEnemies::reset()
{
	m_sent.clear();
	m_loads.clear();
	m_records.clear();
	m_remotes.clear();
	for (auto& [id, enemy] : m_loaded)
	{
		enemy.asking.reset();
		enemy.shown_state.reset();
		enemy.extrapolating = false;
		enemy.track = {};
		enemy.written.reset();
		if (is_host())
		{
			m_records.try_emplace(id);
		}
	}
}

void WorldEnemies::player_left(net::PlayerId player)
{
	m_loads.erase(player);
}

WorldEnemies::View WorldEnemies::view() const
{
	View view;
	view.loaded = m_loaded.size();
	view.counts = m_counts;
	std::vector<EnemyView> puppets;
	for (const auto& [id, enemy] : m_loaded)
	{
		EnemyView row{ .id = id,
			.driver = m_replicator.authority().owner(id),
			.driven = enemy.driven,
			.state = enemy.driven && enemy.written ? std::optional(enemy.written->ai_state) : enemy.shown_state,
			.extrapolating = enemy.extrapolating,
			.asking = enemy.asking.has_value(),
			.samples = enemy.samples,
			.last_change = enemy.last_change };
		if (enemy.driven)
		{
			++view.driven;
			view.enemies.push_back(row);
		}
		else
		{
			++view.puppets;
			puppets.push_back(row);
		}
	}
	std::ranges::stable_sort(view.enemies, std::ranges::greater{}, &EnemyView::samples);
	if (view.enemies.size() > shown_in_view)
	{
		view.enemies.resize(shown_in_view);
	}
	for (const EnemyView& row : puppets)
	{
		if (view.enemies.size() == shown_in_view)
		{
			break;
		}
		view.enemies.push_back(row);
	}
	return view;
}

} // namespace e33::game
