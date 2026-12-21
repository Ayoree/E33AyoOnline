#pragma once

#include "authority.hpp"
#include "decisions.hpp"
#include "flow.hpp"
#include "net_id.hpp"
#include "subsystem.hpp"
#include "wire.hpp"

#include <e33/net/session.hpp>

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// The replication through the host: events in host order, requests to the host, state streams, ownership, decision
// points, and the cut at a snapshot. Game thread only.
namespace e33::game
{

// What the replicator sends through: the session.
class Outbox
{
public:
	Outbox() = default;
	Outbox(const Outbox&) = delete;
	Outbox& operator=(const Outbox&) = delete;
	virtual ~Outbox() = default;

	virtual bool send(net::PlayerId to, net::Channel channel, std::span<const std::byte> data) = 0;
};

inline constexpr std::uint8_t core_subsystem = 0;
inline constexpr std::size_t max_held_events = 4096;
inline constexpr std::size_t max_held_bytes = 8u << 20;

class Replicator final : public Replication
{
public:
	enum class Role : std::uint8_t
	{
		none,
		host,
		client,
	};
	// A client between its preparing and the host's game: the host's events wait or apply.
	enum class Mode : std::uint8_t
	{
		off,
		holding,
		live,
	};
	using Policy = std::function<bool(NetId id, net::PlayerId requester)>;

	struct SubsystemView
	{
		std::string name;
		std::uint64_t events_in = 0;
		std::uint64_t events_out = 0;
		std::uint64_t requests_in = 0;
		std::uint64_t requests_out = 0;
		std::uint64_t forwarded_in = 0;
		std::uint64_t dropped = 0;
		friend bool operator==(const SubsystemView&, const SubsystemView&) = default;
	};
	struct StreamView
	{
		NetId id;
		std::uint8_t stream = 0;
		bool own = false;
		std::size_t bytes = 0;
		std::uint64_t entries = 0; // sent, or received new
		std::uint64_t host_time_us = 0; // of the newest
		friend bool operator==(const StreamView&, const StreamView&) = default;
	};
	// Bytes handed to the session (a message to every client once) and received
	struct Bytes
	{
		std::uint64_t out = 0;
		std::uint64_t in = 0;
		friend bool operator==(const Bytes&, const Bytes&) = default;
	};
	struct Traffic
	{
		Bytes total; // since the replicator was made
		Bytes rate; // per second, over the last whole second
		friend bool operator==(const Traffic&, const Traffic&) = default;
	};
	// A subsystem's events and requests, or a stream's entries of every ID
	struct TrafficView
	{
		std::string subsystem; // the stream's owner for a stream
		std::optional<std::uint8_t> stream;
		Traffic traffic;
		friend bool operator==(const TrafficView&, const TrafficView&) = default;
	};
	// The state link to one player: the host's to each client, a client's to the host.
	struct LinkView
	{
		net::PlayerId player = 0;
		std::uint32_t sent = 0; // the last seq sent
		std::uint32_t received = 0; // the newest seq received
		std::size_t acknowledged = 0; // streams whose value the player has
		std::size_t left_out = 0; // in the last tick, for being unchanged and acknowledged
		std::uint64_t empty = 0; // messages with no entries, sent only to acknowledge
		friend bool operator==(const LinkView&, const LinkView&) = default;
	};
	struct View
	{
		Role role = Role::none;
		Mode mode = Mode::off;
		std::uint32_t seq = 0; // the host: its last event; a client: the last one it applied
		std::uint32_t cut = 0;
		std::size_t held = 0;
		std::uint64_t cut_dropped = 0;
		std::uint64_t overflows = 0;
		std::uint64_t malformed = 0;
		std::uint64_t refused = 0;
		std::size_t state_bytes = 0; // sent in the last tick
		std::vector<Owner> owners;
		std::vector<SubsystemView> subsystems;
		std::vector<StreamView> streams;
		std::vector<LinkView> links;
		std::vector<Decisions::PointView> points;
		// The subsystems' (core first), then the streams' that have an owner or bytes
		std::vector<TrafficView> traffic;
		Traffic state; // the state messages whole: entries, headers, acknowledgements
		friend bool operator==(const View&, const View&) = default;
	};

	explicit Replicator(Outbox& outbox);

