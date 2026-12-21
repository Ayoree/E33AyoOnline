// Steam without Steam: the transport and the dispatch against FakeSteam, the session's Steam flows over the memory
// network.

#include "net_harness.hpp"

#include "steam_dispatch.hpp"
#include "steam_transport.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <string_view>
#include <thread>

using namespace e33::net;
using namespace e33::net::tests;

namespace
{

// An in-memory Steam: one user, lobbies, a message queue, call results the test completes.
class FakeSteam final : public steam::SteamApi
{
public:
	struct Incoming
	{
		std::uint64_t from;
		std::vector<std::byte> data;
		std::int64_t received_us;
	};
	struct Call
	{
		int callback_id = 0;
		std::vector<std::byte> result{};
		bool done = false;
		bool failed = false;
	};

	bool is_ready = true;
	const steam::CallbackObject::Handler* handler = nullptr;
	int starts = 0;
	std::vector<std::pair<std::uint64_t, std::vector<std::byte>>> sent;
	bool send_ok = true;
	std::deque<Incoming> incoming;
	std::int64_t timestamp = 0;
	std::vector<std::uint64_t> accepted;
	std::vector<std::uint64_t> closed;
	std::map<std::uint64_t, Path> paths;
	std::map<std::uint64_t, Call> calls;
	std::uint64_t next_call = 100;
	std::vector<int> created_with;
	std::vector<std::uint64_t> joined;
	std::vector<std::uint64_t> left;
	std::map<std::uint64_t, std::map<std::string, std::string>> lobby_values;
	std::map<std::uint64_t, bool> joinable;
	std::map<std::uint64_t, std::uint64_t> owners;
	std::map<std::uint64_t, std::vector<std::uint64_t>> members;
	std::vector<std::uint64_t> invite_dialogs;
	bool overlay = true;
	std::map<std::uint64_t, std::string> names;
	std::vector<std::uint64_t> friends;
	std::map<std::string, std::string> presence; // the keys Steam shows
	std::vector<std::pair<std::string, std::string>> presence_calls;
	bool presence_ok = true;

	bool send(std::uint64_t to, std::span<const std::byte> data) override
	{
		sent.emplace_back(to, std::vector<std::byte>(data.begin(), data.end()));
		return send_ok;
	}
	void receive(FunctionRef<void(std::uint64_t, std::span<const std::byte>, std::int64_t)> sink) override
	{
		while (!incoming.empty())
		{
			const Incoming next = incoming.front();
			incoming.pop_front();
			sink(next.from, next.data, next.received_us);
		}
	}
	std::int64_t local_timestamp_us() override
	{
		return timestamp;
	}
	void accept_session(std::uint64_t from) override
	{
		accepted.push_back(from);
	}
	void close_session(std::uint64_t with) override
	{
		closed.push_back(with);
	}
	std::optional<Path> path(std::uint64_t peer) override
	{
		const auto it = paths.find(peer);
		return it == paths.end() ? std::nullopt : std::optional<Path>(it->second);
	}
	bool ready() override
	{
		return is_ready;
	}
	void start(const steam::CallbackObject::Handler* callbacks) override
	{
		handler = callbacks;
		++starts;
	}
	std::uint64_t create_lobby(int max_members) override
	{
		created_with.push_back(max_members);
		calls[next_call] = Call{ .callback_id = steam::lobby_created_id };
		return next_call++;
	}
	std::uint64_t join_lobby(std::uint64_t lobby) override
	{
		joined.push_back(lobby);
		calls[next_call] = Call{ .callback_id = steam::lobby_enter_id };
		return next_call++;
	}
	void leave_lobby(std::uint64_t lobby) override
	{
		left.push_back(lobby);
	}
	void set_lobby_data(std::uint64_t lobby, const char* key, const char* value) override
	{
		lobby_values[lobby][key] = value;
	}
	std::string lobby_data(std::uint64_t lobby, const char* key) override
	{
		return lobby_values[lobby][key];
	}
	void set_lobby_joinable(std::uint64_t lobby, bool value) override
	{
		joinable[lobby] = value;
	}
	std::uint64_t lobby_owner(std::uint64_t lobby) override
	{
		return owners[lobby];
	}
	std::vector<std::uint64_t> lobby_members(std::uint64_t lobby) override
	{
		return members[lobby];
	}
	void invite_dialog(std::uint64_t lobby) override
	{
		invite_dialogs.push_back(lobby);
	}
	bool set_rich_presence(const char* key, const char* value) override
	{
		presence_calls.emplace_back(key, value);
		if (!presence_ok)
		{
			return false;
		}
		if (*value == '\0')
		{
			presence.erase(key);
		}
		else
		{
			presence[key] = value;
		}
		return true;
	}
	bool overlay_enabled() override
	{
		return overlay;
	}
	std::string persona_name() override
	{
		return "Me";
	}
	std::string user_name(std::uint64_t user) override
	{
		return names[user];
	}
	bool is_friend(std::uint64_t user) override
	{
		return std::ranges::contains(friends, user);
	}
	std::optional<bool> call_result(std::uint64_t call, int callback_id, void* out, int size) override
	{
		const Call& c = calls.at(call);
		if (!c.done)
		{
			return std::nullopt;
		}
		if (c.callback_id != callback_id || static_cast<std::size_t>(size) != c.result.size())
		{
			return true;
		}
		std::memcpy(out, c.result.data(), c.result.size());
		return c.failed;
	}

