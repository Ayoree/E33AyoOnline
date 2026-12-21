#pragma once

#include <e33/net/address.hpp>
#include <e33/net/function_ref.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace e33::net
{

using PlayerId = std::uint8_t;
inline constexpr PlayerId host_player = 0;
inline constexpr PlayerId to_all = 0xFF; // host only: every client
using BlobId = std::uint32_t;
// A timed-out client tries to get back this long, and the host keeps its place as long.
inline constexpr std::uint64_t reconnect_window_us = 120'000'000;

// What the application sends on. Reliable messages arrive once and in order; state messages may be lost, and an
// older one never arrives after a newer one.
enum class Channel : std::uint8_t
{
	reliable,
	state,
};

// The wire channels; the application sees only Channel and blobs.
inline constexpr std::size_t channel_count = 5;

// The largest message send() takes on each channel: a reliable message is split into packets, a state message fits
// one.
inline constexpr std::size_t max_reliable_message = 64 * 1024;
inline constexpr std::size_t max_state_message = 1175;

enum class Status : std::uint8_t
{
	idle,
	resolving, // a client looking up the host's name, or entering its Steam lobby
	connecting,
	awaiting_approval, // a client the host has not accepted yet
	connected, // a client in a session
	reconnecting, // a client whose link timed out, joining again with its token
	hosting, // the host of a session
	ended, // the last session ended; end_reason says why, until the next host() or join()
};

enum class EndReason : std::uint8_t
{
	none,
	left,
	host_closed,
	timeout,
	unreachable,
	address_invalid,
	address_not_found,
	bind_failed,
	rejected_protocol,
	rejected_mod_version,
	rejected_game_build,
	rejected_full,
	protocol_error,
	receive_overflow,
	declined, // the host declined the join request
	host_busy, // the host has too many join requests waiting
	no_free_character, // the host's game has no character free for another player
	steam_unavailable,
	lobby_create_failed,
	lobby_join_failed,
	reconnect_failed, // a client lost the host and could not get back in time; the detail says why
};

enum class TransportKind : std::uint8_t
{
	none,
	ip,
	steam,
};

[[nodiscard]] std::string_view to_string(EndReason reason) noexcept;
[[nodiscard]] std::string_view to_string(Status status) noexcept;
// The wire protocol's version, which both sides of a session must share.
[[nodiscard]] std::uint16_t protocol_version() noexcept;

// One link's numbers, written by the network thread and read live by the UI.
struct LinkStats
{
	std::atomic<std::uint32_t> srtt_us = 0;
	std::atomic<std::uint32_t> rttvar_us = 0;
	std::atomic<std::uint32_t> rto_us = 0;
	std::atomic<float> loss = 0.0f; // 0..1, an exponential average over packet outcomes
	std::atomic<std::uint64_t> packets_sent = 0;
	std::atomic<std::uint64_t> packets_received = 0;
	std::atomic<std::uint64_t> bytes_sent = 0;
	std::atomic<std::uint64_t> bytes_received = 0;
	std::atomic<std::uint64_t> resends = 0;
	std::array<std::atomic<std::uint32_t>, channel_count> queued{}; // messages waiting to go out or for an ack
	std::atomic<std::uint64_t> unsent_bytes = 0; // reliable data not yet sent
	std::atomic<bool> has_clock = false;
	std::atomic<std::int64_t> clock_offset_us = 0; // client: the host's session clock minus the local clock
	// What the transport says about the path (Steam): 0 unknown, 1 direct, 2 relayed; its own ping.
	std::atomic<std::uint8_t> path = 0;
	std::atomic<std::uint32_t> path_ping_ms = 0;
};

struct PlayerView
{
	PlayerId id = 0;
	std::string name;
	bool is_host = false;
	bool is_local = false;
	// The link that measures this player's round trip to the host, where this process has it: the host has one
	// per client, a client has its own. Null for the other rows, which use the host's figures below.
	std::shared_ptr<const LinkStats> link;
	std::uint32_t host_rtt_ms = 0; // the host's figures, refreshed every second
	float host_loss = 0.0f;
	// A timed-out client whose place the host keeps for its return; the host also knows until when.
	bool away = false;
	std::uint64_t away_until_us = 0;
};

struct BlobView
{
	BlobId id = 0;
	PlayerId peer = 0;
	bool outgoing = false;
	std::uint64_t total = 0;
	std::shared_ptr<const std::atomic<std::uint64_t>> done; // bytes delivered so far (live)
};

struct PublicIp
{
	enum class State : std::uint8_t
	{
		none,
		pending,
		found,
		failed,
	};
	State state = State::none;
	std::string address; // the IPv4 address when found
	std::string service; // the service that told it, when found
};

struct SteamState
{
	enum class State : std::uint8_t
	{
		waiting, // the game has not started Steam yet
		ready,
		unavailable,
	};
	State state = State::waiting;
	std::string reason; // why it is unavailable
	bool overlay_enabled = false;
};

struct SteamLobby
{
	enum class State : std::uint8_t
	{
		none,
		pending,
		ready,
	};
	State state = State::none;
	std::uint64_t id = 0;
};

// A player asking to join, waiting for the host's answer.
struct JoinRequestView
{
	std::uint32_t id = 0;
	std::string name; // as the client gives it in the handshake
	bool steam = false;
	std::string steam_name; // the name Steam gives for the requester's SteamID; empty until known
	bool on_friends_list = false;
	std::string address; // by IP: the requester's IP
	std::uint64_t since_us = 0;
};

// The session as the UI sees it. Republished only when its structure changes; the counters inside are live.
struct SessionView
{
	Status status = Status::idle;
	TransportKind transport = TransportKind::none;
	std::string address; // a client: the host's address, or its Steam name; the host: empty
	std::uint16_t port = 0; // the host: the port it listens on
	std::uint64_t started_us = 0; // when the current status began, on the steady clock (for "connecting… 3 s")
	// The random id the host drew at hosting, the same on every machine of the session; a client's from its first
	// accept, 0 until then
	std::uint64_t session_id = 0;
	PlayerId local_id = 0;
	std::vector<PlayerView> players; // everyone, the local player included
	// Whether `players` is the host's roster: a client's holds at most the host's row and its own from its connect or
	// its return until the host's roster comes. The host's always is.
	bool roster_current = false;
	std::vector<BlobView> blobs;
	PublicIp public_ip; // the host only
	SteamState steam;
	SteamLobby steam_lobby; // the host on Steam
	std::vector<JoinRequestView> join_requests; // the host
	EndReason end_reason = EndReason::none;
	std::string end_detail;
	// A client reconnecting: until when it tries, and its handshake attempt from 1.
	std::uint64_t reconnect_until_us = 0;
	std::uint32_t reconnect_attempt = 0;
};

struct MessageEvent
{
	PlayerId from = 0;
	Channel channel = Channel::reliable;
	std::vector<std::byte> data;
};
struct BlobEvent
{
	PlayerId from = 0;
	std::uint32_t tag = 0;
	std::vector<std::byte> data;
};
struct PlayerJoined
{
	PlayerId id = 0;
	std::string name;
	bool rejoined = false; // back in its kept place after a timeout
};
struct PlayerLeft
{
	PlayerId id = 0;
	EndReason reason = EndReason::none;
};
using Event = std::variant<MessageEvent, BlobEvent, PlayerJoined, PlayerLeft>;

// The host: what of a client's reliable message goes on to every other client as it arrives; empty for nothing.
// Called on the network thread.
using Forward = std::function<std::vector<std::byte>(PlayerId from, std::span<const std::byte> data)>;

// What the handshake compares. net does not know what a mod version or a game build is: it compares the strings.
struct Identity
{
	std::string mod_version;
	std::string game_build;
	// Called on the calling thread by host(), join() and player_name().
	std::function<std::string()> player_name;
};

// Of a join address without a port, and the session window's starting port for hosting by IP.
inline constexpr std::uint16_t default_port = 33033;

struct Options
{
	int max_players = 3; // the host's limit, the host included
	bool deliver_events = true; // queue events for poll(); off when nothing consumes them
	bool look_up_public_ip = true; // the host asks for its public IP
	bool join_approval = false; // the host approves each join; the mod turns it on
};

// A co-op session: hosting, or a client of one. Every method is thread-safe; the work happens on the network
// thread, which lives as long as the Session.
class Session
{
public:
	[[nodiscard]] static std::expected<std::unique_ptr<Session>, std::string> create(
		Identity identity, Options options);
	~Session();
	Session(const Session&) = delete;
	Session& operator=(const Session&) = delete;

	void host(std::uint16_t port);
	// Hosts over Steam with a friends-only lobby; ends with steam_unavailable when Steam is not ready.
	void host_steam();
	// "1.2.3.4", "1.2.3.4:33033", "[::1]:33033", "name.example:33033"; a missing port is default_port.
	void join(std::string address);
	// Joins the session of a Steam lobby; before Steam is ready it waits for it (+connect_lobby at startup).
	void join_steam_lobby(std::uint64_t lobby);
	// The host on Steam: opens the Steam overlay's invite dialog for the lobby.
	void invite_friends();
	// The host's answer to a join request (JoinRequestView::id). The reason is declined or no_free_character.
	void accept(std::uint32_t request);
	void decline(std::uint32_t request, EndReason reason = EndReason::declined);
	// The host ends a client's place in the session and tells it why (no_free_character).
	void remove(PlayerId player, EndReason reason);
	// Leaves the session or cancels a join in progress.
	void leave();
	// leave(), then waits up to `timeout` for the disconnect to be sent. For the game closing its window.
	void leave_and_wait(std::chrono::milliseconds timeout);

	[[nodiscard]] std::shared_ptr<const SessionView> view() const;
	// The name this player hosts and joins with: the chosen one, or Identity::player_name's (Steam's), cleaned.
	[[nodiscard]] std::string player_name() const;
	// The player's own name, cleaned (e33/net/player_name.hpp); empty, or nothing usable, goes back to Steam's.
	// Takes effect on the next host or join.
	void set_player_name(std::string_view name);
	// The chosen name; empty when the player has not chosen one.
	[[nodiscard]] std::string chosen_player_name() const;
	// Identity::player_name's (Steam's), cleaned.
	[[nodiscard]] std::string default_player_name() const;
	[[nodiscard]] int max_players() const noexcept;

	// A client sends to the host (`to` is ignored); the host to one client or to_all. False if there is no session,
	// the message is too large (max_reliable_message, max_state_message), or the peer's send queue is full.
	bool send(PlayerId to, Channel channel, std::span<const std::byte> data);
	// At most 256 MiB. Returns 0 if there is no session or the blob is too large.
	BlobId send_blob(PlayerId to, std::uint32_t tag, std::span<const std::byte> data);
	// Calls `sink` for each queued event, on the calling thread.
	void poll(FunctionRef<void(const Event&)> sink);
	// The host's forward of clients' messages; it must be thread-safe and read only immutable data. Empty turns it off.
	void set_forward(Forward forward);

	// The host's session clock in microseconds: the host's own, a client's estimate of it. 0 outside a session.
	[[nodiscard]] std::uint64_t host_time_us() const noexcept;

	// How many times the network thread has woken, for the dev window.
	[[nodiscard]] std::uint64_t wakes() const noexcept;

private:
	struct Impl;
	explicit Session(std::unique_ptr<Impl> impl);
	std::unique_ptr<Impl> m_impl;
};

// The addresses of this machine that others on the LAN can reach: up, non-loopback, unicast.
[[nodiscard]] std::vector<Address> local_addresses();

// The steady clock in microseconds, the time base of the whole module.
[[nodiscard]] std::uint64_t steady_now_us() noexcept;

} // namespace e33::net
