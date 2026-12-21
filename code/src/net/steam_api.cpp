#include "steam_api.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <format>

namespace e33::net::steam
{

void CallbackObject::run_call_result(void* data, bool io_failure, std::uint64_t call)
{
	static_cast<void>(io_failure);
	static_cast<void>(call);
	run(data);
}

void CallbackObject::run(void* data)
{
	if (m_handler != nullptr && *m_handler)
	{
		(*m_handler)(m_id, data);
	}
}

int CallbackObject::size_bytes()
{
	return m_size;
}

// A call's way through the gate: open unless the gate has closed; close() waits until every pass has ended.
class GatedApi::Pass
{
public:
	explicit Pass(GatedApi& gate) noexcept : m_gate(gate)
	{
		// Counted before the check: close() either sees this pass or this pass sees the gate closed
		m_gate.m_in_flight.fetch_add(1);
		m_open = !m_gate.m_closed.load();
	}
	Pass(const Pass&) = delete;
	Pass& operator=(const Pass&) = delete;
	~Pass()
	{
		if (m_gate.m_in_flight.fetch_sub(1) == 1 && m_gate.m_closed.load())
		{
			m_gate.m_in_flight.notify_all();
		}
	}

	explicit operator bool() const noexcept
	{
		return m_open;
	}

private:
	GatedApi& m_gate;
	bool m_open = false;
};

GatedApi::GatedApi(std::unique_ptr<SteamApi> inner) noexcept : m_inner(std::move(inner))
{}

void GatedApi::close() noexcept
{
	m_closed.store(true);
	for (std::uint32_t open = m_in_flight.load(); open != 0; open = m_in_flight.load())
	{
		m_in_flight.wait(open);
	}
}

void GatedApi::close(FunctionRef<void(SteamApi&)> last) noexcept
{
	close();
	last(*m_inner);
}

bool GatedApi::send(std::uint64_t to, std::span<const std::byte> data)
{
	const Pass pass(*this);
	return pass && m_inner->send(to, data);
}

void GatedApi::receive(FunctionRef<void(std::uint64_t, std::span<const std::byte>, std::int64_t)> sink)
{
	if (const Pass pass(*this); pass)
	{
		m_inner->receive(sink);
	}
}

std::int64_t GatedApi::local_timestamp_us()
{
	const Pass pass(*this);
	return pass ? m_inner->local_timestamp_us() : 0;
}

void GatedApi::accept_session(std::uint64_t from)
{
	if (const Pass pass(*this); pass)
	{
		m_inner->accept_session(from);
	}
}

void GatedApi::close_session(std::uint64_t with)
{
	if (const Pass pass(*this); pass)
	{
		m_inner->close_session(with);
	}
}

std::optional<Path> GatedApi::path(std::uint64_t peer)
{
	const Pass pass(*this);
	return pass ? m_inner->path(peer) : std::nullopt;
}

bool GatedApi::ready()
{
	const Pass pass(*this);
	return pass && m_inner->ready();
}

void GatedApi::start(const CallbackObject::Handler* handler)
{
	if (const Pass pass(*this); pass)
	{
		m_inner->start(handler);
	}
}

std::uint64_t GatedApi::create_lobby(int max_members)
{
	const Pass pass(*this);
	return pass ? m_inner->create_lobby(max_members) : 0;
}

std::uint64_t GatedApi::join_lobby(std::uint64_t lobby)
{
	const Pass pass(*this);
	return pass ? m_inner->join_lobby(lobby) : 0;
}

void GatedApi::leave_lobby(std::uint64_t lobby)
{
	if (const Pass pass(*this); pass)
	{
		m_inner->leave_lobby(lobby);
	}
}

void GatedApi::set_lobby_data(std::uint64_t lobby, const char* key, const char* value)
{
	if (const Pass pass(*this); pass)
	{
		m_inner->set_lobby_data(lobby, key, value);
	}
}

std::string GatedApi::lobby_data(std::uint64_t lobby, const char* key)
{
	const Pass pass(*this);
	return pass ? m_inner->lobby_data(lobby, key) : std::string();
}

void GatedApi::set_lobby_joinable(std::uint64_t lobby, bool joinable)
{
	if (const Pass pass(*this); pass)
	{
		m_inner->set_lobby_joinable(lobby, joinable);
	}
}

std::uint64_t GatedApi::lobby_owner(std::uint64_t lobby)
{
	const Pass pass(*this);
	return pass ? m_inner->lobby_owner(lobby) : 0;
}

std::vector<std::uint64_t> GatedApi::lobby_members(std::uint64_t lobby)
{
	const Pass pass(*this);
	return pass ? m_inner->lobby_members(lobby) : std::vector<std::uint64_t>();
}

void GatedApi::invite_dialog(std::uint64_t lobby)
{
	if (const Pass pass(*this); pass)
	{
		m_inner->invite_dialog(lobby);
	}
}

bool GatedApi::set_rich_presence(const char* key, const char* value)
{
	const Pass pass(*this);
	return pass && m_inner->set_rich_presence(key, value);
}

bool GatedApi::overlay_enabled()
{
	const Pass pass(*this);
	return pass && m_inner->overlay_enabled();
}

std::string GatedApi::persona_name()
{
	const Pass pass(*this);
	return pass ? m_inner->persona_name() : std::string();
}

std::string GatedApi::user_name(std::uint64_t user)
{
	const Pass pass(*this);
	return pass ? m_inner->user_name(user) : std::string();
}

bool GatedApi::is_friend(std::uint64_t user)
{
	const Pass pass(*this);
	return pass && m_inner->is_friend(user);
}

std::optional<bool> GatedApi::call_result(std::uint64_t call, int callback_id, void* out, int size)
{
	const Pass pass(*this);
	return pass ? m_inner->call_result(call, callback_id, out, size) : std::optional<bool>(true);
}

namespace
{

// The flat API of Steamworks 1.57 (exports of the game's steam_api64.dll). `self` is the interface pointer from its
// accessor; references in the C++ API are pointers here.
struct Functions
{
	void* (*messages_accessor)() = nullptr; // SteamAPI_SteamNetworkingMessages_SteamAPI_v002
	void* (*utils_accessor)() = nullptr; // SteamAPI_SteamNetworkingUtils_SteamAPI_v004
	void* (*matchmaking_accessor)() = nullptr; // SteamAPI_SteamMatchmaking_v009
	void* (*friends_accessor)() = nullptr; // SteamAPI_SteamFriends_v017
	void* (*user_accessor)() = nullptr; // SteamAPI_SteamUser_v021
	void* (*steam_utils_accessor)() = nullptr; // SteamAPI_SteamUtils_v010