	template<typename T> void complete(std::uint64_t call, const T& result, bool failed = false)
	{
		Call& c = calls.at(call);
		c.result.resize(sizeof(T));
		std::memcpy(c.result.data(), &result, sizeof(T));
		c.done = true;
		c.failed = failed;
	}
	template<typename T> void callback(int id, const T& data) const
	{
		(*handler)(id, &data);
	}
};

struct DispatchFixture
{
	FakeSteam* fake = nullptr; // owned by the dispatch once bound
	std::uint64_t clock = 1000 * seconds;
	std::vector<SteamEvent> events;
	SteamDispatch dispatch;

	explicit DispatchFixture(bool bind = true, bool ready = true)
		: dispatch(
			  [this, bind, ready]() -> std::expected<std::unique_ptr<steam::SteamApi>, std::string>
			  {
				  if (!bind)
				  {
					  return std::unexpected(std::string("steam_api64.dll is not loaded"));
				  }
				  auto made = std::make_unique<FakeSteam>();
				  made->is_ready = ready;
				  fake = made.get();
				  return made;
			  },
			  [this]
			  {
				  return clock;
			  })
	{
		dispatch.set_listener(
			[this](SteamEvent event)
			{
				events.push_back(std::move(event));
			});
	}

	template<typename T> [[nodiscard]] std::vector<T> all() const
	{
		std::vector<T> found;
		for (const SteamEvent& event : events)
		{
			if (const T* typed = std::get_if<T>(&event))
			{
				found.push_back(*typed);
			}
		}
		return found;
	}
};

steam::SessionRequest session_request(std::uint64_t from)
{
	steam::SessionRequest request{};
	request.remote.type = steam::identity_type_steam_id;
	request.remote.size = 8;
	request.remote.steam_id = from;
	return request;
}

constexpr std::uint64_t host_id = 76561197960000001;
constexpr std::uint64_t client_id = 76561197960000002;
constexpr std::uint64_t lobby = 109775240000000001;

NodeSpec steam_node(std::uint64_t id, std::string name, bool approval = false)
{
	return NodeSpec{ .name = std::move(name), .options = { .join_approval = approval }, .steam_id = id };
}

void steam_ready(World& world, Node& node)
{
	node.core->on_steam_state(SteamState{ SteamState::State::ready, {}, true }, world.local(node));
}

// The host on Steam with its lobby ready, its member list `members`.
void host_lobby(World& world, Node& host, std::vector<std::uint64_t> members)
{
	steam_ready(world, host);
	host.core->host_steam(world.local(host));
	REQUIRE(host.lobby_creates.size() == 1);
	host.core->on_lobby_created(host.lobby_creates.back().first, lobby, world.local(host));
	host.core->on_lobby_members(lobby, std::move(members));
}

// The client entering the host's lobby, as Steam would report it.
void enter_lobby(World& world, Node& client, bool ours = true)
{
	steam_ready(world, client);
	client.core->join_steam_lobby(lobby, world.local(client));
	REQUIRE(client.lobby_joins.size() == 1);
	client.core->on_lobby_entered(
		client.lobby_joins.back().first, LobbyEntered{ lobby, host_id, "Host", ours }, world.local(client));
}

} // namespace

TEST_CASE("Address has a Steam kind that sorts, hashes and prints apart from IPs", "[net][steam]")
{
	const Address steam = Address::steam(client_id);
	CHECK(steam.is_steam());
	CHECK_FALSE(steam.is_v4());
	CHECK(steam.to_string() == "steam:76561197960000002");
	CHECK(steam != Address::steam(host_id));
	CHECK(Address::v4(0, 0, 0, 0, 0) < steam);
	CHECK(steam.bytes() != Address::steam(host_id).bytes());
	CHECK(AddressHash{}(steam) != AddressHash{}(Address::steam(host_id)));
}

TEST_CASE("the Steam transport maps datagrams and arrival times onto Steam's calls", "[net][steam]")
{
	auto fake = std::make_shared<FakeSteam>();
	std::uint64_t clock = 50 * seconds;
	SteamTransport transport(fake,
		[&]
		{
			return clock;
		});

	const std::vector<std::byte> datagram(100, std::byte{ 7 });
	transport.send(Address::steam(host_id), datagram);
	REQUIRE(fake->sent.size() == 1);
	CHECK(fake->sent[0].first == host_id);
	CHECK(fake->sent[0].second == datagram);
	transport.send(Address::v4(1, 2, 3, 4, 5), datagram);
	CHECK(fake->sent.size() == 1);
	CHECK(transport.send_failures() == 1);

	// Steam's clock reads 5000 when ours reads 100000: a message stamped 4000 arrived at 99000.
	fake->timestamp = 5000;
	fake->incoming.push_back({ client_id, datagram, 4000 });
	fake->incoming.push_back({ client_id, std::vector<std::byte>(max_datagram + 1), 4500 }); // too large
	fake->incoming.push_back({ client_id, datagram, 9000 }); // stamped later than now: capped
	std::vector<std::pair<Address, std::uint64_t>> got;
	transport.receive(100000,
		[&](const Address& from, std::span<const std::byte> data, std::uint64_t arrival)
		{
			CHECK(data.size() == datagram.size());
			got.emplace_back(from, arrival);
		});
	REQUIRE(got.size() == 2);
	CHECK(got[0].first == Address::steam(client_id));
	CHECK(got[0].second == 99000);
	CHECK(got[1].second == 100000);

	CHECK(transport.next_deadline() == clock + 1 * ms);
	fake->paths[host_id] = Path{ true, 42 };
	REQUIRE(transport.path(Address::steam(host_id)));
	CHECK(transport.path(Address::steam(host_id))->relayed);
	CHECK_FALSE(transport.path(Address::steam(client_id)));
	transport.forget(Address::steam(host_id));
	CHECK(fake->closed == std::vector<std::uint64_t>{ host_id });
}