	// Before any session: each subsystem once, and the streams each one owns.
	void add(Subsystem& subsystem);
	void add_stream(std::uint8_t stream, Subsystem& subsystem);
	// The host's forward (net::Session::set_forward), after every add: a client's request of a type its subsystem
	// declared forwarded, wrapped with its origin. It holds a copy of the declared types only, so it runs on the
	// network thread and outlives the replicator.
	[[nodiscard]] net::Forward forwarder() const;

	void start_host(std::uint64_t seed);
	void start_client(net::PlayerId local);
	void stop();
	[[nodiscard]] Role role() const noexcept
	{
		return m_role;
	}
	[[nodiscard]] net::PlayerId local() const noexcept
	{
		return m_local;
	}
	// The host, or a client applying the host's events.
	[[nodiscard]] bool live() const noexcept
	{
		return m_role == Role::host || (m_role == Role::client && m_mode == Mode::live);
	}
	// A client may send requests: the host's game is loaded here (its snapshot arrived), verdict or not.
	[[nodiscard]] bool can_request() const noexcept
	{
		return m_role == Role::client && (m_mode == Mode::live || (m_mode == Mode::holding && m_cut_known));
	}
	// A client preparing for or loading the host's game: the host's events since its snapshot wait.
	[[nodiscard]] bool holding() const noexcept
	{
		return m_role == Role::client && m_mode == Mode::holding;
	}

	// The host: a client left the session.
	void player_left(net::PlayerId player);
	// A replication message from the session (wire::is_replication).
	void message(net::PlayerId from, std::span<const std::byte> data);

	// The host: an event in host order, to everyone or one player, after the host applied the change itself.
	void emit(const Subsystem& from, std::uint8_t type, std::span<const std::byte> payload,
		net::PlayerId to = net::to_all, net::PlayerId origin = net::host_player);
	// A client: a request to the host.
	bool request(const Subsystem& from, std::uint8_t type, std::span<const std::byte> payload);

	[[nodiscard]] const Authority& authority() const noexcept
	{
		return m_authority;
	}
	// The host: who may take an ID or a kind of IDs; with no policy, a request is refused.
	void allow_ownership(NetId id, Policy policy);
	void allow_ownership(Kind kind, Policy policy);
	void grant(NetId id, net::PlayerId player);
	// A client asks the host for an ID.
	void ask_ownership(NetId id);

	[[nodiscard]] Decisions& decisions() noexcept
	{
		return m_decisions;
	}

	// Replication: called by the flows
	[[nodiscard]] SnapshotCut cut() override;
	[[nodiscard]] std::uint32_t events_through() const override
	{
		return m_seq;
	}
	void hold() override;
	void cut_received(const SnapshotCut& cut) override;
	void in_game() override;
	void out_of_game() override;

	// A stream a subsystem sends only while the client has a use for it (Subsystem::sends_to), started over on both
	// sides once the client drops it. The host: what `to`'s link sent of it is forgotten, so its value goes again when
	// it may. A client: the entry kept of another's, so the host's next is taken whatever its stamp.
	void forget_sent(NetId id, std::uint8_t stream, net::PlayerId to);
	void forget_received(NetId id, std::uint8_t stream);

	// Every tick: this player's streams out, the outcomes decided this tick out. `now_us` is this machine's steady
	// clock, which the traffic's seconds are cut by.
	void tick(std::uint64_t host_time_us, std::uint64_t now_us);
	// The held events overflowed and were dropped: the client needs a fresh snapshot. True once.
	[[nodiscard]] bool take_resync_request() noexcept;

	[[nodiscard]] View view() const;

private:
	friend class Decisions;

