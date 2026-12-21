#pragma once

#include "blob.hpp"
#include "clock_sync.hpp"
#include "connection.hpp"
#include "protocol.hpp"
#include "public_ip.hpp"
#include "steam_dispatch.hpp"
#include "udp_transport.hpp"

#include <e33/net/session.hpp>
#include <e33/net/transport.hpp>

#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace e33::net
{

// What the core needs from the outside world; the service gives it real sockets, tests give it memory ones.
struct Environment
{
	// The transport of a session: port 0 for an ephemeral one (a client).
	std::function<std::expected<std::unique_ptr<Transport>, std::string>(std::uint16_t port)> open_transport;
	std::function<std::uint64_t()> random;
	Resolver* resolver = nullptr; // null: only IP literals can be joined
	// Starts the public IP lookup; its result comes back through SessionCore::on_public_ip with the generation.
	std::function<void(std::uint64_t generation)> start_public_ip_lookup;
	// Every event for poll(); false when the queue is over its limit.
	std::function<bool(Event&&)> emit;
	std::function<void(std::shared_ptr<const SessionView>)> publish;
	// host clock = local clock + offset while `valid`.
	std::function<void(bool valid, std::int64_t offset)> publish_clock;

	// Steam; null without it. Lobby results come back through on_lobby_created and on_lobby_entered with the
	// generation, user lookups through on_steam_user.
	std::function<std::expected<std::unique_ptr<Transport>, std::string>()> open_steam_transport;
	std::function<void(std::uint64_t generation, int max_members)> create_lobby;
	std::function<void(std::uint64_t generation, std::uint64_t lobby)> join_lobby;
	std::function<void(std::uint64_t lobby)> leave_lobby;
	std::function<void(std::uint64_t lobby)> invite_friends;
	std::function<void(std::uint64_t steam_id)> look_up_user;
	// The accounts whose place the host keeps: answered though Steam may have taken them out of the lobby.
	std::function<void(std::vector<std::uint64_t> accounts)> answer_kept;
};

// The single-threaded session state machine.
// Time is passed in, in microseconds of the steady clock. The service drives it from the network thread; tests
// drive it directly.
class SessionCore
{
public:
	SessionCore(Identity identity, Options options, Environment environment);
	~SessionCore();
	SessionCore(const SessionCore&) = delete;
	SessionCore& operator=(const SessionCore&) = delete;

	void host(std::uint16_t port, std::uint64_t now);
	void host_steam(std::uint64_t now);
	void join(const std::string& address, std::uint64_t now);
	void join_steam_lobby(std::uint64_t lobby, std::uint64_t now);
	void leave(std::uint64_t now);
	void invite_friends();
	// The host's answer to a join request; false if there is no such request or the session is full.
	bool accept(std::uint32_t request, std::uint64_t now);
	void decline(std::uint32_t request, EndReason reason, std::uint64_t now);
	void remove(PlayerId player, EndReason reason, std::uint64_t now);

	bool send(PlayerId to, Channel channel, std::span<const std::byte> data, std::uint64_t now);
	void set_forward(Forward forward);
	// `id` is the caller's, unique within the session.
	bool send_blob(PlayerId to, BlobId id, std::uint32_t tag, std::shared_ptr<const std::vector<std::byte>> data,
		std::uint64_t now);
	void on_public_ip(std::uint64_t generation, PublicIpResult address, std::uint64_t now);

	// Steam's reports, from the dispatch thread through the service.
	void on_steam_state(SteamState state, std::uint64_t now);
	void on_lobby_created(std::uint64_t generation, std::expected<std::uint64_t, std::string> lobby, std::uint64_t now);
	void on_lobby_entered(
		std::uint64_t generation, std::expected<LobbyEntered, LobbyJoinError> result, std::uint64_t now);
	void on_lobby_members(std::uint64_t lobby, std::vector<std::uint64_t> members);
	void on_steam_join_request(std::uint64_t lobby, std::string from, std::uint64_t now);
	void on_steam_user(std::uint64_t steam_id, std::string name, bool is_friend);

	// Drains the transports and handles every datagram.
	void receive(std::uint64_t now);
	// Timers, resends, keepalives; sends everything due.
	void update(std::uint64_t now);
	// The earliest time update() has something to do; UINT64_MAX for nothing.
	[[nodiscard]] std::uint64_t next_deadline(std::uint64_t now) const;
	// The handles to wait on for datagrams and name resolution.
	void wait_handles(std::vector<void*>& out) const;

	[[nodiscard]] Status status() const noexcept
	{
		return m_status;
	}
	[[nodiscard]] const std::shared_ptr<const SessionView>& view() const noexcept
	{
		return m_view;
	}

	// For tests: the handling of one datagram that arrived at `now`, as receive() does it.
	void on_datagram(const Address& from, std::span<const std::byte> data, std::uint64_t now);

private:
	enum class Role
	{
		none,
		host,
		client,
	};

	enum class Phase
	{
		requesting, // sending connect_request
		replying, // sending challenge_reply
	};

	struct Peer
	{
		Address address;
		PlayerId id = 0;
		std::string name;
		std::uint64_t client_nonce = 0;
		std::uint64_t rejoin_token = 0; // a client's, given at its admission
		std::unique_ptr<Connection> connection;
		BlobSender blobs_out;
		BlobReceiver blobs_in;
		std::optional<Path> path; // the last one logged
	};

	struct Lingering
	{
		std::unique_ptr<Transport> transport;
		std::uint64_t until;
		TransportKind kind;
	};

	struct JoinRequest
	{
		std::uint32_t id = 0;
		Address address;
		std::uint64_t client_nonce = 0;
		std::string name;
		std::string steam_name;
		bool on_friends_list = false;
		std::uint64_t since = 0;
		std::uint64_t last_seen = 0;
	};

	struct Declined
	{
		Address address;
		std::uint64_t client_nonce = 0;
		std::uint64_t until = 0;
		protocol::RejectReason reason = protocol::RejectReason::declined;
	};

	struct Forget
	{
		Address address;
		std::uint64_t at = 0;
	};

	// A timed-out client's place, kept for its return with its token.
	struct Kept
	{
		std::uint64_t token = 0;
		PlayerId id = 0;
		std::string name;
		Address address;
		std::uint64_t until = 0;
	};

	// Starting a session
	void begin(std::uint64_t now);
	void start_hosting(std::unique_ptr<Transport> transport, TransportKind kind, std::uint64_t now);
	[[nodiscard]] std::expected<std::unique_ptr<Transport>, std::string> open_for(const Address& address);
	[[nodiscard]] bool active() const noexcept;

	// The host side
	void host_datagram(
		const Address& from, const protocol::Header& header, Reader& reader, std::size_t size, std::uint64_t now);
	void host_connect_request(const Address& from, const protocol::Header& header, Reader& reader, std::uint64_t now);
	void host_challenge_reply(const Address& from, Reader& reader, std::uint64_t now);
	// A returning client's token: true when it was admitted back into its kept place.
	bool rejoin(const Address& from, std::uint64_t client_nonce, std::uint64_t token, std::uint64_t now);
	// `kept`: the place a returning client comes back to.
	Peer& admit(const Address& from, std::uint64_t client_nonce, const std::string& name, std::uint64_t now,
		const Kept* kept = nullptr);
	bool host_deliver(Peer& peer, protocol::ChannelId channel, std::span<const std::byte> data, std::uint64_t now);
	// The forward's result of a client's reliable message, queued to every other client
	void forward(PlayerId from, std::span<const std::byte> data);
	void send_reject(const Address& to, std::uint64_t nonce, protocol::RejectReason reason);
	void send_reject_copies(const Address& to, std::uint64_t nonce, protocol::RejectReason reason);
	void send_accept(const Peer& peer);
	void remove_client(PlayerId id, EndReason reason, bool notify, std::uint64_t now);
	void broadcast_roster();
	void broadcast_roster_stats();
	void update_requests(std::uint64_t now);
	[[nodiscard]] std::uint64_t cookie(const Address& from, std::uint64_t nonce, std::uint64_t epoch) const;
	[[nodiscard]] bool full() const noexcept;
	[[nodiscard]] bool admissible(const Address& from) const noexcept;
	[[nodiscard]] Peer* client_at(const Address& address) noexcept;
	[[nodiscard]] std::uint64_t host_time(std::uint64_t now) const noexcept;

	// The client side
	void connect_to(const Address& address, std::string label, std::uint64_t now);
	void client_datagram(
		const Address& from, const protocol::Header& header, Reader& reader, std::size_t size, std::uint64_t now);
	bool client_deliver(protocol::ChannelId channel, std::span<const std::byte> data, std::uint64_t now);
	void send_handshake(std::uint64_t now);
	void apply_roster(std::vector<protocol::RosterEntry> roster);
	// The link to the host timed out: the handshake again, with the token, for reconnect_window.
	void start_reconnect(std::uint64_t now);
	void reconnect_attempt(std::uint64_t now);

	// Both
	bool deliver_blob(Peer& peer, std::span<const std::byte> data);
	void pump_and_flush(Peer& peer, std::uint64_t now);
	void refresh_path(Peer& peer);
	void send_disconnect(const Peer& peer, protocol::DisconnectReason reason);
	void emit(Event&& event);
	void check_overflow(std::uint64_t now);
	void end(EndReason reason, std::string detail, std::uint64_t now);
	void set_status(Status status, std::uint64_t now);
	void publish_clock();
	void publish_if_dirty();
	[[nodiscard]] std::shared_ptr<const SessionView> build_view() const;
	[[nodiscard]] std::string local_name() const;

	Identity m_identity;
	Options m_options;
	Environment m_env;
	Forward m_forward;

	Role m_role = Role::none;
	Status m_status = Status::idle;
	TransportKind m_kind = TransportKind::none;
	std::uint64_t m_status_since = 0;
	std::uint64_t m_wake = 0; // the `now` of the current receive()
	EndReason m_end_reason = EndReason::none;
	std::string m_end_detail;
	std::string m_name;
	std::unique_ptr<Transport> m_transport;
	std::vector<Lingering> m_lingering;
	bool m_dirty = false;
	bool m_ending = false; // end() is running: events it causes must not end the session again
	bool m_overflow = false; // the event queue refused an event; the session ends after the current step
	std::shared_ptr<const SessionView> m_view;

	// Steam
	SteamState m_steam;
	std::uint64_t m_lobby = 0; // the lobby this session is in
	SteamLobby::State m_lobby_state = SteamLobby::State::none;
	std::uint64_t m_lobby_generation = 0;
	std::vector<std::uint64_t> m_lobby_members;
	std::vector<std::uint64_t> m_kept_answered; // the kept places' accounts last told to answer_kept
	std::uint64_t m_waiting_lobby = 0; // a join waiting for Steam to become ready
	std::string m_join_from; // the friend whose invite started the current Steam join

	// Host
	std::uint16_t m_port = 0;
	std::uint64_t m_secret[2]{};
	std::uint64_t m_session_id = 0;
	std::uint64_t m_host_start = 0;
	std::vector<Peer> m_clients;
	std::uint64_t m_next_roster_stats = 0;
	PublicIp m_public_ip;
	std::uint64_t m_public_ip_generation = 0;
	std::uint64_t m_public_ip_deadline = 0;
	std::vector<JoinRequest> m_requests;
	std::vector<Declined> m_declined;
	std::vector<Forget> m_forget;
	std::vector<Kept> m_kept;
	std::uint32_t m_next_request = 1;

	// Client
	Address m_host_address;
	std::string m_host_label; // what the view shows for the host: its address, or its Steam name
	Phase m_phase = Phase::requesting;
	std::uint64_t m_client_nonce = 0;
	std::uint64_t m_cookie = 0;
	std::uint64_t m_handshake_started = 0;
	std::uint64_t m_last_handshake = 0;
	std::uint64_t m_last_from_host = 0; // while awaiting approval
	std::optional<Peer> m_host;
	PlayerId m_local_id = 0;
	std::uint64_t m_rejoin_token = 0; // the host's for this player, 0 until accepted
	std::uint64_t m_reconnect_started = 0;
	std::uint64_t m_reconnect_until = 0;
	std::uint32_t m_reconnect_attempt = 0;
	ClockSync m_clock;
	std::uint64_t m_next_ping = 0;
	std::uint64_t m_next_path = 0;
	std::vector<protocol::RosterEntry> m_roster;
	bool m_roster_current = false; // the host's roster came since the connect or the return
	std::map<PlayerId, protocol::RosterStatsEntry> m_roster_stats;

	// Blobs in flight, both directions
	std::vector<BlobView> m_blobs;
};

} // namespace e33::net