	int (*send_message_to_user)(void*, const Identity*, const void*, std::uint32_t, int, int) = nullptr;
	int (*receive_messages_on_channel)(void*, int, Message**, int) = nullptr;
	bool (*accept_session_with_user)(void*, const Identity*) = nullptr;
	bool (*close_session_with_user)(void*, const Identity*) = nullptr;
	int (*get_session_connection_info)(void*, const Identity*, ConnectionInfo*, RealTimeStatus*) = nullptr;
	void (*message_release)(Message*) = nullptr;
	void (*identity_set_steam_id)(Identity*, std::uint64_t) = nullptr;
	std::uint64_t (*identity_get_steam_id)(const Identity*) = nullptr;
	std::int64_t (*get_local_timestamp)(void*) = nullptr;
	void (*init_relay_network_access)(void*) = nullptr;

	std::uint64_t (*create_lobby)(void*, int, int) = nullptr;
	std::uint64_t (*join_lobby)(void*, std::uint64_t) = nullptr;
	void (*leave_lobby)(void*, std::uint64_t) = nullptr;
	bool (*set_lobby_data)(void*, std::uint64_t, const char*, const char*) = nullptr;
	const char* (*get_lobby_data)(void*, std::uint64_t, const char*) = nullptr;
	bool (*set_lobby_joinable)(void*, std::uint64_t, bool) = nullptr;
	std::uint64_t (*get_lobby_owner)(void*, std::uint64_t) = nullptr;
	int (*get_num_lobby_members)(void*, std::uint64_t) = nullptr;
	std::uint64_t (*get_lobby_member_by_index)(void*, std::uint64_t, int) = nullptr;