TEST_CASE("the gate passes Steam's calls until closed, then answers as with no one there", "[net][steam]")
{
	auto owned = std::make_unique<FakeSteam>();
	FakeSteam& fake = *owned;
	steam::GatedApi gate(std::move(owned));
	const std::vector<std::byte> datagram(10, std::byte{ 1 });
	fake.incoming.push_back({ client_id, datagram, 0 });
	fake.paths[host_id] = Path{ false, 5 };

	CHECK(gate.send(host_id, datagram));
	CHECK(gate.ready());
	CHECK(gate.path(host_id));
	const std::uint64_t call = gate.create_lobby(4);
	CHECK(call != 0);
	gate.close();

	CHECK_FALSE(gate.send(host_id, datagram));
	CHECK(fake.sent.size() == 1);
	int received = 0;
	gate.receive(
		[&](std::uint64_t, std::span<const std::byte>, std::int64_t)
		{
			++received;
		});
	CHECK(received == 0);
	CHECK(fake.incoming.size() == 1);
	CHECK_FALSE(gate.ready());
	CHECK_FALSE(gate.path(host_id));
	gate.close_session(host_id);
	CHECK(fake.closed.empty());
	CHECK(gate.create_lobby(4) == 0);
	CHECK(fake.created_with.size() == 1);
	gate.leave_lobby(lobby);
	CHECK(fake.left.empty());
	// A call still pending ends as failed
	steam::LobbyCreated result{};
	CHECK(gate.call_result(call, steam::lobby_created_id, &result, static_cast<int>(sizeof(result))) == true);
}

TEST_CASE("closing the gate waits for a call in flight; a call from within it no longer reaches Steam", "[net][steam]")
{
	auto owned = std::make_unique<FakeSteam>();
	FakeSteam& fake = *owned;
	steam::GatedApi gate(std::move(owned));
	const std::vector<std::byte> datagram(10, std::byte{ 1 });
	fake.incoming.push_back({ client_id, datagram, 0 });

	// The network thread inside Steam's receive, its sink answering the datagram
	std::atomic<bool> inside = false;
	std::atomic<bool> release = false;
	std::atomic<bool> answered = true;
	std::thread network(
		[&]
		{
			gate.receive(
				[&](std::uint64_t from, std::span<const std::byte> data, std::int64_t)
				{
					inside = true;
					while (!release)
					{
						std::this_thread::yield();
					}
					answered = gate.send(from, data);
				});
		});
	while (!inside)
	{
		std::this_thread::yield();
	}

	// The game's thread at SteamAPI_Shutdown
	std::atomic<bool> closed = false;
	std::thread game(
		[&]
		{
			gate.close();
			closed = true;
		});
	const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (gate.ready() && std::chrono::steady_clock::now() < give_up)
	{
		std::this_thread::yield();
	}
	CHECK_FALSE(gate.ready());
	CHECK_FALSE(closed);

	release = true;
	network.join();
	game.join();
	CHECK(closed);
	CHECK_FALSE(answered);
	CHECK(fake.sent.empty());
}

TEST_CASE("Steam is ready only once bound and logged on; a missing DLL makes it unavailable", "[net][steam]")
{
	{
		DispatchFixture f(false);
		f.dispatch.dispatch();
		REQUIRE(!f.all<steam_event::State>().empty());
		const SteamState last = f.all<steam_event::State>().back().state;
		CHECK(last.state == SteamState::State::unavailable);
		CHECK(last.reason == "steam_api64.dll is not loaded");
		CHECK_FALSE(f.dispatch.api());
	}
	{
		DispatchFixture f(true, false);
		CHECK(f.all<steam_event::State>().back().state.state == SteamState::State::waiting); // given at once
		f.dispatch.dispatch(); // binds, not logged on yet
		REQUIRE(f.fake != nullptr);
		CHECK(f.fake->starts == 0);
		CHECK_FALSE(f.dispatch.api());
		f.fake->is_ready = true;
		f.dispatch.dispatch();
		CHECK(f.fake->starts == 1);
		CHECK(f.dispatch.api());
		CHECK(f.dispatch.persona_name() == "Me");
		const SteamState last = f.all<steam_event::State>().back().state;
		CHECK(last.state == SteamState::State::ready);
		CHECK(last.overlay_enabled);

		f.fake->overlay = false;
		f.dispatch.dispatch();
		CHECK_FALSE(f.all<steam_event::State>().back().state.overlay_enabled);
		CHECK(f.dispatch.stats().calls == 3);
	}
}

