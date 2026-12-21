#pragma once

#include "steam_api.hpp"

#include <e33/net/session.hpp>
#include <e33/net/steam.hpp>

#include <atomic>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace e33::net
{

struct LobbyEntered
{
	std::uint64_t lobby = 0;
	std::uint64_t owner = 0;
	std::string owner_name;
	bool ours = false; // the lobby carries our key
};

struct LobbyJoinError
{
	bool full = false;
	std::string detail;
};

// What the dispatch thread reports to the session.
namespace steam_event
{
struct State
{
	SteamState state;
};
struct LobbyCreated
{
	std::uint64_t generation = 0;
	std::expected<std::uint64_t, std::string> lobby;
};
struct LobbyEntered
{
	std::uint64_t generation = 0;
	std::expected<net::LobbyEntered, LobbyJoinError> result;
};
struct Members
{
	std::uint64_t lobby = 0;
	std::vector<std::uint64_t> members;
};
struct JoinRequested
{
	std::uint64_t lobby = 0;
	std::string from;
};
struct User
{
	std::uint64_t id = 0;
	std::string name;
	bool is_friend = false;
};
} // namespace steam_event

using SteamEvent = std::variant<steam_event::State, steam_event::LobbyCreated, steam_event::LobbyEntered,
	steam_event::Members, steam_event::JoinRequested, steam_event::User>;

// The work done on Steam's dispatch thread, inside the game's SteamAPI_RunCallbacks: attaching once Steam is
// ready, the calls the network thread queues, call results, callbacks, and the lobby's members. Session requests
// are accepted here, only from members of a lobby we own.
class SteamDispatch
{
public:
	using Binder = std::function<std::expected<std::unique_ptr<steam::SteamApi>, std::string>()>;

	SteamDispatch(Binder binder, std::function<std::uint64_t()> clock);
	SteamDispatch(const SteamDispatch&) = delete;
	SteamDispatch& operator=(const SteamDispatch&) = delete;

	// The dispatch thread, before each SteamAPI_RunCallbacks.
	void dispatch();
	// A Steam callback, on the dispatch thread.
	void on_callback(int id, const void* data);
	// Steam stays unavailable for this reason.
	void disable(std::string reason);
	// The engine's first tick. A game that has not called SteamAPI_RunCallbacks by then runs without Steam: it is
	// unavailable until a first call comes after all. From then on, Steam not logged on is unavailable until it is.
	void engine_started();
	// The game is about to shut Steam down, on its own thread: the rich presence keys set are emptied, Steam stays
	// unavailable, and every call of the API handed out does nothing once a call in flight on another thread has
	// returned.
	void shut_down();

	// Thread-safe. The listener gets the current state at once.
	void set_listener(std::function<void(SteamEvent)> listener);
	[[nodiscard]] std::shared_ptr<steam::SteamApi> api() const; // null until ready
	[[nodiscard]] std::string persona_name() const;
	[[nodiscard]] steam::DispatchStats stats() const noexcept;
	void create_lobby(std::uint64_t generation, int max_members);
	void join_lobby(std::uint64_t generation, std::uint64_t lobby);
	void leave_lobby(std::uint64_t lobby);
	void invite_friends(std::uint64_t lobby);
	void look_up_user(std::uint64_t user);
	// The accounts whose place the host keeps: their sessions are accepted though they are not in our lobby.
	void answer_kept(std::vector<std::uint64_t> accounts);
	// Applied at the next dispatch while Steam is ready.
	void set_rich_presence(steam::RichPresenceKeys keys);
	// The game has written its own rich presence: the next dispatch gives Steam every wanted key again and empties
	// every other key the mod has given.
	void rich_presence_overwritten();

private:
	enum class CallKind
	{
		create,
		join,
	};
	struct PendingCall
	{
		std::uint64_t call = 0;
		CallKind kind = CallKind::create;
		std::uint64_t generation = 0;
	};
	struct SessionWaiting
	{
		std::uint64_t id = 0;
		std::uint64_t since = 0;
	};
	// An unavailable Steam the game's calls lift: not started by the engine's first tick, or not logged on after it
	enum class Lifting : std::uint8_t
	{
		none,
		not_started,
		not_logged_on,
	};

	void queue(std::function<void(steam::SteamApi&)> call);
	void attach();
	void poll_calls();
	void on_created(const PendingCall& call, std::optional<bool> failed, const steam::LobbyCreated& result);
	void on_entered(const PendingCall& call, std::optional<bool> failed, const steam::LobbyEnter& result);
	void refresh_members();
	[[nodiscard]] bool answered(std::uint64_t id) const;
	void accept_waiting();
	void on_session_request(std::uint64_t id);
	void apply_rich_presence(steam::SteamApi& api);
	void set_state(SteamState state);
	void post(SteamEvent event);

	Binder m_binder;
	std::function<std::uint64_t()> m_clock;
	steam::CallbackObject::Handler m_handler; // what the callback objects call

	// The dispatch thread's
	std::unique_ptr<steam::SteamApi> m_bound; // bound but not ready yet
	bool m_bind_failed = false;
	std::vector<PendingCall> m_calls;
	std::uint64_t m_lobby = 0; // the lobby we are in
	bool m_owned = false; // we created it
	std::vector<std::uint64_t> m_members;
	std::vector<std::uint64_t> m_kept; // accounts whose place the host keeps
	std::vector<SessionWaiting> m_waiting; // session requests from users not (yet) in our lobby
	std::uint64_t m_last_dispatch = 0;

	mutable std::mutex m_lock;
	std::shared_ptr<steam::GatedApi> m_api;
	std::vector<std::function<void(steam::SteamApi&)>> m_queue;
	std::function<void(SteamEvent)> m_listener;
	SteamState m_state;
	std::string m_persona;
	bool m_dispatched = false; // the game has called SteamAPI_RunCallbacks
	bool m_engine_started = false;
	Lifting m_lifting = Lifting::none;
	steam::RichPresenceKeys m_presence_wanted;
	// What Steam was given; under the lock, so the shutdown's thread empties exactly these
	steam::RichPresenceKeys m_presence_applied;
	std::set<std::string, std::less<>> m_presence_given; // every key the mod has given a value
	bool m_presence_changed = false;
	bool m_presence_overwritten = false;

	std::atomic<std::uint64_t> m_dispatch_calls = 0;
	std::atomic<std::uint64_t> m_interval_total = 0;
	std::atomic<std::uint64_t> m_interval_longest = 0;
};

// The process's, bound to the game's steam_api64.dll.
[[nodiscard]] SteamDispatch& steam_dispatch();

// "the session is full" and the like, for a lobby enter response.
[[nodiscard]] std::string enter_response_text(steam::EnterResponse response);

} // namespace e33::net