	void (*activate_invite_dialog)(void*, std::uint64_t) = nullptr;
	bool (*set_rich_presence)(void*, const char*, const char*) = nullptr;
	const char* (*get_persona_name)(void*) = nullptr;
	const char* (*get_friend_persona_name)(void*, std::uint64_t) = nullptr;
	bool (*has_friend)(void*, std::uint64_t, int) = nullptr;
	bool (*logged_on)(void*) = nullptr;
	bool (*overlay_enabled)(void*) = nullptr;
	bool (*is_call_completed)(void*, std::uint64_t, bool*) = nullptr;
	bool (*get_call_result)(void*, std::uint64_t, void*, int, int, bool*) = nullptr;

	void (*register_callback)(CallbackObject*, int) = nullptr;
};

template<typename T> bool bind_one(HMODULE module, const char* name, T& out, std::string& missing)
{
	out = reinterpret_cast<T>(GetProcAddress(module, name));
	if (out == nullptr && missing.empty())
	{
		missing = name;
	}
	return out != nullptr;
}

std::expected<Functions, std::string> bind_functions()
{
	const HMODULE module = GetModuleHandleW(L"steam_api64.dll");
	if (module == nullptr)
	{
		return std::unexpected(std::string("steam_api64.dll is not loaded"));
	}
	Functions f;
	std::string missing;
	bind_one(module, "SteamAPI_SteamNetworkingMessages_SteamAPI_v002", f.messages_accessor, missing);
	bind_one(module, "SteamAPI_SteamNetworkingUtils_SteamAPI_v004", f.utils_accessor, missing);
	bind_one(module, "SteamAPI_SteamMatchmaking_v009", f.matchmaking_accessor, missing);
	bind_one(module, "SteamAPI_SteamFriends_v017", f.friends_accessor, missing);
	bind_one(module, "SteamAPI_SteamUser_v021", f.user_accessor, missing);
	bind_one(module, "SteamAPI_SteamUtils_v010", f.steam_utils_accessor, missing);
	bind_one(module, "SteamAPI_ISteamNetworkingMessages_SendMessageToUser", f.send_message_to_user, missing);
	bind_one(
		module, "SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel", f.receive_messages_on_channel, missing);
	bind_one(module, "SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser", f.accept_session_with_user, missing);
	bind_one(module, "SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser", f.close_session_with_user, missing);
	bind_one(
		module, "SteamAPI_ISteamNetworkingMessages_GetSessionConnectionInfo", f.get_session_connection_info, missing);
	bind_one(module, "SteamAPI_SteamNetworkingMessage_t_Release", f.message_release, missing);
	bind_one(module, "SteamAPI_SteamNetworkingIdentity_SetSteamID", f.identity_set_steam_id, missing);
	bind_one(module, "SteamAPI_SteamNetworkingIdentity_GetSteamID", f.identity_get_steam_id, missing);
	bind_one(module, "SteamAPI_ISteamNetworkingUtils_GetLocalTimestamp", f.get_local_timestamp, missing);
	bind_one(module, "SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess", f.init_relay_network_access, missing);
	bind_one(module, "SteamAPI_ISteamMatchmaking_CreateLobby", f.create_lobby, missing);
	bind_one(module, "SteamAPI_ISteamMatchmaking_JoinLobby", f.join_lobby, missing);
	bind_one(module, "SteamAPI_ISteamMatchmaking_LeaveLobby", f.leave_lobby, missing);
	bind_one(module, "SteamAPI_ISteamMatchmaking_SetLobbyData", f.set_lobby_data, missing);
	bind_one(module, "SteamAPI_ISteamMatchmaking_GetLobbyData", f.get_lobby_data, missing);
	bind_one(module, "SteamAPI_ISteamMatchmaking_SetLobbyJoinable", f.set_lobby_joinable, missing);
	bind_one(module, "SteamAPI_ISteamMatchmaking_GetLobbyOwner", f.get_lobby_owner, missing);
	bind_one(module, "SteamAPI_ISteamMatchmaking_GetNumLobbyMembers", f.get_num_lobby_members, missing);
	bind_one(module, "SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex", f.get_lobby_member_by_index, missing);
	bind_one(module, "SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog", f.activate_invite_dialog, missing);
	bind_one(module, "SteamAPI_ISteamFriends_SetRichPresence", f.set_rich_presence, missing);
	bind_one(module, "SteamAPI_ISteamFriends_GetPersonaName", f.get_persona_name, missing);
	bind_one(module, "SteamAPI_ISteamFriends_GetFriendPersonaName", f.get_friend_persona_name, missing);
	bind_one(module, "SteamAPI_ISteamFriends_HasFriend", f.has_friend, missing);
	bind_one(module, "SteamAPI_ISteamUser_BLoggedOn", f.logged_on, missing);
	bind_one(module, "SteamAPI_ISteamUtils_IsOverlayEnabled", f.overlay_enabled, missing);
	bind_one(module, "SteamAPI_ISteamUtils_IsAPICallCompleted", f.is_call_completed, missing);
	bind_one(module, "SteamAPI_ISteamUtils_GetAPICallResult", f.get_call_result, missing);
	bind_one(module, "SteamAPI_RegisterCallback", f.register_callback, missing);
	if (!missing.empty())
	{
		return std::unexpected(std::format("steam_api64.dll has no {}", missing));
	}
	return f;
}

std::string text(const char* value)
{
	return value != nullptr ? std::string(value) : std::string();
}

class RealSteam final : public SteamApi
{
public:
	explicit RealSteam(const Functions& functions) : m_f(functions)
	{}