TEST_CASE("a game that has not called Steam by the engine's first tick runs without it, until it does", "[net][steam]")
{
	{
		DispatchFixture f;
		f.dispatch.engine_started();
		SteamState last = f.all<steam_event::State>().back().state;
		CHECK(last.state == SteamState::State::unavailable);
		CHECK(last.reason == "the game has not started Steam");

		// The game starts Steam after all: waiting again, then ready
		f.dispatch.dispatch();
		REQUIRE(f.all<steam_event::State>().size() >= 4);
		CHECK(f.all<steam_event::State>().end()[-2].state.state == SteamState::State::waiting);
		last = f.all<steam_event::State>().back().state;
		CHECK(last.state == SteamState::State::ready);
		CHECK(f.dispatch.api());
	}
	{
		DispatchFixture f(true, false);
		f.dispatch.dispatch(); // called, not logged on yet: still starting
		f.dispatch.engine_started();
		CHECK(f.all<steam_event::State>().size() == 1);
		CHECK(f.all<steam_event::State>().back().state.state == SteamState::State::waiting);

		// Still not logged on after the engine's start: offline, said once, until it logs on
		f.dispatch.dispatch();
		f.dispatch.dispatch();
		REQUIRE(f.all<steam_event::State>().size() == 2);
		SteamState last = f.all<steam_event::State>().back().state;
		CHECK(last.state == SteamState::State::unavailable);
		CHECK(last.reason == "Steam is offline");
		CHECK_FALSE(f.dispatch.api());
		f.fake->is_ready = true;
		f.dispatch.dispatch();
		last = f.all<steam_event::State>().back().state;
		CHECK(last.state == SteamState::State::ready);
		CHECK(f.dispatch.api());
		CHECK(f.fake->starts == 1);
	}
	{
		DispatchFixture f;
		f.dispatch.disable("the game does not delay-load steam_api64.dll!SteamAPI_RunCallbacks");
		f.dispatch.engine_started();
		CHECK(f.all<steam_event::State>().back().state.reason
			  == "the game does not delay-load steam_api64.dll!SteamAPI_RunCallbacks");
	}
}

TEST_CASE("Steam's shutdown leaves it unavailable, and a transport made before no longer reaches it", "[net][steam]")
{
	DispatchFixture f;
	f.dispatch.dispatch();
	REQUIRE(f.dispatch.api());
	// The session's retired transport, still read after its session ended
	SteamTransport transport(f.dispatch.api(),
		[&]
		{
			return f.clock;
		});
	const std::vector<std::byte> datagram(10, std::byte{ 1 });
	transport.send(Address::steam(host_id), datagram);
	REQUIRE(f.fake->sent.size() == 1);

	f.dispatch.shut_down();
	const SteamState last = f.all<steam_event::State>().back().state;
	CHECK(last.state == SteamState::State::unavailable);
	CHECK(last.reason == "Steam has shut down");
	CHECK_FALSE(f.dispatch.api());

	transport.send(Address::steam(host_id), datagram);
	CHECK(f.fake->sent.size() == 1);
	CHECK(transport.send_failures() == 1);
	f.fake->incoming.push_back({ client_id, datagram, 0 });
	transport.receive(f.clock,
		[](const Address&, std::span<const std::byte>, std::uint64_t)
		{
			FAIL("a datagram after Steam's shutdown");
		});
	CHECK(f.fake->incoming.size() == 1);

	// Not bound again
	f.dispatch.leave_lobby(lobby);
	f.dispatch.dispatch();
	CHECK_FALSE(f.dispatch.api());
	CHECK(f.fake->starts == 1);
	CHECK(f.fake->left.empty());
}

TEST_CASE("the dispatch creates a friends-only lobby with our key and reports it", "[net][steam]")
{
	DispatchFixture f;
	f.dispatch.dispatch();
	f.dispatch.dispatch();
	f.dispatch.create_lobby(3, 4);
	f.dispatch.dispatch();
	REQUIRE(f.fake->created_with == std::vector<int>{ 4 });
	CHECK(f.all<steam_event::LobbyCreated>().empty());

	f.fake->members[lobby] = { host_id };
	f.fake->complete(100, steam::LobbyCreated{ steam::result_ok, lobby });
	f.dispatch.dispatch();
	const auto created = f.all<steam_event::LobbyCreated>();
	REQUIRE(created.size() == 1);
	CHECK(created[0].generation == 3);
	REQUIRE(created[0].lobby);
	CHECK(*created[0].lobby == lobby);
	CHECK(f.fake->lobby_values[lobby][steam::lobby_key] == std::to_string(protocol::version));
	CHECK(f.fake->joinable[lobby]);
	REQUIRE(f.all<steam_event::Members>().size() == 1);
	CHECK(f.all<steam_event::Members>()[0].members == std::vector<std::uint64_t>{ host_id });

	f.dispatch.create_lobby(4, 4);
	f.dispatch.dispatch();
	f.fake->complete(101, steam::LobbyCreated{ 2, 0 });
	f.dispatch.dispatch();
	REQUIRE(f.all<steam_event::LobbyCreated>().size() == 2);
	CHECK_FALSE(f.all<steam_event::LobbyCreated>()[1].lobby);
}

