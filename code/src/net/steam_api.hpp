#pragma once

// The part of the Steamworks flat API the mod uses, declared by hand: the SDK headers may not be published. Networking
// layouts follow the BSD-licensed GameNetworkingSockets headers; the callback sizes are the ones the game's own OSS
// Steam callback objects report.

#include <e33/net/function_ref.hpp>
#include <e33/net/transport.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace e33::net::steam
{

inline constexpr int channel = 0x4533; // our ISteamNetworkingMessages channel
inline constexpr int send_unreliable_no_nagle = 1;
inline constexpr int send_auto_restart_broken_session = 32;
inline constexpr int lobby_type_friends_only = 1;
inline constexpr int result_ok = 1;
inline constexpr int friend_flag_immediate = 0x04;
inline constexpr int identity_type_steam_id = 16;
inline constexpr int connection_state_connected = 3;
inline constexpr int connection_flag_relayed = 16;
inline constexpr const char* lobby_key = "e33ayo"; // set on our lobbies: the protocol version

enum class EnterResponse : std::uint32_t
{
	success = 1,
	does_not_exist = 2,
	not_allowed = 3,
	full = 4,
	error = 5,
	banned = 6,
	limited = 7,
	clan_disabled = 8,
	community_ban = 9,
	member_blocked_you = 10,
	you_blocked_member = 11,
	rate_limit = 15,
};

// Callback ids: the interface's base plus the callback's number.
inline constexpr int game_lobby_join_requested_id = 333;
inline constexpr int game_rich_presence_join_requested_id = 337;
inline constexpr int lobby_enter_id = 504;
inline constexpr int lobby_chat_update_id = 506;
inline constexpr int lobby_created_id = 513;
inline constexpr int session_request_id = 1251;
inline constexpr int session_failed_id = 1252;

#pragma pack(push, 1)
struct Identity
{
	std::int32_t type = 0;
	std::int32_t size = 0;
	std::uint64_t steam_id = 0; // for type identity_type_steam_id
	std::byte rest[120]{};
};
#pragma pack(pop)
static_assert(sizeof(Identity) == 136);

struct GameLobbyJoinRequested
{
	std::uint64_t lobby;
	std::uint64_t friend_id;
};
static_assert(sizeof(GameLobbyJoinRequested) == 16);

// A friend's "Join Game" on a player whose rich presence has a `connect` key, with the game running.
struct GameRichPresenceJoinRequested
{
	std::uint64_t friend_id;
	char connect[256];
};
static_assert(sizeof(GameRichPresenceJoinRequested) == 264);

struct LobbyEnter
{
	std::uint64_t lobby;
	std::uint32_t chat_permissions;
	bool locked;
	std::uint32_t response; // EnterResponse
};
static_assert(sizeof(LobbyEnter) == 24 && offsetof(LobbyEnter, response) == 16);

struct LobbyChatUpdate
{
	std::uint64_t lobby;
	std::uint64_t user_changed;
	std::uint64_t making_change;
	std::uint32_t state_change;
};
static_assert(sizeof(LobbyChatUpdate) == 32);

struct LobbyCreated
{
	std::int32_t result;
	std::uint64_t lobby;
};
static_assert(sizeof(LobbyCreated) == 16 && offsetof(LobbyCreated, lobby) == 8);

struct SessionRequest
{
	Identity remote;
};
static_assert(sizeof(SessionRequest) == 136);

struct ConnectionInfo
{
	Identity remote;
	std::int64_t user_data;
	std::uint32_t listen_socket;
	std::byte address_remote[18];
	std::uint16_t pad;
	std::uint32_t pop_remote;
	std::uint32_t pop_relay;
	std::int32_t state;
	std::int32_t end_reason;
	char end_debug[128];
	char description[128];
	std::int32_t flags;
	std::uint32_t reserved[63];
};
static_assert(sizeof(ConnectionInfo) == 696 && offsetof(ConnectionInfo, state) == 176
			  && offsetof(ConnectionInfo, end_debug) == 184 && offsetof(ConnectionInfo, flags) == 440);

struct SessionFailed
{
	ConnectionInfo info;
};

struct RealTimeStatus
{
	std::int32_t state;
	std::int32_t ping;
	std::byte rest[112];
};
static_assert(sizeof(RealTimeStatus) == 120);

struct Message
{
	void* data;
	std::int32_t size;
	std::uint32_t connection;
	Identity peer;
	std::int64_t connection_user_data;
	std::int64_t time_received; // Steam's local microseconds (ISteamNetworkingUtils::GetLocalTimestamp)
	std::int64_t message_number;
	void (*free_data)(Message*);
	void (*release)(Message*);
	std::int32_t channel;
	std::int32_t flags;
	std::int64_t user_data;
	std::uint16_t lane;
	std::uint16_t pad;
};
static_assert(offsetof(Message, peer) == 16 && offsetof(Message, time_received) == 160 && sizeof(Message) == 216);

// What steam_api's dispatcher calls: the layout of CCallbackBase. The game's callback objects have Run(void*, bool,
// SteamAPICall_t) in slot 0, Run(void*) in slot 1 and GetCallbackSizeBytes in slot 2; distinct names keep that order
// without relying on how overloads are laid out.
class CallbackObject
{
public:
	using Handler = std::function<void(int id, const void* data)>;

	CallbackObject(int id, int size, const Handler* handler) noexcept : m_id(id), m_size(size), m_handler(handler)
	{}

	virtual void run_call_result(void* data, bool io_failure, std::uint64_t call);
	virtual void run(void* data);
	virtual int size_bytes();

	std::uint8_t m_flags = 0; // m_nCallbackFlags, at +8
	std::int32_t m_id = 0; // m_iCallback, at +12

private:
	int m_size = 0;
	const Handler* m_handler = nullptr;
};

// The calls the mod makes. The networking ones may come from any thread; the rest only from the dispatch thread
// (the thread of SteamAPI_RunCallbacks).
class SteamApi
{
public:
	SteamApi() = default;
	SteamApi(const SteamApi&) = delete;
	SteamApi& operator=(const SteamApi&) = delete;
	virtual ~SteamApi() = default;

	// Networking
	virtual bool send(std::uint64_t to, std::span<const std::byte> data) = 0;
	virtual void receive(
		FunctionRef<void(std::uint64_t from, std::span<const std::byte> data, std::int64_t received_us)> sink) = 0;
	[[nodiscard]] virtual std::int64_t local_timestamp_us() = 0;
	virtual void accept_session(std::uint64_t from) = 0;
	virtual void close_session(std::uint64_t with) = 0;
	[[nodiscard]] virtual std::optional<Path> path(std::uint64_t peer) = 0;

	// The dispatch thread
	// Every interface answers and the user is logged on.
	[[nodiscard]] virtual bool ready() = 0;
	// Registers the callbacks (forever), and asks for relay network access. `handler` outlives the API.
	virtual void start(const CallbackObject::Handler* handler) = 0;
	[[nodiscard]] virtual std::uint64_t create_lobby(int max_members) = 0;
	[[nodiscard]] virtual std::uint64_t join_lobby(std::uint64_t lobby) = 0;
	virtual void leave_lobby(std::uint64_t lobby) = 0;
	virtual void set_lobby_data(std::uint64_t lobby, const char* key, const char* value) = 0;
	[[nodiscard]] virtual std::string lobby_data(std::uint64_t lobby, const char* key) = 0;
	virtual void set_lobby_joinable(std::uint64_t lobby, bool joinable) = 0;
	[[nodiscard]] virtual std::uint64_t lobby_owner(std::uint64_t lobby) = 0;
	[[nodiscard]] virtual std::vector<std::uint64_t> lobby_members(std::uint64_t lobby) = 0;
	virtual void invite_dialog(std::uint64_t lobby) = 0;
	// An empty value deletes the key. False when Steam refuses it.
	virtual bool set_rich_presence(const char* key, const char* value) = 0;
	[[nodiscard]] virtual bool overlay_enabled() = 0;
	[[nodiscard]] virtual std::string persona_name() = 0;
	[[nodiscard]] virtual std::string user_name(std::uint64_t user) = 0;
	[[nodiscard]] virtual bool is_friend(std::uint64_t user) = 0;
	// nullopt while the call runs; then whether it failed. On success `out` holds the result.
	[[nodiscard]] virtual std::optional<bool> call_result(std::uint64_t call, int callback_id, void* out, int size) = 0;
};

// The API as the mod holds it once Steam is ready. After close(), every call does nothing and answers as Steam would
// with no one there: false, empty, 0, a call result failed. A call may come from within another one (a datagram sink
// that sends).
class GatedApi final : public SteamApi
{
public:
	explicit GatedApi(std::unique_ptr<SteamApi> inner) noexcept;

	// Returns once no call is in flight on any thread, so Steam may shut down; never from within a call.
	void close() noexcept;
	// The same, then `last` makes the final calls to Steam, on this thread.
	void close(FunctionRef<void(SteamApi&)> last) noexcept;

	bool send(std::uint64_t to, std::span<const std::byte> data) override;
	void receive(
		FunctionRef<void(std::uint64_t from, std::span<const std::byte> data, std::int64_t received_us)> sink) override;
	[[nodiscard]] std::int64_t local_timestamp_us() override;
	void accept_session(std::uint64_t from) override;
	void close_session(std::uint64_t with) override;
	[[nodiscard]] std::optional<Path> path(std::uint64_t peer) override;
	[[nodiscard]] bool ready() override;
	void start(const CallbackObject::Handler* handler) override;
	[[nodiscard]] std::uint64_t create_lobby(int max_members) override;
	[[nodiscard]] std::uint64_t join_lobby(std::uint64_t lobby) override;
	void leave_lobby(std::uint64_t lobby) override;
	void set_lobby_data(std::uint64_t lobby, const char* key, const char* value) override;
	[[nodiscard]] std::string lobby_data(std::uint64_t lobby, const char* key) override;
	void set_lobby_joinable(std::uint64_t lobby, bool joinable) override;
	[[nodiscard]] std::uint64_t lobby_owner(std::uint64_t lobby) override;
	[[nodiscard]] std::vector<std::uint64_t> lobby_members(std::uint64_t lobby) override;
	void invite_dialog(std::uint64_t lobby) override;
	bool set_rich_presence(const char* key, const char* value) override;
	[[nodiscard]] bool overlay_enabled() override;
	[[nodiscard]] std::string persona_name() override;
	[[nodiscard]] std::string user_name(std::uint64_t user) override;
	[[nodiscard]] bool is_friend(std::uint64_t user) override;
	[[nodiscard]] std::optional<bool> call_result(std::uint64_t call, int callback_id, void* out, int size) override;

private:
	class Pass;

	std::unique_ptr<SteamApi> m_inner;
	std::atomic<bool> m_closed = false;
	std::atomic<std::uint32_t> m_in_flight = 0;
};

// The API of the loaded steam_api64.dll; the reason when it is not loaded or an export is missing.
[[nodiscard]] std::expected<std::unique_ptr<SteamApi>, std::string> bind_api();

} // namespace e33::net::steam