	bool send(std::uint64_t to, std::span<const std::byte> data) override
	{
		void* const messages = m_f.messages_accessor();
		if (messages == nullptr)
		{
			return false;
		}
		const Identity identity = make_identity(to);
		return m_f.send_message_to_user(messages, &identity, data.data(), static_cast<std::uint32_t>(data.size()),
				   send_unreliable_no_nagle | send_auto_restart_broken_session, channel)
			   == result_ok;
	}

	void receive(FunctionRef<void(std::uint64_t, std::span<const std::byte>, std::int64_t)> sink) override
	{
		void* const messages = m_f.messages_accessor();
		if (messages == nullptr)
		{
			return;
		}
		std::array<Message*, 64> batch{};
		while (true)
		{
			const int count
				= m_f.receive_messages_on_channel(messages, channel, batch.data(), static_cast<int>(batch.size()));
			for (int i = 0; i < count; ++i)
			{
				Message* const message = batch[static_cast<std::size_t>(i)];
				const std::uint64_t from = m_f.identity_get_steam_id(&message->peer);
				if (from != 0 && message->size >= 0)
				{
					sink(from,
						std::span(
							static_cast<const std::byte*>(message->data), static_cast<std::size_t>(message->size)),
						message->time_received);
				}
				m_f.message_release(message);
			}
			if (count < static_cast<int>(batch.size()))
			{
				return;
			}
		}
	}

	std::int64_t local_timestamp_us() override
	{
		void* const utils = m_f.utils_accessor();
		return utils != nullptr ? m_f.get_local_timestamp(utils) : 0;
	}

	void accept_session(std::uint64_t from) override
	{
		if (void* const messages = m_f.messages_accessor())
		{
			const Identity identity = make_identity(from);
			m_f.accept_session_with_user(messages, &identity);
		}
	}

	void close_session(std::uint64_t with) override
	{
		if (void* const messages = m_f.messages_accessor())
		{
			const Identity identity = make_identity(with);
			m_f.close_session_with_user(messages, &identity);
		}
	}

	std::optional<Path> path(std::uint64_t peer) override
	{
		void* const messages = m_f.messages_accessor();
		if (messages == nullptr)
		{
			return std::nullopt;
		}
		const Identity identity = make_identity(peer);
		ConnectionInfo info{};
		RealTimeStatus status{};
		if (m_f.get_session_connection_info(messages, &identity, &info, &status) != connection_state_connected)
		{
			return std::nullopt;
		}
		return Path{ (info.flags & connection_flag_relayed) != 0,
			static_cast<std::uint32_t>(std::max(0, status.ping)) };
	}

	bool ready() override
	{
		void* const user = m_f.user_accessor();
		return m_f.messages_accessor() != nullptr && m_f.utils_accessor() != nullptr
			   && m_f.matchmaking_accessor() != nullptr && m_f.friends_accessor() != nullptr
			   && m_f.steam_utils_accessor() != nullptr && user != nullptr && m_f.logged_on(user);
	}