TEST_CASE("the dispatch accepts Steam sessions only from members of our lobby", "[net][steam]")
{
	DispatchFixture f;
	f.dispatch.dispatch();
	f.dispatch.dispatch();

	f.fake->callback(steam::session_request_id, session_request(client_id));
	CHECK(f.fake->accepted.empty()); // no lobby of ours

	f.dispatch.create_lobby(1, 4);
	f.dispatch.dispatch();
	f.fake->members[lobby] = { host_id };
	f.fake->complete(100, steam::LobbyCreated{ steam::result_ok, lobby });
	f.dispatch.dispatch();

	f.fake->callback(steam::session_request_id, session_request(client_id));
	CHECK(f.fake->accepted.empty()); // not a member yet: kept waiting
	f.fake->members[lobby] = { host_id, client_id };
	f.fake->callback(steam::lobby_chat_update_id, steam::LobbyChatUpdate{ lobby, client_id, client_id, 1 });
	CHECK(f.fake->accepted == std::vector<std::uint64_t>{ client_id });
	CHECK(f.all<steam_event::Members>().back().members.size() == 2);

	f.fake->callback(steam::session_request_id, session_request(client_id));
	CHECK(f.fake->accepted.size() == 2); // a member: at once

	// A stranger's request expires after 10 s, so a later membership does not accept it.
	constexpr std::uint64_t stranger = 76561197960000099;
	f.fake->callback(steam::session_request_id, session_request(stranger));
	f.clock += 11 * seconds;
	f.dispatch.dispatch();
	f.fake->members[lobby].push_back(stranger);
	f.fake->callback(steam::lobby_chat_update_id, steam::LobbyChatUpdate{ lobby, stranger, stranger, 1 });
	CHECK_FALSE(std::ranges::contains(f.fake->accepted, stranger));

	f.dispatch.leave_lobby(lobby);
	f.dispatch.dispatch();
	CHECK(f.fake->left == std::vector<std::uint64_t>{ lobby });
	f.fake->callback(steam::session_request_id, session_request(client_id));
	CHECK(f.fake->accepted.size() == 2);
}

TEST_CASE("the dispatch also accepts the sessions of a kept place's account, out of our lobby", "[net][steam]")
{
	DispatchFixture f;
	f.dispatch.dispatch();
	f.dispatch.dispatch();
	f.dispatch.create_lobby(1, 4);
	f.dispatch.dispatch();
	f.fake->members[lobby] = { host_id };
	f.fake->complete(100, steam::LobbyCreated{ steam::result_ok, lobby });
	f.dispatch.dispatch();

	// Steam dropped it from the lobby; its request waits until the host keeps its place
	f.fake->callback(steam::session_request_id, session_request(client_id));
	CHECK(f.fake->accepted.empty());
	f.dispatch.answer_kept({ client_id });
	CHECK(f.fake->accepted.empty()); // on the dispatch thread
	f.dispatch.dispatch();
	CHECK(f.fake->accepted == std::vector<std::uint64_t>{ client_id });

	f.fake->callback(steam::session_request_id, session_request(client_id));
	CHECK(f.fake->accepted.size() == 2); // at once

	f.dispatch.answer_kept({});
	f.dispatch.dispatch();
	f.fake->callback(steam::session_request_id, session_request(client_id));
	CHECK(f.fake->accepted.size() == 2);
}

TEST_CASE("the dispatch reports lobby entries, join requests and user lookups", "[net][steam]")
{
	DispatchFixture f;
	f.dispatch.dispatch();
	f.dispatch.dispatch();
	f.fake->names[host_id] = "Host";
	f.fake->owners[lobby] = host_id;
	f.fake->lobby_values[lobby][steam::lobby_key] = "2";

	f.dispatch.join_lobby(7, lobby);
	f.dispatch.dispatch();
	CHECK(f.fake->joined == std::vector<std::uint64_t>{ lobby });
	f.fake->complete(
		100, steam::LobbyEnter{ lobby, 0, false, static_cast<std::uint32_t>(steam::EnterResponse::success) });
	f.dispatch.dispatch();
	const auto entered = f.all<steam_event::LobbyEntered>();
	REQUIRE(entered.size() == 1);
	CHECK(entered[0].generation == 7);
	REQUIRE(entered[0].result);
	CHECK(entered[0].result->owner == host_id);
	CHECK(entered[0].result->owner_name == "Host");
	CHECK(entered[0].result->ours);

	f.dispatch.join_lobby(8, lobby + 1);
	f.dispatch.dispatch();
	f.fake->complete(
		101, steam::LobbyEnter{ lobby + 1, 0, false, static_cast<std::uint32_t>(steam::EnterResponse::full) });
	f.dispatch.dispatch();
	const auto entries = f.all<steam_event::LobbyEntered>();
	REQUIRE(entries.size() == 2);
	const auto& full = entries[1].result;
	REQUIRE_FALSE(full);
	CHECK(full.error().full);
	CHECK(full.error().detail == "the session is full");

	f.fake->names[client_id] = "Friend";
	f.fake->callback(steam::game_lobby_join_requested_id, steam::GameLobbyJoinRequested{ lobby, client_id });
	REQUIRE(f.all<steam_event::JoinRequested>().size() == 1);
	CHECK(f.all<steam_event::JoinRequested>()[0].lobby == lobby);
	CHECK(f.all<steam_event::JoinRequested>()[0].from == "Friend");

	f.fake->friends = { client_id };
	f.dispatch.look_up_user(client_id);
	f.dispatch.invite_friends(lobby);
	f.dispatch.dispatch();
	REQUIRE(f.all<steam_event::User>().size() == 1);
	CHECK(f.all<steam_event::User>()[0].name == "Friend");
	CHECK(f.all<steam_event::User>()[0].is_friend);
	CHECK(f.fake->invite_dialogs == std::vector<std::uint64_t>{ lobby });
}