	enum class Core : std::uint8_t
	{
		grant = 1, // event: NetId, owner u8
		refused, // targeted event: NetId
		own, // request: NetId
		outcomes, // event or request: the outcomes of a tick
		reset, // event: point u32, epoch u16, seed u64
	};
	struct Counters
	{
		std::uint64_t events_in = 0;
		std::uint64_t events_out = 0;
		std::uint64_t requests_in = 0;
		std::uint64_t requests_out = 0;
		std::uint64_t forwarded_in = 0;
		std::uint64_t dropped = 0;
	};
	// What a client holds for the host's game, in arrival order
	using Held = std::variant<wire::Event, wire::Forwarded>;
	using Forwards = std::array<std::bitset<256>, 256>; // by subsystem, then type
	struct Entry
	{
		std::vector<std::byte> bytes;
		std::uint64_t host_time_us = 0;
		std::uint64_t entries = 0;
		bool own = false;
		// The value before the newest change, with the stamp of its last entry
		std::vector<std::byte> previous;
		std::uint64_t previous_time_us = 0;
		bool has_previous = false;
	};
	using StreamKey = std::pair<NetId, std::uint8_t>;
	// What one link last sent of a stream, and in which messages.
	struct Sent
	{
		std::vector<std::byte> bytes;
		std::vector<std::uint32_t> seqs; // newest last, at most 32
		bool acked = false;
		bool left_out = false; // skipped once acknowledged
	};
	struct Link
	{
		std::uint32_t next_seq = 1;
		std::uint32_t received = 0;
		std::uint32_t received_bits = 0;
		bool ack_due = false;
		std::size_t left_out = 0;
		std::uint64_t empty = 0;
		std::map<StreamKey, Sent> sent;
	};
	// Never reset, so a second's rate is their growth
	struct Counted
	{
		std::array<Bytes, 256> subsystems{};
		std::array<Bytes, 256> streams{};
		Bytes state;
	};

	void send_event(std::uint8_t subsystem, std::uint8_t type, std::span<const std::byte> payload, net::PlayerId to,
		net::PlayerId origin);
	bool send_request(std::uint8_t subsystem, std::uint8_t type, std::span<const std::byte> payload);
	void on_event(wire::Event event);
	void apply(const wire::Event& event);
	void on_forwarded(wire::Forwarded forwarded);
	void apply(const wire::Forwarded& forwarded);
	// Holds an event or a forwarded message for the host's game, or drops every held one when they overflow.
	void keep(Held held, std::size_t bytes);
	void count_held_bytes() noexcept;
	void on_request(net::PlayerId from, const wire::Request& request);
	void on_state(net::PlayerId from, const wire::State& state);
	void store(const StreamKey& key, std::span<const std::byte> bytes, std::uint64_t host_time_us, bool own);
	void send_state(net::PlayerId to, Link& link);
	void roll_traffic(std::uint64_t now_us);
	void core_event(const wire::Event& event);
	void core_request(net::PlayerId from, const wire::Request& request);
	void reset_subsystems();
	[[nodiscard]] Subsystem* subsystem(std::uint8_t id) const noexcept;
	[[nodiscard]] std::string_view subsystem_name(std::uint8_t id) const noexcept;
	[[nodiscard]] Counters& counters(std::uint8_t id) noexcept;

	Outbox& m_outbox;
	std::array<Subsystem*, 256> m_subsystems{};
	std::array<Subsystem*, 256> m_stream_owners{};
	std::array<Counters, 256> m_counters{};
	Forwards m_forwards{};
	Role m_role = Role::none;
	Mode m_mode = Mode::off;
	net::PlayerId m_local = net::host_player;
	std::uint32_t m_seq = 0;
	std::uint32_t m_cut = 0;
	std::vector<Held> m_held;
	std::size_t m_held_bytes = 0;
	bool m_cut_known = false; // the snapshot of the current hold arrived
	bool m_overflowed = false;
	bool m_resync_requested = false;
	std::uint64_t m_cut_dropped = 0;
	std::uint64_t m_overflows = 0;
	std::uint64_t m_malformed = 0;
	std::uint64_t m_refused = 0;
	std::size_t m_state_bytes = 0;
	Authority m_authority;
	std::map<NetId, Policy> m_id_policies;
	std::map<Kind, Policy> m_kind_policies;
	std::map<StreamKey, Entry> m_streams;
	std::map<StreamKey, std::uint64_t> m_stale; // received entries older than the kept one, in a row, for the log
	std::map<net::PlayerId, Link> m_links;
	Decisions m_decisions;
	std::uint64_t m_seed = 0;
	Counted m_traffic;
	Counted m_traffic_at_second; // at the current second's start
	Counted m_rates;
	std::optional<std::uint64_t> m_second_us; // the current second's start
};

[[nodiscard]] std::string_view to_string(Replicator::Role role) noexcept;
[[nodiscard]] std::string_view to_string(Replicator::Mode mode) noexcept;

} // namespace e33::game