	void start(const CallbackObject::Handler* handler) override
	{
		struct Wanted
		{
			int id;
			int size;
		};
		constexpr std::array<Wanted, 6> wanted{ {
			{ game_lobby_join_requested_id, static_cast<int>(sizeof(GameLobbyJoinRequested)) },
			{ game_rich_presence_join_requested_id, static_cast<int>(sizeof(GameRichPresenceJoinRequested)) },
			{ lobby_enter_id, static_cast<int>(sizeof(LobbyEnter)) },
			{ lobby_chat_update_id, static_cast<int>(sizeof(LobbyChatUpdate)) },
			{ session_request_id, static_cast<int>(sizeof(SessionRequest)) },
			{ session_failed_id, static_cast<int>(sizeof(SessionFailed)) },
		} };
		for (const Wanted& callback : wanted)
		{
			// Never unregistered: steam_api keeps a pointer for as long as the process runs.
			auto* const object = new CallbackObject(callback.id, callback.size, handler);
			m_f.register_callback(object, callback.id);
		}
		m_f.init_relay_network_access(m_f.utils_accessor());
	}

	std::uint64_t create_lobby(int max_members) override
	{
		return m_f.create_lobby(m_f.matchmaking_accessor(), lobby_type_friends_only, max_members);
	}

	std::uint64_t join_lobby(std::uint64_t lobby) override
	{
		return m_f.join_lobby(m_f.matchmaking_accessor(), lobby);
	}

	void leave_lobby(std::uint64_t lobby) override
	{
		m_f.leave_lobby(m_f.matchmaking_accessor(), lobby);
	}

	void set_lobby_data(std::uint64_t lobby, const char* key, const char* value) override
	{
		m_f.set_lobby_data(m_f.matchmaking_accessor(), lobby, key, value);
	}

	std::string lobby_data(std::uint64_t lobby, const char* key) override
	{
		return text(m_f.get_lobby_data(m_f.matchmaking_accessor(), lobby, key));
	}

	void set_lobby_joinable(std::uint64_t lobby, bool joinable) override
	{
		m_f.set_lobby_joinable(m_f.matchmaking_accessor(), lobby, joinable);
	}

	std::uint64_t lobby_owner(std::uint64_t lobby) override
	{
		return m_f.get_lobby_owner(m_f.matchmaking_accessor(), lobby);
	}

	std::vector<std::uint64_t> lobby_members(std::uint64_t lobby) override
	{
		void* const matchmaking = m_f.matchmaking_accessor();
		const int count = m_f.get_num_lobby_members(matchmaking, lobby);
		std::vector<std::uint64_t> members;
		for (int i = 0; i < count; ++i)
		{
			members.push_back(m_f.get_lobby_member_by_index(matchmaking, lobby, i));
		}
		return members;
	}

	void invite_dialog(std::uint64_t lobby) override
	{
		m_f.activate_invite_dialog(m_f.friends_accessor(), lobby);
	}

	bool set_rich_presence(const char* key, const char* value) override
	{
		return m_f.set_rich_presence(m_f.friends_accessor(), key, value);
	}

	bool overlay_enabled() override
	{
		return m_f.overlay_enabled(m_f.steam_utils_accessor());
	}

	std::string persona_name() override
	{
		return text(m_f.get_persona_name(m_f.friends_accessor()));
	}

	std::string user_name(std::uint64_t user) override
	{
		return text(m_f.get_friend_persona_name(m_f.friends_accessor(), user));
	}

	bool is_friend(std::uint64_t user) override
	{
		return m_f.has_friend(m_f.friends_accessor(), user, friend_flag_immediate);
	}

	std::optional<bool> call_result(std::uint64_t call, int callback_id, void* out, int size) override
	{
		void* const utils = m_f.steam_utils_accessor();
		bool failed = false;
		if (!m_f.is_call_completed(utils, call, &failed))
		{
			return std::nullopt;
		}
		bool result_failed = false;
		const bool got = m_f.get_call_result(utils, call, out, size, callback_id, &result_failed);
		return failed || result_failed || !got;
	}

private:
	[[nodiscard]] Identity make_identity(std::uint64_t steam_id) const
	{
		Identity identity;
		m_f.identity_set_steam_id(&identity, steam_id);
		return identity;
	}

	Functions m_f;
};

} // namespace

std::expected<std::unique_ptr<SteamApi>, std::string> bind_api()
{
	auto functions = bind_functions();
	if (!functions)
	{
		return std::unexpected(std::move(functions.error()));
	}
	return std::make_unique<RealSteam>(*functions);
}

} // namespace e33::net::steam