TEST_CASE("a friend's Join Game through the rich presence's connect key is a join request", "[net][steam]")
{
	DispatchFixture f;
	f.dispatch.dispatch();
	f.dispatch.dispatch();
	f.fake->names[client_id] = "Friend";

	steam::GameRichPresenceJoinRequested request{ .friend_id = client_id, .connect = {} };
	const std::string connect = std::format("+connect_lobby {}", lobby);
	std::ranges::copy(connect, request.connect);
	f.fake->callback(steam::game_rich_presence_join_requested_id, request);
	REQUIRE(f.all<steam_event::JoinRequested>().size() == 1);
	CHECK(f.all<steam_event::JoinRequested>()[0].lobby == lobby);
	CHECK(f.all<steam_event::JoinRequested>()[0].from == "Friend");

	// Another game's connect string, and a torn one
	steam::GameRichPresenceJoinRequested foreign{ .friend_id = client_id, .connect = {} };
	std::ranges::copy(std::string_view("+connect 10.0.0.1:7777"), foreign.connect);
	f.fake->callback(steam::game_rich_presence_join_requested_id, foreign);
	steam::GameRichPresenceJoinRequested torn{ .friend_id = client_id, .connect = {} };
	std::ranges::fill(torn.connect, 'x');
	std::ranges::copy(std::string_view("+connect_lobby 12"), torn.connect);
	f.fake->callback(steam::game_rich_presence_join_requested_id, torn);
	CHECK(f.all<steam_event::JoinRequested>().size() == 1);
}

TEST_CASE("connect_lobby reads the lobby of a +connect_lobby", "[net][steam]")
{
	CHECK(steam::connect_lobby("+connect_lobby 109775240000000001") == lobby);
	CHECK(steam::connect_lobby(R"("C:\Game\SandFall.exe" +connect_lobby  109775240000000001 -dx12)") == lobby);
	CHECK_FALSE(steam::connect_lobby(R"("C:\Game\SandFall.exe" -dx12)"));
	CHECK(steam::connect_lobby("+connect_lobby") == 0);
	CHECK(steam::connect_lobby("+connect_lobby abc") == 0);
	CHECK(steam::connect_lobby("+connect_lobby 12x") == 0);
}

TEST_CASE("the Steam keys of a rich presence", "[net][steam]")
{
	using Keys = steam::RichPresenceKeys;
	CHECK(steam::rich_presence_keys({ .status = "Playing with friends", .group = {}, .group_size = 0, .lobby = 0 })
		  == Keys{ { "status", "Playing with friends" } });
	CHECK(steam::rich_presence_keys({ .status = "At the camp", .group = "9f3a", .group_size = 2, .lobby = 0 })
		  == Keys{ { "status", "At the camp" }, { "steam_player_group", "9f3a" }, { "steam_player_group_size", "2" } });
	CHECK(steam::rich_presence_keys({ .status = "Exploring", .group = "9f3a", .group_size = 3, .lobby = lobby })
		  == Keys{ { "connect", "+connect_lobby 109775240000000001" }, { "status", "Exploring" },
			  { "steam_player_group", "9f3a" }, { "steam_player_group_size", "3" } });
}

TEST_CASE(
	"the dispatch gives Steam only the rich presence keys that changed, and takes back only its own", "[net][steam]")
{
	DispatchFixture f;
	// Wanted before Steam is up: given once it is
	f.dispatch.set_rich_presence({ { "status", "Joining" }, { "steam_player_group", "9f3a" } });
	f.dispatch.dispatch(); // attaches
	f.fake->presence["steam_display"] = "#Menu"; // the game's own
	f.dispatch.dispatch();
	CHECK(f.fake->presence
		  == std::map<std::string, std::string>{
			  { "status", "Joining" }, { "steam_display", "#Menu" }, { "steam_player_group", "9f3a" } });
	CHECK(f.fake->presence_calls.size() == 2);

	// Nothing new: no call
	f.dispatch.dispatch();
	f.dispatch.set_rich_presence({ { "status", "Joining" }, { "steam_player_group", "9f3a" } });
	f.dispatch.dispatch();
	CHECK(f.fake->presence_calls.size() == 2);

	// One changed, one dropped, one new
	f.fake->presence_calls.clear();
	f.dispatch.set_rich_presence({ { "status", "At the camp" }, { "connect", "+connect_lobby 1" } });
	CHECK(f.fake->presence_calls.empty()); // on the dispatch thread
	f.dispatch.dispatch();
	CHECK(f.fake->presence_calls.size() == 3);
	CHECK(f.fake->presence
		  == std::map<std::string, std::string>{
			  { "connect", "+connect_lobby 1" }, { "status", "At the camp" }, { "steam_display", "#Menu" } });

	// Refused: taken as given, so it is not retried every dispatch
	f.fake->presence_ok = false;
	f.fake->presence_calls.clear();
	f.dispatch.set_rich_presence({ { "status", "Fighting" }, { "connect", "+connect_lobby 1" } });
	f.dispatch.dispatch();
	f.dispatch.dispatch();
	CHECK(f.fake->presence_calls.size() == 1);
	f.fake->presence_ok = true;

	// An empty set takes back the mod's keys alone
	f.dispatch.set_rich_presence({ { "status", "In a battle" } });
	f.dispatch.dispatch();
	f.dispatch.set_rich_presence({});
	f.dispatch.dispatch();
	CHECK(f.fake->presence == std::map<std::string, std::string>{ { "steam_display", "#Menu" } });
}

