#include "flow.hpp"

#include <e33/core/log.hpp>

#include <algorithm>
#include <format>
#include <set>

namespace e33::game
{

namespace
{

std::string hashes_text(const Hashes& hashes)
{
	std::string text;
	for (std::size_t d = 0; d < domain_count; ++d)
	{
		text += std::format("{}{} {:016x}", d == 0 ? "" : ", ", to_string(static_cast<Domain>(d)), hashes[d]);
	}
	return text;
}

void report_unknown(const std::vector<std::string>& names)
{
	static std::set<std::string> reported;
	for (const std::string& name : names)
	{
		if (reported.insert(name).second)
		{
			core::log::info("game: the save property {} is in no hash domain", name);
		}
	}
}

// The snapshot's GVAS read back and hashed, or why not.
std::expected<std::pair<gvas::File, Hashes>, std::string> hash_gvas(
	std::span<const std::byte> bytes, std::span<const std::string_view> left_out = {})
{
	auto file = gvas::read(bytes);
	if (!file)
	{
		return std::unexpected(file.error());
	}
	const Digest result = digest(*file, bytes, left_out);
	report_unknown(result.unknown);
	return std::pair{ std::move(*file), result.hashes };
}

// A game action or a dialogue running at the host's arrival (a trigger zone's rerun after a retry's reload, a level's
// intro) can keep its game busy until after a battle it starts: the travellers are judged at once instead, and the
// pause for those still loading holds it until they are in game
[[nodiscard]] bool arrival_hashable(Busy busy) noexcept
{
	return busy == Busy::none || busy == Busy::game_action || busy == Busy::dialogue;
}

std::string map_of(const gvas::File& file, std::span<const std::byte> bytes)
{
	for (const gvas::Property& property : file.properties)
	{
		if (property.name == "MapToLoad")
		{
			return gvas::string_value(bytes, property).value_or(std::string());
		}
	}
	return {};
}

} // namespace

HostFlow::HostFlow(Game& game, Link& link, Replication& replication, std::function<bool(net::PlayerId)> watches)
	: m_game(game), m_link(link), m_replication(replication), m_watches(std::move(watches))
{}

HostFlow::~HostFlow()
{
	stop();
}

void HostFlow::player_joined(net::PlayerId id)
{
	m_clients[id] = Client{};
}

void HostFlow::player_left(net::PlayerId id)
{
	m_clients.erase(id);
}

void HostFlow::message(net::PlayerId from, const Message& message)
{
	Client& client = m_clients[from];
	if (std::holds_alternative<Prepared>(message))
	{
		client = Client{};
		client.state = HostState::waiting_safe;
		core::log::info("game: player {} is ready to receive the game", from);
	}
	else if (const auto* loaded_message = std::get_if<Loaded>(&message))
	{
		loaded(from, client, *loaded_message);
	}
	else if (std::holds_alternative<Travel>(message))
	{
		core::log::debug("game: ignoring a travel notice from player {}", from);
	}
	else if (const auto* checked_message = std::get_if<Checked>(&message))
	{
		checked(from, client, *checked_message);
	}
	else if (std::holds_alternative<Resync>(message))
	{
		if (resync(from))
		{
			core::log::info("game: player {} asked for a resync", from);
		}
	}
	else
	{
		core::log::debug("game: ignoring a message the host does not take from player {}", from);
	}
}

void HostFlow::loaded(net::PlayerId id, Client& client, const Loaded& message)
{
	if (client.state != HostState::loading)
	{
		return;
	}
	if (!m_snapshot || message.snapshot != m_snapshot->id)
	{
		// A late answer to a snapshot that is gone: the game has moved on, the client gets a fresh one. A client
		// that travels is loading the travel snapshot already.
		if (!client.travel)
		{
			client.state = HostState::waiting_safe;
		}
		return;
	}
	if (message.result != LoadResult::ok)
	{
		client.state = HostState::out_of_sync;
		client.failure = message.result;
		client.travel = false;
		core::log::warn("game: player {} could not load the game: {}", id, to_string(message.result));
		return;
	}
	if (client.travel)
	{
		// The host's map change resets some of its state as the client's does: what counts is the host on arrival
		client.loaded = message.hashes;
		if (m_arrival)
		{
			judge_arrival(id, client, message.hashes);
		}
		return;
	}
	judge(id, client, message.hashes, m_snapshot->hashes);
}

void HostFlow::judge(net::PlayerId id, Client& client, const Hashes& theirs, const Hashes& reference)
{
	client.travel = false;
	client.loaded.reset();
	// A check asked before this load is not answered: the client dropped it as it left the game
	client.checking = 0;
	client.check_again = false;
	client.check_whole = false;
	client.differing = differing(theirs, reference);
	if (client.differing == 0)
	{
		client.state = HostState::in_game;
		m_link.send(id, Verdict{ m_snapshot->id, 0, false });
		core::log::info("game: player {} is in the game, in sync", id);
	}
	else if (client.resyncs == 0)
	{
		++client.resyncs;
		client.state = HostState::waiting_safe;
		m_link.send(id, Verdict{ m_snapshot->id, client.differing, false });
		core::log::warn(
			"game: player {} differs after loading ({}): sending the game again", id, describe(client.differing));
		core::log::warn("game: theirs {}", hashes_text(theirs));
	}
	else
	{
		client.state = HostState::out_of_sync;
		m_link.send(id, Verdict{ m_snapshot->id, client.differing, true });
		core::log::warn("game: player {} is out of sync: {}", id, describe(client.differing));
		core::log::warn("game: theirs {}", hashes_text(theirs));
	}
}

void HostFlow::judge_arrival(net::PlayerId id, Client& client, const Hashes& theirs)
{
	if (m_arrival_through == m_snapshot->events_through)
	{
		judge(id, client, theirs, *m_arrival);
		return;
	}
	// The host's events since the travel snapshot are in its arrival and wait on the client until it is in the game
	client.travel = false;
	client.loaded.reset();
	client.differing = 0;
	client.state = HostState::in_game;
	client.checking = 0;
	client.check_again = true;
	client.check_whole = true;
	m_check_due = true;
	m_link.send(id, Verdict{ m_snapshot->id, 0, false });
	core::log::info("game: player {} is in the game; the host's events {} to {} came after the travel snapshot, so the "
					"two games are checked at their next safe moments",
		id, m_snapshot->events_through + 1, m_arrival_through);
}

void HostFlow::check(std::optional<net::PlayerId> held_for)
{
	m_check_due = true;
	m_check_all = true;
	if (held_for)
	{
		m_check_held_for.insert(*held_for);
		core::log::info("game: the check after the battle waits for player {}'s story event to end", *held_for);
	}
}

void HostFlow::release_check(net::PlayerId id)
{
	if (m_check_held_for.erase(id) != 0)
	{
		core::log::info("game: player {}'s story event ended: the check after the battle no longer waits for it", id);
	}
}

void HostFlow::start_check()
{
	const bool all = std::exchange(m_check_all, false);
	auto bytes = m_game.snapshot();
	if (!bytes)
	{
		core::log::warn("game: cannot hash the game for the check: {}", bytes.error());
		return;
	}
	const std::uint32_t id = m_next_id++;
	const std::uint32_t through = m_replication.events_through();
	std::array<std::optional<Hashes>, 2> hashes; // a battle's, then a travel's
	for (auto& [player, client] : m_clients)
	{
		if (client.state != HostState::in_game || !(all || client.check_again))
		{
			continue;
		}
		// A battle's check replaces a travel's still to come: the battle's own writes are what it leaves out
		const bool whole = client.check_whole && !all;
		std::optional<Hashes>& mine = hashes[whole ? 1 : 0];
		if (!mine)
		{
			auto hashed = hash_gvas(*bytes, whole ? std::span<const std::string_view>{} : left_out_after_battle);
			if (!hashed)
			{
				core::log::warn("game: cannot hash the game for the check: {}", hashed.error());
				return;
			}
			mine = hashed->second;
			core::log::info("game: after the {}, the players checked must match {} through event {}",
				whole ? "travel" : "battle", hashes_text(*mine), through);
		}
		client.checking = id;
		client.check_hashes = *mine;
		client.check_through = through;
		client.check_again = false;
		client.check_whole = whole;
		m_link.send(player, Check{ id, through, whole });
		core::log::info("game: player {} is asked for its hashes", player);
	}
}

void HostFlow::checked(net::PlayerId id, Client& client, const Checked& message)
{
	if (client.checking == 0 || message.id != client.checking)
	{
		return;
	}
	client.checking = 0;
	if (client.state != HostState::in_game)
	{
		return;
	}
	const std::string_view after = client.check_whole ? "travel" : "battle";
	if (message.events_through > client.check_through)
	{
		// Its hashes have events the host's lack: the two games are compared again, both at their next safe moment
		client.check_again = true;
		m_check_due = true;
		core::log::info("game: player {} answered the check after the {} through event {}, past the host's {}; "
						"asked again",
			id, after, message.events_through, client.check_through);
		return;
	}
	client.check_whole = false;
	client.differing = differing(message.hashes, client.check_hashes);
	if (client.differing == 0)
	{
		core::log::info("game: player {} is in sync after the {}", id, after);
		return;
	}
	client.state = HostState::waiting_safe;
	client.resyncs = 0;
	core::log::warn(
		"game: player {} differs after the {} ({}): sending the game again", id, after, describe(client.differing));
	core::log::warn("game: theirs {}", hashes_text(message.hashes));
}

void HostFlow::resync_all()
{
	for (auto& [id, client] : m_clients)
	{
		if (client.state == HostState::in_game || client.state == HostState::out_of_sync)
		{
			client.state = HostState::waiting_safe;
			client.resyncs = 0;
		}
	}
}

bool HostFlow::resync(net::PlayerId id)
{
	const auto found = m_clients.find(id);
	if (found == m_clients.end()
		|| (found->second.state != HostState::in_game && found->second.state != HostState::out_of_sync))
	{
		return false;
	}
	found->second.state = HostState::waiting_safe;
	found->second.resyncs = 0;
	return true;
}

bool HostFlow::has_travellers() const
{
	return std::ranges::any_of(m_clients,
		[](const auto& entry)
		{
			return entry.second.state == HostState::in_game || entry.second.state == HostState::out_of_sync;
		});
}

bool HostFlow::settled() const
{
	return !snapshot_holds() && !m_check_due
		   && std::ranges::none_of(m_clients,
			   [&](const auto& entry)
			   {
				   const Client& client = entry.second;
				   return !watches(entry.first)
						  && (client.checking != 0 || client.state == HostState::waiting_safe
							  || client.state == HostState::loading);
			   });
}

bool HostFlow::watches(net::PlayerId id) const
{
	return m_watches && m_watches(id);
}

bool HostFlow::any_player(HostState state) const
{
	return std::ranges::any_of(m_clients,
		[&](const auto& entry)
		{
			return entry.second.state == state && !watches(entry.first);
		});
}

bool HostFlow::player_loads() const
{
	return m_snapshot
		   && std::ranges::any_of(m_clients,
			   [&](const auto& entry)
			   {
				   const Client& client = entry.second;
				   return client.state == HostState::loading && client.snapshot == m_snapshot->id
						  && !watches(entry.first);
			   });
}

bool HostFlow::snapshot_holds() const
{
	return m_snapshot && (m_traveling || player_loads());
}

void HostFlow::drop_snapshot(std::string_view why)
{
	core::log::info(
		"game: snapshot {} is dropped, {}; the watchers loading it get the game again", m_snapshot->id, why);
	for (auto& [id, client] : m_clients)
	{
		if (client.state != HostState::loading || client.snapshot != m_snapshot->id)
		{
			continue;
		}
		client.travel = false;
		// A travelling client that answered waits for no other answer of its own
		if (std::exchange(client.loaded, std::nullopt))
		{
			client.state = HostState::waiting_safe;
		}
	}
	m_snapshot.reset();
	m_arrived = false;
	m_arrival.reset();
}

void HostFlow::map_changing()
{
	if (m_snapshot && !snapshot_holds())
	{
		drop_snapshot("as the host changes map");
	}
}

void HostFlow::battle_starting()
{
	if (m_snapshot && !snapshot_holds())
	{
		drop_snapshot("as the host's battle starts");
	}
}

void HostFlow::travel(const Destination& to, std::uint64_t now_us)
{
	if (m_snapshot || !has_travellers())
	{
		return;
	}
	auto snapshot = make_snapshot(to);
	if (!snapshot)
	{
		// The clients follow once the host has arrived, through a resync
		return;
	}
	std::size_t travellers = 0;
	for (auto& [id, client] : m_clients)
	{
		if (client.state != HostState::in_game && client.state != HostState::out_of_sync)
		{
			continue;
		}
		m_link.send(id, Travel{ snapshot->id });
		m_link.send_snapshot(id, snapshot->blob);
		client.state = HostState::loading;
		client.snapshot = snapshot->id;
		client.travel = true;
		client.loaded.reset();
		client.resyncs = 0;
		client.deadline_us = now_us + host_wait_timeout_us;
		++travellers;
	}
	core::log::info("game: changing map to {}; {} player(s) load it now", to.level, travellers);
	m_traveling = true;
	m_arrived = false;
	m_arrival.reset();
	m_snapshot = std::move(*snapshot);
}

void HostFlow::arrived()
{
	if (m_traveling)
	{
		m_traveling = false;
		m_arrived = true;
	}
}

void HostFlow::set_paused(bool paused)
{
	if (paused != m_paused)
	{
		m_paused = paused;
		m_game.set_paused(paused);
		core::log::info("game: {}", paused ? "paused while players join" : "resumed");
	}
}

std::optional<HostFlow::Snapshot> HostFlow::make_snapshot(const std::optional<Destination>& travel)
{
	auto bytes = m_game.snapshot();
	auto hashed = bytes ? hash_gvas(*bytes) : std::unexpected(bytes.error());
	if (!hashed)
	{
		m_error = hashed.error();
		core::log::warn("game: cannot make a snapshot: {}", m_error);
		return std::nullopt;
	}
	Snapshot snapshot;
	snapshot.id = m_next_id++;
	snapshot.hashes = hashed->second;
	snapshot.gvas_size = bytes->size();
	snapshot.travel = travel.has_value();
	const std::string map = map_of(hashed->first, *bytes);
	SnapshotCut cut = m_replication.cut();
	snapshot.events_through = cut.events_through;
	snapshot.blob
		= encode_snapshot(SnapshotHeader{ snapshot.id, snapshot.hashes, map, std::move(cut), travel }, *bytes);
	if (snapshot.blob.size() > max_snapshot_bytes)
	{
		m_error = std::format("the snapshot is {} bytes, over the limit", snapshot.blob.size());
		core::log::warn("game: {}", m_error);
		return std::nullopt;
	}
	core::log::info("game: snapshot {} of {}{}, {} bytes: {}", snapshot.id, map,
		travel ? " for the travel to " + travel->level : std::string(), snapshot.gvas_size,
		hashes_text(snapshot.hashes));
	m_error.clear();
	m_last_id = snapshot.id;
	m_last_size = snapshot.gvas_size;
	m_last_hashes = snapshot.hashes;
	m_last_gvas = std::move(*bytes);
	return snapshot;
}

void HostFlow::take_snapshot(std::uint64_t now_us)
{
	if (any_player(HostState::waiting_safe))
	{
		set_paused(true);
	}
	auto snapshot = make_snapshot(std::nullopt);
	if (!snapshot)
	{
		set_paused(false);
		m_retry_at_us = now_us + snapshot_retry_us;
		return;
	}
	m_snapshot = std::move(*snapshot);
}

void HostFlow::send_status(net::PlayerId id, Client& client)
{
	const Status status{ client.state, client.state == HostState::waiting_safe ? m_busy : Busy::none,
		m_paused || m_traveling };
	if (!client.sent || client.sent->state != status.state || client.sent->busy != status.busy
		|| client.sent->held != status.held)
	{
		m_link.send(id, status);
		client.sent = status;
	}
}

void HostFlow::tick(std::uint64_t now_us)
{
	const auto any_in = [&](HostState state)
	{
		return std::ranges::any_of(m_clients,
			[&](const auto& entry)
			{
				return entry.second.state == state;
			});
	};

	const bool travellers_loading = std::ranges::any_of(m_clients,
		[&](const auto& entry)
		{
			return entry.second.travel && !watches(entry.first);
		});
	if (m_arrived && !m_arrival && arrival_hashable(m_game.busy()))
	{
		if (auto bytes = m_game.snapshot())
		{
			if (auto hashed = hash_gvas(*bytes))
			{
				m_arrival = hashed->second;
				m_arrival_through = m_replication.events_through();
				core::log::info("game: arrived; the players who travelled must match {}", hashes_text(*m_arrival));
			}
		}
	}
	if (m_arrival)
	{
		for (auto& [id, client] : m_clients)
		{
			if (client.travel && client.loaded)
			{
				const Hashes theirs = *client.loaded;
				judge_arrival(id, client, theirs);
			}
		}
	}
	std::erase_if(m_check_held_for,
		[&](net::PlayerId id)
		{
			const auto held = m_clients.find(id);
			if (held != m_clients.end() && in_host_game(held->second.state))
			{
				return false;
			}
			core::log::info(
				"game: player {} is out of this game: the check after the battle no longer waits for it", id);
			return true;
		});
	if (m_check_due && m_check_held_for.empty() && !snapshot_holds() && m_game.busy() == Busy::none)
	{
		m_check_due = false;
		start_check();
	}

	// Here first, the host waits for the players still loading, as for a join, but for the watchers. Only once its
	// arrival is hashed: a pause before its safe moment would hold it there, a pawn still falling after the map change
	// frozen in the air.
	if (m_arrival && travellers_loading)
	{
		set_paused(true);
	}

	if (!any_in(HostState::waiting_safe))
	{
		m_busy = Busy::none;
	}
	else if (!m_snapshot && now_us >= m_retry_at_us)
	{
		const Busy busy = m_game.busy();
		if (busy != m_busy && busy != Busy::none)
		{
			core::log::info("game: a player waits to join: {}", to_string(busy));
		}
		m_busy = busy;
		if (busy == Busy::none)
		{
			take_snapshot(now_us);
		}
	}

	// A snapshot the host's events have passed since lacks them for a client that starts waiting now: that one waits
	// for a fresh snapshot
	const bool current = m_snapshot && m_snapshot->events_through == m_replication.events_through();
	for (auto& [id, client] : m_clients)
	{
		if (current && !m_snapshot->travel && client.state == HostState::waiting_safe)
		{
			m_link.send_snapshot(id, m_snapshot->blob);
			client.state = HostState::loading;
			client.snapshot = m_snapshot->id;
			client.deadline_us = now_us + host_wait_timeout_us;
		}
		else if (client.state == HostState::loading && now_us >= client.deadline_us)
		{
			client.state = HostState::out_of_sync;
			client.failure = LoadResult::timeout;
			client.travel = false;
			core::log::warn("game: player {} has not loaded the game in time; not waiting any longer", id);
		}
	}

	// A travel snapshot goes once every client that travelled is checked; one that differs waits for a fresh one
	const bool travel_done = m_snapshot && m_snapshot->travel && !m_traveling
							 && std::ranges::none_of(m_clients,
								 [](const auto& entry)
								 {
									 return entry.second.travel;
								 });
	if (travel_done)
	{
		m_snapshot.reset();
		m_arrived = false;
		m_arrival.reset();
	}
	if (m_snapshot && !m_snapshot->travel
		&& std::ranges::none_of(m_clients,
			[&](const auto& entry)
			{
				return entry.second.state == HostState::loading && entry.second.snapshot == m_snapshot->id;
			}))
	{
		m_snapshot.reset();
	}
	// A player waits for no watcher's load: the snapshot kept for those goes, and a fresh one comes for everyone
	// waiting
	if (m_snapshot && !snapshot_holds() && any_player(HostState::waiting_safe))
	{
		drop_snapshot("as a player waits for the host's game");
	}
	// The host's gameplay waits for the players loading its game: a watcher given a character while it loads is one
	if (m_snapshot && !m_snapshot->travel && player_loads())
	{
		set_paused(true);
	}
	// One waiting for a snapshot the host cannot make now does not hold the pause: what keeps the host busy must go on
	if (!player_loads() && (!any_player(HostState::waiting_safe) || m_busy != Busy::none))
	{
		set_paused(false);
	}
	// After the pause is decided: the clients in the game pause and resume with it in the same tick
	for (auto& [id, client] : m_clients)
	{
		send_status(id, client);
	}
}

void HostFlow::stop()
{
	m_clients.clear();
	m_snapshot.reset();
	m_check_held_for.clear();
	m_traveling = false;
	m_arrived = false;
	m_arrival.reset();
	m_busy = Busy::none;
	set_paused(false);
}

HostFlow::View HostFlow::view() const
{
	View view;
	for (const auto& [id, client] : m_clients)
	{
		view.players.push_back(Player{ id, client.state, client.differing, client.failure });
	}
	view.paused = m_paused;
	view.busy = m_busy;
	view.snapshot = m_last_id;
	view.snapshot_size = m_last_size;
	view.hashes = m_last_hashes;
	view.error = m_error;
	return view;
}

ClientFlow::ClientFlow(Game& game, Link& link, Replication& replication)
	: m_game(game), m_link(link), m_replication(replication)
{}

void ClientFlow::set_isolation(bool on)
{
	m_isolated = on;
	m_game.set_isolation(on);
}

void ClientFlow::update_hold()
{
	const bool held = m_status.held && (m_state == State::in_game || m_state == State::checking);
	if (held != m_held)
	{
		m_held = held;
		m_game.set_paused(held);
		core::log::info("game: {}", held ? "paused while the other players load" : "resumed with the host");
	}
}

void ClientFlow::start()
{
	if (m_state == State::leaving)
	{
		m_start_pending = true;
		return;
	}
	if (m_state != State::idle)
	{
		return;
	}
	m_status = {};
	m_failure = LoadResult::ok;
	m_differing = 0;
	m_out_of_sync = false;
	set_isolation(true);
	m_replication.hold();
	m_link.send(net::host_player, Prepared{});
	m_state = State::waiting;
	core::log::info("game: joining the host's game; this game's saves are kept off the disk from now on");
}

void ClientFlow::link_lost()
{
	if (!in_host_game())
	{
		return;
	}
	// The game stays on its map, isolated; what was awaited of the host is not coming
	m_check.reset();
	m_checked_gvas.clear();
	m_checked_travel = false;
	m_status = {};
	if (m_state != State::loading)
	{
		m_state = State::waiting;
	}
	update_hold();
}

void ClientFlow::link_back()
{
	if (!in_host_game())
	{
		return;
	}
	m_failure = LoadResult::ok;
	m_differing = 0;
	m_out_of_sync = false;
	if (m_state == State::loading)
	{
		// The host's game comes again once this load is over: a snapshot is not taken while loading
		m_prepare_after_load = true;
		return;
	}
	m_replication.hold();
	m_link.send(net::host_player, Prepared{});
	m_state = State::waiting;
	core::log::info("game: back in the host's session; its game comes again");
}

void ClientFlow::message(const Message& message)
{
	if (const auto* status = std::get_if<Status>(&message))
	{
		m_status = *status;
	}
	else if (const auto* verdict = std::get_if<Verdict>(&message))
	{
		if (m_state != State::checking || verdict->snapshot != m_snapshot)
		{
			return;
		}
		m_differing = verdict->differing;
		if (verdict->differing != 0)
		{
			++m_mismatches;
			if (m_travel_loaded && !verdict->out_of_sync)
			{
				// A travel's snapshot is the host before its map change: its game at its arrival comes next
				m_checked_gvas = m_loaded_gvas;
				m_checked_travel = true;
			}
			else
			{
				log_differences(m_last_gvas, m_loaded_gvas, "after loading");
				keep_desync(m_last_gvas, m_loaded_gvas);
			}
		}
		if (verdict->differing == 0)
		{
			m_out_of_sync = false;
			m_state = State::in_game;
			core::log::info("game: in the host's game, in sync");
			m_replication.in_game();
		}
		else if (!verdict->out_of_sync)
		{
			m_state = State::waiting;
			core::log::warn(
				"game: differs from the host ({}); the host sends its game again", describe(verdict->differing));
		}
		else
		{
			m_out_of_sync = true;
			m_state = State::in_game;
			core::log::warn("game: out of sync with the host: {}", describe(verdict->differing));
			m_replication.in_game();
		}
	}
	else if (const auto* check = std::get_if<Check>(&message))
	{
		if (m_state == State::in_game)
		{
			m_check = *check;
		}
	}
	else if (std::holds_alternative<Travel>(message))
	{
		if (m_state == State::in_game || m_state == State::checking)
		{
			// The host's events from here on belong to the travel snapshot that follows
			m_replication.hold();
			m_state = State::waiting;
			core::log::info("game: the host is changing map; loading the new one at once");
		}
	}
	else
	{
		core::log::debug("game: ignoring a message a client does not take");
	}
	update_hold();
}

void ClientFlow::snapshot(std::span<const std::byte> blob, std::uint64_t now_us)
{
	if (m_state != State::waiting && m_state != State::checking && m_state != State::in_game)
	{
		core::log::debug("game: ignoring a snapshot in state {}", to_string(m_state));
		return;
	}
	const auto view = decode_snapshot(blob);
	if (!view)
	{
		core::log::warn("game: the host's snapshot is malformed");
		fail(LoadResult::bad_header);
		return;
	}
	m_snapshot = view->header.id;
	m_remote = view->header.hashes;
	m_replication.cut_received(view->header.cut);
	const auto file = gvas::read(view->gvas);
	const auto own = m_game.own_header();
	if (!file || !own || file->header != *own)
	{
		core::log::warn("game: the host's save does not match this game: {}",
			!file ? file.error() : (!own ? std::string("this game's own format is unknown") : "a different format"));
		fail(LoadResult::bad_header);
		return;
	}
	// The host's game came again after a check: what differed
	if (!m_checked_gvas.empty() && !view->header.travel)
	{
		if (m_checked_travel)
		{
			log_differences(view->gvas, m_checked_gvas, "after the travel");
		}
		else
		{
			log_differences(view->gvas, m_checked_gvas, "after the battle", left_out_after_battle);
		}
		keep_desync(view->gvas, std::move(m_checked_gvas));
	}
	m_checked_gvas.clear();
	m_checked_travel = false;
	m_travel_loaded = view->header.travel.has_value();
	// A resync on this game's map keeps the character where it stands, and its riding with the place; a travel arrives
	// at the host's spawn point, riding as this player rode, but the host's load of another save arrives at the save's
	// place, riding as the save has it
	const bool own_map = !view->header.travel && !m_map.empty() && m_map == view->header.map;
	Kept kept;
	if (own_map)
	{
		kept.place = m_game.place();
	}
	if (kept.place || (view->header.travel && !view->header.travel->load))
	{
		kept.riding = m_game.riding();
	}
	// Loading from here on: the game's own load changes map, which a client in the host's game may not do itself
	m_state = State::loading;
	update_hold();
	const LoadResult started = m_game.load(view->gvas, view->header.travel, kept);
	if (started != LoadResult::ok)
	{
		fail(started);
		return;
	}
	m_map = view->header.travel ? view->header.travel->level : view->header.map;
	m_last_gvas.assign(view->gvas.begin(), view->gvas.end());
	m_load_in_progress = true;
	m_deadline_us = now_us + client_load_timeout_us;
	core::log::info("game: loading the host's game: snapshot {} of {}, {} bytes{}{}", m_snapshot,
		view->header.travel ? view->header.travel->level + " (a travel)" : view->header.map, view->gvas.size(),
		kept.place ? ", where this player stands" : "",
		kept.riding ? (*kept.riding ? ", this player riding" : ", this player walking") : "");
}

void ClientFlow::map_ready()
{
	if (m_state == State::leaving)
	{
		m_load_in_progress = false;
		return;
	}
	if (m_state != State::loading)
	{
		return;
	}
	m_load_in_progress = false;
	if (std::exchange(m_prepare_after_load, false))
	{
		m_replication.hold();
		m_link.send(net::host_player, Prepared{});
		m_state = State::waiting;
		core::log::info("game: back in the host's session; its game comes again");
		return;
	}
	auto bytes = m_game.snapshot();
	auto hashed = bytes ? hash_gvas(*bytes) : std::unexpected(bytes.error());
	if (!hashed)
	{
		core::log::warn("game: cannot hash the loaded game: {}", hashed.error());
		fail(LoadResult::failed);
		return;
	}
	m_local = hashed->second;
	m_loaded_gvas = std::move(*bytes);
	m_link.send(net::host_player, Loaded{ m_snapshot, LoadResult::ok, m_local });
	m_state = State::checking;
	core::log::info("game: loaded; checking with the host: {}", hashes_text(m_local));
	update_hold();
}

void ClientFlow::load_failed(LoadResult result)
{
	if (m_state == State::leaving)
	{
		m_load_in_progress = false;
	}
	else if (m_state == State::loading)
	{
		m_load_in_progress = false;
		fail(result);
	}
}

void ClientFlow::keep_desync(std::span<const std::byte> host, std::vector<std::byte> here)
{
	m_desync_host.assign(host.begin(), host.end());
	m_desync_here = std::move(here);
	++m_desyncs;
}

void ClientFlow::log_differences(std::span<const std::byte> host, std::span<const std::byte> here,
	std::string_view when, std::span<const std::string_view> left_out)
{
	const auto host_file = gvas::read(host);
	const auto here_file = gvas::read(here);
	if (!host_file || !here_file)
	{
		return;
	}
	// At most a few keys of each kind, for a line one can read
	const auto keys = [](std::string_view what, const std::vector<std::string>& list)
	{
		constexpr std::size_t shown = 8;
		std::string text;
		for (std::size_t i = 0; i < std::min(list.size(), shown); ++i)
		{
			text += (i == 0 ? std::string() : std::string(", ")) + list[i];
		}
		if (list.size() > shown)
		{
			text += std::format(" and {} more", list.size() - shown);
		}
		return list.empty() ? std::string() : std::format("; {}: {}", what, text);
	};
	for (const Difference& difference : differences(*host_file, host, *here_file, here, left_out))
	{
		core::log::warn("game: {} ({}) differs {}: {} bytes in the host's snapshot, {} here{}{}{}", difference.property,
			to_string(difference.domain), when, difference.host, difference.here,
			keys("only in the host's", difference.only_host), keys("only here", difference.only_here),
			keys("another value", difference.changed));
	}
}

void ClientFlow::report(LoadResult result)
{
	m_link.send(net::host_player, Loaded{ m_snapshot, result, {} });
}

void ClientFlow::fail(LoadResult result)
{
	core::log::warn("game: cannot join the host's game: {}", to_string(result));
	m_failure = result;
	report(result);
	m_link.leave();
	begin_leaving(false);
}

void ClientFlow::begin_leaving(bool title_requested)
{
	m_map.clear();
	// A passed check is never answered, so its game would be compared with the next session's first snapshot
	m_checked_gvas.clear();
	m_checked_travel = false;
	m_prepare_after_load = false;
	m_replication.out_of_game();
	m_state = State::leaving;
	m_title_requested = title_requested;
	update_hold();
}

void ClientFlow::quit_to_title()
{
	if (!in_host_game())
	{
		return;
	}
	core::log::info("game: left the host's game for the title screen");
	m_load_in_progress = false;
	m_link.leave();
	begin_leaving(true);
}

void ClientFlow::session_ended()
{
	if (in_host_game())
	{
		core::log::info("game: the session ended; returning to the title screen");
		begin_leaving(false);
	}
}

void ClientFlow::request_resync()
{
	if (m_state == State::in_game)
	{
		m_link.send(net::host_player, Resync{});
		await_game();
	}
}

void ClientFlow::await_game()
{
	if (m_state == State::in_game)
	{
		m_state = State::waiting;
		m_replication.hold();
		update_hold();
	}
}

void ClientFlow::tick(std::uint64_t now_us)
{
	if (m_state == State::loading && now_us >= m_deadline_us)
	{
		m_load_in_progress = false;
		fail(LoadResult::timeout);
	}
	if (m_check && m_state != State::in_game)
	{
		m_check.reset();
	}
	if (m_check && m_game.busy() == Busy::none)
	{
		const bool whole = m_check->whole;
		auto bytes = m_game.snapshot();
		auto hashed = bytes ? hash_gvas(*bytes, whole ? std::span<const std::string_view>{} : left_out_after_battle)
							: std::unexpected(bytes.error());
		if (hashed)
		{
			m_local = hashed->second;
			m_link.send(net::host_player, Checked{ m_check->id, m_local, m_replication.events_through() });
			core::log::info("game: after the {}: {}", whole ? "travel" : "battle", hashes_text(m_local));
			m_checked_gvas = std::move(*bytes);
			m_checked_travel = whole;
		}
		else
		{
			core::log::warn("game: cannot hash the game for the check: {}", hashed.error());
		}
		m_check.reset();
	}
	if (m_state != State::leaving)
	{
		return;
	}
	if (!m_title_requested)
	{
		if (!m_load_in_progress || now_us >= m_deadline_us)
		{
			m_load_in_progress = false;
			m_game.go_to_title();
			m_title_requested = true;
		}
	}
	else if (m_game.settled_at_title())
	{
		m_game.reload_slot_list();
		set_isolation(false);
		m_state = State::idle;
		core::log::info("game: at the title screen; this game's saves are written again");
		if (m_start_pending)
		{
			m_start_pending = false;
			start();
		}
	}
}

ClientFlow::View ClientFlow::view() const
{
	View view;
	view.state = m_state;
	view.host_state = m_status.state;
	view.busy = m_status.busy;
	view.failure = m_failure;
	view.differing = m_differing;
	view.out_of_sync = m_out_of_sync;
	view.isolated = m_isolated;
	view.paused = m_held;
	view.snapshot = m_snapshot;
	view.snapshot_size = m_last_gvas.size();
	view.local = m_local;
	view.remote = m_remote;
	view.mismatches = m_mismatches;
	view.desyncs = m_desyncs;
	return view;
}

std::string_view to_string(ClientState state) noexcept
{
	switch (state)
	{
		case ClientState::idle:
			return "idle";
		case ClientState::waiting:
			return "waiting";
		case ClientState::loading:
			return "loading";
		case ClientState::checking:
			return "checking";
		case ClientState::in_game:
			return "in game";
		case ClientState::leaving:
			return "leaving";
	}
	return "?";
}

} // namespace e33::game
