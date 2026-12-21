#include "steam_dispatch.hpp"

#include "protocol.hpp"

#include <e33/core/log.hpp>

#include <algorithm>
#include <charconv>
#include <cstring>
#include <format>
#include <ranges>
#include <utility>

namespace e33::net
{

namespace
{

std::string bounded(const char* text, std::size_t size)
{
	return std::string(text, strnlen(text, size));
}

} // namespace

std::string enter_response_text(steam::EnterResponse response)
{
	using steam::EnterResponse;
	switch (response)
	{
		case EnterResponse::success:
			return "joined";
		case EnterResponse::does_not_exist:
			return "the session no longer exists";
		case EnterResponse::not_allowed:
		case EnterResponse::clan_disabled:
			return "you are not allowed to join";
		case EnterResponse::full:
			return "the session is full";
		case EnterResponse::error:
			return "Steam reported an error";
		case EnterResponse::banned:
			return "you are banned from this session";
		case EnterResponse::limited:
			return "your Steam account is limited";
		case EnterResponse::community_ban:
			return "your Steam account has a community ban";
		case EnterResponse::member_blocked_you:
			return "a player in the session has blocked you";
		case EnterResponse::you_blocked_member:
			return "you have blocked a player in the session";
		case EnterResponse::rate_limit:
			return "too many attempts, try again in a moment";
	}
	return std::format("Steam response {}", static_cast<std::uint32_t>(response));
}

SteamDispatch::SteamDispatch(Binder binder, std::function<std::uint64_t()> clock)
	: m_binder(std::move(binder)), m_clock(std::move(clock))
{
	m_handler = [this](int id, const void* data)
	{
		on_callback(id, data);
	};
}

void SteamDispatch::dispatch()
{
	const std::uint64_t now = m_clock();
	if (m_last_dispatch != 0)
	{
		const std::uint64_t interval = now - m_last_dispatch;
		m_interval_total.fetch_add(interval, std::memory_order_relaxed);
		if (interval > m_interval_longest.load(std::memory_order_relaxed))
		{
			m_interval_longest.store(interval, std::memory_order_relaxed);
		}
	}
	m_last_dispatch = now;
	m_dispatch_calls.fetch_add(1, std::memory_order_relaxed);

	std::shared_ptr<steam::SteamApi> current;
	bool started_late = false;
	{
		const std::scoped_lock guard(m_lock);
		m_dispatched = true;
		if (m_lifting == Lifting::not_started)
		{
			m_lifting = Lifting::none;
			m_state = SteamState{};
			started_late = true;
		}
		// Steam not logged on yet is lifted by attach() below
		if (m_state.state == SteamState::State::unavailable && m_lifting != Lifting::not_logged_on)
		{
			return;
		}
		current = m_api;
	}
	if (started_late)
	{
		core::log::info("net: the game has started Steam after all");
		post(steam_event::State{ SteamState{} });
	}
	if (!current)
	{
		attach();
		return;
	}

	std::vector<std::function<void(steam::SteamApi&)>> calls;
	{
		const std::scoped_lock guard(m_lock);
		calls.swap(m_queue);
	}
	for (auto& call : calls)
	{
		call(*current);
	}
	apply_rich_presence(*current);
	poll_calls();
	std::erase_if(m_waiting,
		[&](const SessionWaiting& waiting)
		{
			return now - waiting.since >= protocol::handshake_give_up;
		});

	const bool overlay = current->overlay_enabled();
	SteamState state;
	{
		const std::scoped_lock guard(m_lock);
		state = m_state;
	}
	if (overlay != state.overlay_enabled)
	{
		state.overlay_enabled = overlay;
		set_state(state);
	}
}

void SteamDispatch::attach()
{
	if (m_bind_failed)
	{
		return;
	}
	if (!m_bound)
	{
		auto bound = m_binder();
		if (!bound)
		{
			m_bind_failed = true;
			core::log::warn("net: Steam unavailable: {}", bound.error());
			set_state(SteamState{ SteamState::State::unavailable, bound.error(), false });
			return;
		}
		m_bound = std::move(*bound);
	}
	if (!m_bound->ready())
	{
		SteamState state{ SteamState::State::unavailable, "Steam is offline", false };
		{
			const std::scoped_lock guard(m_lock);
			if (!m_engine_started || m_state.state != SteamState::State::waiting)
			{
				return;
			}
			m_lifting = Lifting::not_logged_on;
			m_state = state;
		}
		core::log::warn("net: Steam unavailable: {}", state.reason);
		post(steam_event::State{ std::move(state) });
		return;
	}
	m_bound->start(&m_handler);
	const auto api = std::make_shared<steam::GatedApi>(std::move(m_bound));
	const std::string persona = api->persona_name();
	const bool overlay = api->overlay_enabled();
	{
		const std::scoped_lock guard(m_lock);
		m_api = api;
		m_persona = persona;
		m_lifting = Lifting::none;
	}
	core::log::info("net: Steam ready (relay network access requested)");
	set_state(SteamState{ SteamState::State::ready, {}, overlay });
}

void SteamDispatch::disable(std::string reason)
{
	core::log::warn("net: Steam unavailable: {}", reason);
	set_state(SteamState{ SteamState::State::unavailable, std::move(reason), false });
}

void SteamDispatch::engine_started()
{
	SteamState state{ SteamState::State::unavailable, "the game has not started Steam", false };
	{
		const std::scoped_lock guard(m_lock);
		m_engine_started = true;
		if (m_dispatched || m_state.state != SteamState::State::waiting)
		{
			return;
		}
		m_lifting = Lifting::not_started;
		m_state = state;
	}
	core::log::warn("net: Steam unavailable: {}", state.reason);
	post(steam_event::State{ std::move(state) });
}

void SteamDispatch::shut_down()
{
	SteamState state{ SteamState::State::unavailable, "Steam has shut down", false };
	std::shared_ptr<steam::GatedApi> gate;
	steam::RichPresenceKeys shown;
	{
		const std::scoped_lock guard(m_lock);
		m_lifting = Lifting::none;
		m_state = state;
		gate = std::move(m_api);
		shown = std::exchange(m_presence_applied, {});
		m_presence_wanted.clear();
		m_presence_changed = false;
	}
	if (gate)
	{
		// After the gate has closed, so a dispatch in flight cannot set a key again behind these
		gate->close(
			[&](steam::SteamApi& api)
			{
				for (const auto& key : shown | std::views::keys)
				{
					api.set_rich_presence(key.c_str(), "");
				}
			});
	}
	core::log::info("net: Steam shuts down; the mod no longer calls it");
	post(steam_event::State{ std::move(state) });
}

void SteamDispatch::on_callback(int id, const void* data)
{
	const std::shared_ptr<steam::SteamApi> current = api();
	if (!current || data == nullptr)
	{
		return;
	}
	switch (id)
	{
		case steam::game_lobby_join_requested_id:
		{
			const auto* request = static_cast<const steam::GameLobbyJoinRequested*>(data);
			post(steam_event::JoinRequested{ request->lobby, current->user_name(request->friend_id) });
			return;
		}
		case steam::game_rich_presence_join_requested_id:
		{
			const auto* request = static_cast<const steam::GameRichPresenceJoinRequested*>(data);
			const std::string connect = bounded(request->connect, sizeof(request->connect));
			const std::optional<std::uint64_t> lobby = steam::connect_lobby(connect);
			if (!lobby || *lobby == 0)
			{
				core::log::warn("net: ignoring a Steam join from {}: '{}' is not ours", request->friend_id, connect);
				return;
			}
			post(steam_event::JoinRequested{ *lobby, current->user_name(request->friend_id) });
			return;
		}
		case steam::lobby_enter_id:
			if (static_cast<const steam::LobbyEnter*>(data)->lobby == m_lobby)
			{
				refresh_members();
			}
			return;
		case steam::lobby_chat_update_id:
			if (static_cast<const steam::LobbyChatUpdate*>(data)->lobby == m_lobby)
			{
				refresh_members();
			}
			return;
		case steam::session_request_id:
		{
			const auto* request = static_cast<const steam::SessionRequest*>(data);
			if (request->remote.type == steam::identity_type_steam_id)
			{
				on_session_request(request->remote.steam_id);
			}
			return;
		}
		case steam::session_failed_id:
		{
			const steam::ConnectionInfo& info = static_cast<const steam::SessionFailed*>(data)->info;
			core::log::warn("net: Steam session with {} failed: {} ({})",
				info.remote.type == steam::identity_type_steam_id ? std::to_string(info.remote.steam_id) : "?",
				info.end_reason, bounded(info.end_debug, sizeof(info.end_debug)));
			return;
		}
		default:
			return;
	}
}

void SteamDispatch::on_session_request(std::uint64_t id)
{
	if (!m_owned)
	{
		core::log::debug("net: Steam session request from {} ignored: no lobby of ours", id);
		return;
	}
	if (answered(id))
	{
		api()->accept_session(id);
		return;
	}
	const auto waiting = std::ranges::find(m_waiting, id, &SessionWaiting::id);
	if (waiting == m_waiting.end())
	{
		core::log::debug("net: Steam session request from {} ignored: not in the lobby", id);
		m_waiting.push_back(SessionWaiting{ id, m_clock() });
	}
}

void SteamDispatch::refresh_members()
{
	if (m_lobby == 0)
	{
		return;
	}
	const std::shared_ptr<steam::SteamApi> current = api();
	std::vector<std::uint64_t> members = current->lobby_members(m_lobby);
	if (members != m_members)
	{
		m_members = members;
		post(steam_event::Members{ m_lobby, std::move(members) });
	}
	accept_waiting();
}

bool SteamDispatch::answered(std::uint64_t id) const
{
	return std::ranges::contains(m_members, id) || std::ranges::contains(m_kept, id);
}

void SteamDispatch::accept_waiting()
{
	if (!m_owned)
	{
		return;
	}
	const std::shared_ptr<steam::SteamApi> current = api();
	std::erase_if(m_waiting,
		[&](const SessionWaiting& waiting)
		{
			if (!answered(waiting.id))
			{
				return false;
			}
			current->accept_session(waiting.id);
			return true;
		});
}

void SteamDispatch::poll_calls()
{
	const std::shared_ptr<steam::SteamApi> current = api();
	std::erase_if(m_calls,
		[&](const PendingCall& call)
		{
			if (call.kind == CallKind::create)
			{
				steam::LobbyCreated result{};
				const auto failed = current->call_result(
					call.call, steam::lobby_created_id, &result, static_cast<int>(sizeof(result)));
				if (failed)
				{
					on_created(call, failed, result);
				}
				return failed.has_value();
			}
			steam::LobbyEnter result{};
			const auto failed
				= current->call_result(call.call, steam::lobby_enter_id, &result, static_cast<int>(sizeof(result)));
			if (failed)
			{
				on_entered(call, failed, result);
			}
			return failed.has_value();
		});
}

void SteamDispatch::on_created(const PendingCall& call, std::optional<bool> failed, const steam::LobbyCreated& result)
{
	if (*failed || result.result != steam::result_ok)
	{
		post(steam_event::LobbyCreated{ call.generation,
			std::unexpected(
				*failed ? std::string("the call failed") : std::format("Steam result {}", result.result)) });
		return;
	}
	const std::shared_ptr<steam::SteamApi> current = api();
	current->set_lobby_data(result.lobby, steam::lobby_key, std::to_string(protocol::version).c_str());
	current->set_lobby_joinable(result.lobby, true);
	m_lobby = result.lobby;
	m_owned = true;
	m_members.clear();
	m_waiting.clear();
	refresh_members();
	post(steam_event::LobbyCreated{ call.generation, result.lobby });
}

void SteamDispatch::on_entered(const PendingCall& call, std::optional<bool> failed, const steam::LobbyEnter& result)
{
	if (*failed)
	{
		post(steam_event::LobbyEntered{ call.generation, std::unexpected(LobbyJoinError{ false, "the call failed" }) });
		return;
	}
	const auto response = static_cast<steam::EnterResponse>(result.response);
	if (response != steam::EnterResponse::success)
	{
		post(steam_event::LobbyEntered{ call.generation,
			std::unexpected(LobbyJoinError{ response == steam::EnterResponse::full, enter_response_text(response) }) });
		return;
	}
	const std::shared_ptr<steam::SteamApi> current = api();
	LobbyEntered entered;
	entered.lobby = result.lobby;
	entered.owner = current->lobby_owner(result.lobby);
	entered.owner_name = current->user_name(entered.owner);
	entered.ours = !current->lobby_data(result.lobby, steam::lobby_key).empty();
	m_lobby = result.lobby;
	m_owned = false;
	m_members.clear();
	m_waiting.clear();
	refresh_members();
	post(steam_event::LobbyEntered{ call.generation, std::move(entered) });
}

void SteamDispatch::queue(std::function<void(steam::SteamApi&)> call)
{
	const std::scoped_lock guard(m_lock);
	m_queue.push_back(std::move(call));
}

void SteamDispatch::create_lobby(std::uint64_t generation, int max_members)
{
	queue(
		[this, generation, max_members](steam::SteamApi& api)
		{
			const std::uint64_t call = api.create_lobby(max_members);
			if (call == 0)
			{
				post(steam_event::LobbyCreated{ generation, std::unexpected(std::string("Steam refused the call")) });
				return;
			}
			m_calls.push_back(PendingCall{ call, CallKind::create, generation });
		});
}

void SteamDispatch::join_lobby(std::uint64_t generation, std::uint64_t lobby)
{
	queue(
		[this, generation, lobby](steam::SteamApi& api)
		{
			const std::uint64_t call = api.join_lobby(lobby);
			if (call == 0)
			{
				post(steam_event::LobbyEntered{
					generation, std::unexpected(LobbyJoinError{ false, "Steam refused the call" }) });
				return;
			}
			m_calls.push_back(PendingCall{ call, CallKind::join, generation });
		});
}

void SteamDispatch::leave_lobby(std::uint64_t lobby)
{
	queue(
		[this, lobby](steam::SteamApi& api)
		{
			api.leave_lobby(lobby);
			if (m_lobby == lobby)
			{
				m_lobby = 0;
				m_owned = false;
				m_members.clear();
				m_waiting.clear();
			}
		});
}

void SteamDispatch::invite_friends(std::uint64_t lobby)
{
	queue(
		[lobby](steam::SteamApi& api)
		{
			api.invite_dialog(lobby);
		});
}

void SteamDispatch::look_up_user(std::uint64_t user)
{
	queue(
		[this, user](steam::SteamApi& api)
		{
			post(steam_event::User{ user, api.user_name(user), api.is_friend(user) });
		});
}

void SteamDispatch::answer_kept(std::vector<std::uint64_t> accounts)
{
	queue(
		[this, accounts = std::move(accounts)](steam::SteamApi&)
		{
			m_kept = accounts;
			accept_waiting();
		});
}

void SteamDispatch::set_rich_presence(steam::RichPresenceKeys keys)
{
	const std::scoped_lock guard(m_lock);
	m_presence_wanted = std::move(keys);
	m_presence_changed = true;
}

void SteamDispatch::rich_presence_overwritten()
{
	core::log::info("net: the game wrote its own Steam rich presence; the mod's keys go back at the next dispatch");
	const std::scoped_lock guard(m_lock);
	m_presence_overwritten = true;
}

void SteamDispatch::apply_rich_presence(steam::SteamApi& api)
{
	std::vector<std::pair<std::string, std::string>> changes;
	{
		const std::scoped_lock guard(m_lock);
		const bool overwritten = std::exchange(m_presence_overwritten, false);
		if (!std::exchange(m_presence_changed, false) && !overwritten)
		{
			return;
		}
		for (const auto& [key, value] : m_presence_wanted)
		{
			const auto applied = m_presence_applied.find(key);
			if (overwritten || applied == m_presence_applied.end() || applied->second != value)
			{
				changes.emplace_back(key, value);
			}
		}
		const auto drop = [&](const std::string& key)
		{
			if (!m_presence_wanted.contains(key))
			{
				changes.emplace_back(key, std::string());
			}
		};
		if (overwritten)
		{
			// The game's write may have brought back any key the mod once set, with an old value
			std::ranges::for_each(m_presence_given, drop);
		}
		else
		{
			std::ranges::for_each(m_presence_applied | std::views::keys, drop);
		}
		m_presence_applied = m_presence_wanted;
		m_presence_given.insert_range(m_presence_wanted | std::views::keys);
	}
	for (const auto& [key, value] : changes)
	{
		if (!api.set_rich_presence(key.c_str(), value.c_str()))
		{
			core::log::warn("net: Steam refused the rich presence key {} = '{}'", key, value);
		}
	}
}

void SteamDispatch::set_listener(std::function<void(SteamEvent)> listener)
{
	SteamState state;
	{
		const std::scoped_lock guard(m_lock);
		m_listener = listener;
		state = m_state;
	}
	if (listener)
	{
		listener(steam_event::State{ state });
	}
}

void SteamDispatch::set_state(SteamState state)
{
	{
		const std::scoped_lock guard(m_lock);
		m_state = state;
	}
	post(steam_event::State{ std::move(state) });
}

void SteamDispatch::post(SteamEvent event)
{
	std::function<void(SteamEvent)> listener;
	{
		const std::scoped_lock guard(m_lock);
		listener = m_listener;
	}
	if (listener)
	{
		listener(std::move(event));
	}
}

std::shared_ptr<steam::SteamApi> SteamDispatch::api() const
{
	const std::scoped_lock guard(m_lock);
	return m_api;
}

std::string SteamDispatch::persona_name() const
{
	const std::scoped_lock guard(m_lock);
	return m_persona;
}

steam::DispatchStats SteamDispatch::stats() const noexcept
{
	const std::uint64_t calls = m_dispatch_calls.load(std::memory_order_relaxed);
	return steam::DispatchStats{
		.calls = calls,
		.average_interval_us = calls > 1 ? m_interval_total.load(std::memory_order_relaxed) / (calls - 1) : 0,
		.longest_interval_us = m_interval_longest.load(std::memory_order_relaxed),
	};
}

SteamDispatch& steam_dispatch()
{
	// Never destroyed: steam_api keeps pointers to its callback objects for as long as the process runs.
	static SteamDispatch* const instance = new SteamDispatch(&steam::bind_api, &steady_now_us);
	return *instance;
}

namespace steam
{

std::string persona_name()
{
	return steam_dispatch().persona_name();
}

std::optional<std::uint64_t> connect_lobby(std::string_view text)
{
	constexpr std::string_view flag = "+connect_lobby";
	const auto at = text.find(flag);
	if (at == std::string_view::npos)
	{
		return std::nullopt;
	}
	std::string_view rest = text.substr(at + flag.size());
	rest.remove_prefix(std::min(rest.find_first_not_of(' '), rest.size()));
	std::uint64_t lobby = 0;
	const auto [end, error] = std::from_chars(rest.data(), rest.data() + rest.size(), lobby);
	if (error != std::errc() || (end != rest.data() + rest.size() && *end != ' '))
	{
		return 0;
	}
	return lobby;
}

RichPresenceKeys rich_presence_keys(const RichPresence& presence)
{
	RichPresenceKeys keys;
	keys.emplace("status", presence.status);
	if (!presence.group.empty())
	{
		keys.emplace("steam_player_group", presence.group);
		keys.emplace("steam_player_group_size", std::to_string(presence.group_size));
	}
	if (presence.lobby != 0)
	{
		keys.emplace("connect", std::format("+connect_lobby {}", presence.lobby));
	}
	return keys;
}

void set_rich_presence(RichPresenceKeys keys)
{
	steam_dispatch().set_rich_presence(std::move(keys));
}

void rich_presence_overwritten() noexcept
{
	try
	{
		steam_dispatch().rich_presence_overwritten();
	}
	catch (...)
	{
		// Called from inside the game's own presence call
	}
}

void on_dispatch() noexcept
{
	try
	{
		steam_dispatch().dispatch();
	}
	catch (...)
	{
		// The game's own callbacks run right after this: an error of ours must not take them down.
	}
}

void disable(std::string reason)
{
	steam_dispatch().disable(std::move(reason));
}

void engine_started()
{
	steam_dispatch().engine_started();
}

void shut_down() noexcept
{
	try
	{
		steam_dispatch().shut_down();
	}
	catch (...)
	{
		// The game's own shutdown runs right after this
	}
}

DispatchStats dispatch_stats() noexcept
{
	return steam_dispatch().stats();
}

} // namespace steam

} // namespace e33::net