TEST_CASE("the game's own rich presence write is followed by the mod's keys at the next dispatch", "[net][steam]")
{
	using Keys = std::map<std::string, std::string>;
	DispatchFixture f;
	f.dispatch.dispatch();
	// What OSS Steam's SetPresence does: clear every key, write steam_display, then its cached copies of the others
	// (connect is never cached)
	const auto game_writes = [&](const Keys& cached)
	{
		f.fake->presence = cached;
		f.fake->presence["steam_display"] = "#";
	};

	f.dispatch.set_rich_presence({ { "status", "Joining" }, { "steam_player_group", "9f3a" } });
	f.dispatch.dispatch();
	f.dispatch.set_rich_presence(
		{ { "status", "At the camp" }, { "steam_player_group", "9f3a" }, { "connect", "+connect_lobby 1" } });
	f.dispatch.dispatch();
	game_writes({ { "status", "Joining" }, { "steam_player_group", "9f3a" }, { "Mode", "story" } });
	f.dispatch.dispatch();
	CHECK(f.fake->presence["status"] == "Joining"); // not put back before the game's write is told
	f.dispatch.rich_presence_overwritten();
	f.fake->presence_calls.clear();
	f.dispatch.dispatch();
	CHECK(f.fake->presence
		  == Keys{ { "Mode", "story" }, { "connect", "+connect_lobby 1" }, { "status", "At the camp" },
			  { "steam_display", "#" }, { "steam_player_group", "9f3a" } });
	CHECK(f.fake->presence_calls.size() == 3);
	f.dispatch.dispatch();
	CHECK(f.fake->presence_calls.size() == 3); // once

	// Taken back, then brought back by the game's cache: emptied again, the game's own keys left
	f.dispatch.set_rich_presence({});
	f.dispatch.dispatch();
	game_writes({ { "status", "At the camp" }, { "steam_player_group", "9f3a" }, { "Mode", "story" } });
	f.dispatch.rich_presence_overwritten();
	f.dispatch.dispatch();
	CHECK(f.fake->presence == Keys{ { "Mode", "story" }, { "steam_display", "#" } });
}

TEST_CASE("Steam's shutdown takes back the rich presence keys after the gate has closed", "[net][steam]")
{
	DispatchFixture f;
	f.dispatch.dispatch();
	f.dispatch.set_rich_presence({ { "status", "At the camp" }, { "steam_player_group", "9f3a" } });
	f.dispatch.dispatch();
	const std::shared_ptr<steam::SteamApi> kept = f.dispatch.api(); // keeps the fake past the shutdown
	f.fake->presence["steam_display"] = "#Menu";
	REQUIRE(f.fake->presence.size() == 3);

	f.dispatch.shut_down();
	CHECK(f.fake->presence == std::map<std::string, std::string>{ { "steam_display", "#Menu" } });
	CHECK_FALSE(kept->set_rich_presence("status", "late")); // the gate is closed
	CHECK_FALSE(f.fake->presence.contains("status"));

	f.dispatch.set_rich_presence({ { "status", "After" } });
	f.dispatch.dispatch();
	CHECK_FALSE(f.fake->presence.contains("status"));
}

TEST_CASE("hosting on Steam needs Steam ready, then a lobby, and ends if the lobby fails", "[net][steam]")
{
	World world;
	Node& host = world.add(steam_node(host_id, "Host"));
	host.core->host_steam(world.local(host));
	CHECK(host.status() == Status::ended);
	CHECK(host.view->end_reason == EndReason::steam_unavailable);

	steam_ready(world, host);
	host.core->host_steam(world.local(host));
	REQUIRE(host.status() == Status::hosting);
	CHECK(host.view->transport == TransportKind::steam);
	CHECK(host.view->steam_lobby.state == SteamLobby::State::pending);
	REQUIRE(host.lobby_creates.size() == 1);
	CHECK(host.lobby_creates[0].second == 3); // the session's default limit
	host.core->invite_friends();
	CHECK(host.invites.empty()); // no lobby yet

	host.core->on_lobby_created(host.lobby_creates[0].first, lobby, world.local(host));
	CHECK(host.view->steam_lobby.state == SteamLobby::State::ready);
	CHECK(host.view->steam_lobby.id == lobby);
	host.core->invite_friends();
	CHECK(host.invites == std::vector<std::uint64_t>{ lobby });

	host.core->leave(world.local(host));
	CHECK(host.lobby_leaves == std::vector<std::uint64_t>{ lobby });

	host.core->host_steam(world.local(host));
	host.core->on_lobby_created(
		host.lobby_creates.back().first, std::unexpected(std::string("Steam result 2")), world.local(host));
	CHECK(host.status() == Status::ended);
	CHECK(host.view->end_reason == EndReason::lobby_create_failed);
	CHECK(host.view->end_detail == "Steam result 2");

	// A late answer for a session that is over: that lobby is left at once.
	host.core->on_lobby_created(1, lobby + 5, world.local(host));
	CHECK(host.lobby_leaves.back() == lobby + 5);
}

TEST_CASE("a lobby member joins over Steam; the host sees its verified name and approves it", "[net][steam]")
{
	World world;
	Node& host = world.add(steam_node(host_id, "Host", true));
	Node& client = world.add(steam_node(client_id, "Claimed"));
	host_lobby(world, host, { host_id });
	enter_lobby(world, client);
	REQUIRE(client.status() == Status::connecting);
	CHECK(client.view->transport == TransportKind::steam);
	CHECK(client.view->address == "Host");

	// Not a member in the host's list yet: no answer, the client keeps trying.
	world.run(500 * ms);
	CHECK(client.status() == Status::connecting);
	CHECK(host.view->join_requests.empty());

	host.core->on_lobby_members(lobby, { host_id, client_id });
	REQUIRE(world.run_until(
		[&]
		{
			return host.view->join_requests.size() == 1;
		}));
	CHECK(host.user_lookups == std::vector<std::uint64_t>{ client_id });
	JoinRequestView request = host.view->join_requests.front();
	CHECK(request.steam);
	CHECK(request.name == "Claimed");
	CHECK(request.steam_name.empty());
	host.core->on_steam_user(client_id, "Verified", true);
	request = host.view->join_requests.front();
	CHECK(request.steam_name == "Verified");
	CHECK(request.on_friends_list);

	REQUIRE(host.core->accept(request.id, world.local(host)));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::connected && client.view->players.size() == 2;
		}));
	CHECK(host.view->players.size() == 2);

	client.core->leave(world.local(client));
	CHECK(client.lobby_leaves == std::vector<std::uint64_t>{ lobby });
	REQUIRE(world.run_until(
		[&]
		{
			return host.view->players.size() == 1;
		}));
}

TEST_CASE("a Steam user outside the lobby never gets an answer", "[net][steam]")
{
	World world;
	Node& host = world.add(steam_node(host_id, "Host"));
	Node& client = world.add(steam_node(client_id, "Client"));
	host_lobby(world, host, { host_id });
	enter_lobby(world, client);
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::ended;
		},
		11 * seconds));
	CHECK(client.view->end_reason == EndReason::unreachable);
	CHECK(host.view->players.size() == 1);
}

TEST_CASE("failed lobby entries end the join with the reason, and a foreign lobby is left", "[net][steam]")
{
	World world;
	Node& client = world.add(steam_node(client_id, "Client"));
	steam_ready(world, client);

	client.core->join_steam_lobby(lobby, world.local(client));
	REQUIRE(client.status() == Status::resolving);
	client.core->on_lobby_entered(client.lobby_joins.back().first,
		std::unexpected(LobbyJoinError{ true, "the session is full" }), world.local(client));
	CHECK(client.view->end_reason == EndReason::rejected_full);

	client.core->join_steam_lobby(lobby, world.local(client));
	client.core->on_lobby_entered(client.lobby_joins.back().first,
		std::unexpected(LobbyJoinError{ false, "the session no longer exists" }), world.local(client));
	CHECK(client.view->end_reason == EndReason::lobby_join_failed);
	CHECK(client.view->end_detail == "the session no longer exists");
	CHECK(client.lobby_leaves.empty());

	client.core->join_steam_lobby(lobby, world.local(client));
	client.core->on_lobby_entered(
		client.lobby_joins.back().first, LobbyEntered{ lobby, host_id, "Host", false }, world.local(client));
	CHECK(client.view->end_reason == EndReason::lobby_join_failed);
	CHECK(client.view->end_detail == "not a co-op session");
	CHECK(client.lobby_leaves == std::vector<std::uint64_t>{ lobby });

	// No answer from Steam at all.
	client.core->join_steam_lobby(lobby, world.local(client));
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::ended;
		},
		11 * seconds));
	CHECK(client.view->end_reason == EndReason::lobby_join_failed);
}

TEST_CASE("a Steam join waits for Steam, and join requests while in a session are ignored", "[net][steam]")
{
	World world;
	Node& client = world.add(steam_node(client_id, "Client"));
	client.core->join_steam_lobby(lobby, world.local(client)); // +connect_lobby before Steam is up
	CHECK(client.lobby_joins.empty());
	CHECK(client.status() == Status::idle);
	steam_ready(world, client);
	REQUIRE(client.lobby_joins.size() == 1);
	CHECK(client.lobby_joins[0].second == lobby);
	CHECK(client.status() == Status::resolving);

	client.core->on_steam_join_request(lobby + 1, "Another", world.local(client));
	CHECK(client.lobby_joins.size() == 1); // already joining one

	client.core->leave(world.local(client));
	client.core->on_steam_join_request(lobby + 1, "Another", world.local(client));
	REQUIRE(client.lobby_joins.size() == 2);
	CHECK(client.lobby_joins[1].second == lobby + 1);
	CHECK(client.view->address == "Another");
}

TEST_CASE("a Steam join waiting for Steam ends once the game turns out to run without it", "[net][steam]")
{
	World world;
	Node& client = world.add(steam_node(client_id, "Client"));
	client.core->join_steam_lobby(lobby, world.local(client));
	client.core->on_steam_state(
		SteamState{ SteamState::State::unavailable, "the game has not started Steam", false }, world.local(client));
	CHECK(client.lobby_joins.empty());
	CHECK(client.status() == Status::ended);
	CHECK(client.view->end_reason == EndReason::steam_unavailable);
	CHECK(client.view->end_detail == "the game has not started Steam");
}

TEST_CASE("Steam's route reaches the link stats", "[net][steam]")
{
	World world;
	Node& host = world.add(steam_node(host_id, "Host"));
	Node& client = world.add(steam_node(client_id, "Client"));
	host_lobby(world, host, { host_id, client_id });
	enter_lobby(world, client);
	REQUIRE(world.run_until(
		[&]
		{
			return client.status() == Status::connected;
		}));
	world.run(2 * seconds);
	// The memory network knows no route: the stats say unknown rather than guess.
	CHECK(host.view->players[1].link->path.load() == 0);
}
