// The network thread around SessionCore, and the thread-safe Session on top of it.
#include "protocol.hpp"
#include "public_ip.hpp"
#include "session_core.hpp"
#include "steam_dispatch.hpp"
#include "steam_transport.hpp"
#include "udp_transport.hpp"

#include <e33/core/log.hpp>
#include <e33/net/player_name.hpp>
#include <e33/net/session.hpp>

#include <windows.h>

#include <bcrypt.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <format>
#include <limits>
#include <mutex>
#include <thread>
#include <variant>

namespace e33::net
{

namespace
{

using Command = std::function<void(SessionCore&, std::uint64_t now)>;

std::uint64_t secure_random()
{
	std::uint64_t value = 0;
	BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&value), sizeof(value), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
	return value;
}

std::size_t event_size(const Event& event)
{
	constexpr std::size_t overhead = 64;
	return overhead
		   + std::visit(
			   [](const auto& e) -> std::size_t
			   {
				   if constexpr (requires { e.data.size(); })
				   {
					   return e.data.size();
				   }
				   else
				   {
					   return 0;
				   }
			   },
			   event);
}

// The command queue, shared with the threads that post into it (the public IP lookup may finish after the
// Session is gone; then its result is simply never run).
struct Inbox
{
	std::mutex lock;
	std::vector<Command> commands;
	HANDLE event = nullptr; // auto-reset

	void post(Command command)
	{
		{
			const std::scoped_lock guard(lock);
			commands.push_back(std::move(command));
		}
		SetEvent(event);
	}
};

void on_steam_event(SessionCore& core, SteamEvent&& event, std::uint64_t now)
{
	std::visit(
		[&](auto&& e)
		{
			using T = std::decay_t<decltype(e)>;
			if constexpr (std::is_same_v<T, steam_event::State>)
			{
				core.on_steam_state(std::move(e.state), now);
			}
			else if constexpr (std::is_same_v<T, steam_event::LobbyCreated>)
			{
				core.on_lobby_created(e.generation, std::move(e.lobby), now);
			}
			else if constexpr (std::is_same_v<T, steam_event::LobbyEntered>)
			{
				core.on_lobby_entered(e.generation, std::move(e.result), now);
			}
			else if constexpr (std::is_same_v<T, steam_event::Members>)
			{
				core.on_lobby_members(e.lobby, std::move(e.members));
			}
			else if constexpr (std::is_same_v<T, steam_event::JoinRequested>)
			{
				core.on_steam_join_request(e.lobby, std::move(e.from), now);
			}
			else if constexpr (std::is_same_v<T, steam_event::User>)
			{
				core.on_steam_user(e.id, std::move(e.name), e.is_friend);
			}
		},
		std::move(event));
}

} // namespace

std::uint64_t steady_now_us() noexcept
{
	return static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
			.count());
}

struct Session::Impl
{
	Identity identity;
	Options options;
	std::shared_ptr<Inbox> inbox = std::make_shared<Inbox>();
	HANDLE timer = nullptr;
	HANDLE left = nullptr; // manual-reset: set when a leave_and_wait command has run
	std::atomic<bool> stopping = false;
	std::unique_ptr<Resolver> resolver;
	std::unique_ptr<SessionCore> core;
	std::thread thread;

	std::atomic<std::shared_ptr<const SessionView>> view;
	std::atomic<bool> clock_valid = false;
	std::atomic<std::int64_t> clock_offset = 0;

	std::mutex events_lock;
	std::deque<Event> events;
	std::size_t event_bytes = 0;

	std::atomic<std::uint64_t> pending_sends = 0; // bytes posted by send() and not yet queued by the core
	std::atomic<BlobId> next_blob = 1;
	std::atomic<std::uint64_t> wakes = 0;

	mutable std::mutex name_lock;
	std::string chosen_name; // the player's own; empty: the identity's (Steam's)

	~Impl()
	{
		for (HANDLE handle : { inbox->event, timer, left })
		{
			if (handle != nullptr)
			{
				CloseHandle(handle);
			}
		}
	}

	[[nodiscard]] std::string current_name() const
	{
		{
			const std::scoped_lock guard(name_lock);
			if (!chosen_name.empty())
			{
				return chosen_name;
			}
		}
		return identity.player_name ? identity.player_name() : std::string();
	}

	void run()
	{
		std::vector<void*> handles;
		while (!stopping.load(std::memory_order_acquire))
		{
			std::uint64_t now = steady_now_us();
			const std::uint64_t deadline = core->next_deadline(now);
			DWORD wait = INFINITE;
			if (deadline <= now)
			{
				wait = 0;
			}
			else if (deadline != std::numeric_limits<std::uint64_t>::max())
			{
				LARGE_INTEGER due{};
				due.QuadPart = -static_cast<LONGLONG>((deadline - now) * 10); // relative, in 100 ns
				SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
			}
			else
			{
				CancelWaitableTimer(timer);
			}

			handles.clear();
			handles.push_back(inbox->event);
			handles.push_back(timer);
			core->wait_handles(handles);
			WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, wait);
			wakes.fetch_add(1, std::memory_order_relaxed);

			now = steady_now_us();
			core->receive(now);
			std::vector<Command> commands;
			{
				const std::scoped_lock guard(inbox->lock);
				commands.swap(inbox->commands);
			}
			for (Command& command : commands)
			{
				command(*core, now);
			}
			core->update(now);
		}
	}

	Environment environment()
	{
		Environment env;
		env.open_transport = &open_udp;
		env.open_steam_transport = []() -> std::expected<std::unique_ptr<Transport>, std::string>
		{
			auto api = steam_dispatch().api();
			if (!api)
			{
				return std::unexpected(std::string("Steam is not ready"));
			}
			return std::make_unique<SteamTransport>(std::move(api), &steady_now_us);
		};
		env.create_lobby = [](std::uint64_t generation, int max_members)
		{
			steam_dispatch().create_lobby(generation, max_members);
		};
		env.join_lobby = [](std::uint64_t generation, std::uint64_t lobby)
		{
			steam_dispatch().join_lobby(generation, lobby);
		};
		env.leave_lobby = [](std::uint64_t lobby)
		{
			steam_dispatch().leave_lobby(lobby);
		};
		env.invite_friends = [](std::uint64_t lobby)
		{
			steam_dispatch().invite_friends(lobby);
		};
		env.look_up_user = [](std::uint64_t steam_id)
		{
			steam_dispatch().look_up_user(steam_id);
		};
		env.answer_kept = [](std::vector<std::uint64_t> accounts)
		{
			steam_dispatch().answer_kept(std::move(accounts));
		};
		env.random = &secure_random;
		env.resolver = resolver.get();
		env.emit = [this](Event&& event)
		{
			const std::size_t size = event_size(event);
			const std::scoped_lock guard(events_lock);
			if (event_bytes + size > protocol::receive_queue_limit)
			{
				return false;
			}
			event_bytes += size;
			events.push_back(std::move(event));
			return true;
		};
		env.publish = [this](std::shared_ptr<const SessionView> published)
		{
			view.store(std::move(published), std::memory_order_release);
		};
		env.publish_clock = [this](bool valid, std::int64_t offset)
		{
			clock_offset.store(offset, std::memory_order_relaxed);
			clock_valid.store(valid, std::memory_order_release);
		};
		if (!options.look_up_public_ip)
		{
			return env;
		}
		env.start_public_ip_lookup = [weak = std::weak_ptr<Inbox>(inbox)](std::uint64_t generation)
		{
			lookup_public_ip(
				[weak, generation](PublicIpResult address)
				{
					if (const auto target = weak.lock())
					{
						target->post(
							[generation, address = std::move(address)](SessionCore& core, std::uint64_t now)
							{
								core.on_public_ip(generation, address, now);
							});
					}
				});
		};
		return env;
	}
};

Session::Session(std::unique_ptr<Impl> impl) : m_impl(std::move(impl))
{}

std::expected<std::unique_ptr<Session>, std::string> Session::create(Identity identity, Options options)
{
	auto impl = std::make_unique<Impl>();
	impl->identity = identity;
	impl->options = options;
	impl->inbox->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	impl->timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
	impl->left = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (impl->inbox->event == nullptr || impl->timer == nullptr || impl->left == nullptr)
	{
		return std::unexpected(std::format("cannot create the network thread's events (error {})", GetLastError()));
	}
	impl->resolver = make_dns_resolver();
	Impl* const self = impl.get();
	identity.player_name = [self]
	{
		return self->current_name();
	};
	impl->core = std::make_unique<SessionCore>(std::move(identity), options, impl->environment());
	impl->view.store(impl->core->view());
	steam_dispatch().set_listener(
		[weak = std::weak_ptr<Inbox>(impl->inbox)](SteamEvent event)
		{
			if (const auto target = weak.lock())
			{
				target->post(
					[event = std::move(event)](SessionCore& core, std::uint64_t now) mutable
					{
						on_steam_event(core, std::move(event), now);
					});
			}
		});

	Impl* const raw = impl.get();
	try
	{
		raw->thread = std::thread(
			[raw]
			{
				SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
				SetThreadDescription(GetCurrentThread(), L"E33 network");
				raw->run();
			});
	}
	catch (const std::system_error& error)
	{
		return std::unexpected(std::format("cannot start the network thread: {}", error.what()));
	}
	return std::unique_ptr<Session>(new Session(std::move(impl)));
}

Session::~Session()
{
	steam_dispatch().set_listener(nullptr);
	m_impl->stopping.store(true, std::memory_order_release);
	SetEvent(m_impl->inbox->event);
	if (m_impl->thread.joinable())
	{
		m_impl->thread.join();
	}
}

void Session::host(std::uint16_t port)
{
	m_impl->inbox->post(
		[port](SessionCore& core, std::uint64_t now)
		{
			core.host(port, now);
		});
}

void Session::host_steam()
{
	m_impl->inbox->post(
		[](SessionCore& core, std::uint64_t now)
		{
			core.host_steam(now);
		});
}

void Session::join_steam_lobby(std::uint64_t lobby)
{
	m_impl->inbox->post(
		[lobby](SessionCore& core, std::uint64_t now)
		{
			core.join_steam_lobby(lobby, now);
		});
}

void Session::invite_friends()
{
	m_impl->inbox->post(
		[](SessionCore& core, std::uint64_t)
		{
			core.invite_friends();
		});
}

void Session::accept(std::uint32_t request)
{
	m_impl->inbox->post(
		[request](SessionCore& core, std::uint64_t now)
		{
			core.accept(request, now);
		});
}

void Session::decline(std::uint32_t request, EndReason reason)
{
	m_impl->inbox->post(
		[request, reason](SessionCore& core, std::uint64_t now)
		{
			core.decline(request, reason, now);
		});
}

void Session::remove(PlayerId player, EndReason reason)
{
	m_impl->inbox->post(
		[player, reason](SessionCore& core, std::uint64_t now)
		{
			core.remove(player, reason, now);
		});
}

void Session::join(std::string address)
{
	m_impl->inbox->post(
		[address = std::move(address)](SessionCore& core, std::uint64_t now)
		{
			core.join(address, now);
		});
}

void Session::leave()
{
	m_impl->inbox->post(
		[](SessionCore& core, std::uint64_t now)
		{
			core.leave(now);
		});
}

void Session::leave_and_wait(std::chrono::milliseconds timeout)
{
	ResetEvent(m_impl->left);
	m_impl->inbox->post(
		[left = m_impl->left](SessionCore& core, std::uint64_t now)
		{
			core.leave(now);
			SetEvent(left);
		});
	WaitForSingleObject(m_impl->left, static_cast<DWORD>(timeout.count()));
}

std::shared_ptr<const SessionView> Session::view() const
{
	return m_impl->view.load(std::memory_order_acquire);
}

std::string Session::player_name() const
{
	return clean_player_name(m_impl->current_name());
}

void Session::set_player_name(std::string_view name)
{
	std::string cleaned = clean_player_name(name);
	if (name.empty() || clean_player_name({}) == cleaned)
	{
		cleaned.clear(); // nothing usable: back to the Steam name
	}
	const std::scoped_lock guard(m_impl->name_lock);
	m_impl->chosen_name = std::move(cleaned);
}

std::string Session::chosen_player_name() const
{
	const std::scoped_lock guard(m_impl->name_lock);
	return m_impl->chosen_name;
}

std::string Session::default_player_name() const
{
	return clean_player_name(m_impl->identity.player_name ? m_impl->identity.player_name() : std::string());
}

int Session::max_players() const noexcept
{
	return m_impl->options.max_players;
}

static_assert(max_reliable_message == protocol::max_reliable_message);
static_assert(max_state_message == protocol::max_message_in_packet);

bool Session::send(PlayerId to, Channel channel, std::span<const std::byte> data)
{
	const auto current = view();
	if (current->status != Status::connected && current->status != Status::hosting)
	{
		return false;
	}
	const std::size_t limit
		= channel == Channel::reliable ? protocol::max_reliable_message : protocol::max_message_in_packet;
	if (data.size() > limit)
	{
		return false;
	}
	if (m_impl->pending_sends.load(std::memory_order_relaxed) + data.size() > protocol::send_queue_limit)
	{
		core::log::warn("net: the send queue is full, a message was not sent");
		return false;
	}
	m_impl->pending_sends.fetch_add(data.size(), std::memory_order_relaxed);
	m_impl->inbox->post(
		[impl = m_impl.get(), to, channel, bytes = std::vector<std::byte>(data.begin(), data.end())](
			SessionCore& core, std::uint64_t now)
		{
			if (!core.send(to, channel, bytes, now))
			{
				core::log::warn("net: a message was not sent (no session, or the send queue is full)");
			}
			impl->pending_sends.fetch_sub(bytes.size(), std::memory_order_relaxed);
		});
	return true;
}

void Session::set_forward(Forward forward)
{
	m_impl->inbox->post(
		[forward = std::move(forward)](SessionCore& core, std::uint64_t) mutable
		{
			core.set_forward(std::move(forward));
		});
}

BlobId Session::send_blob(PlayerId to, std::uint32_t tag, std::span<const std::byte> data)
{
	const auto current = view();
	if ((current->status != Status::connected && current->status != Status::hosting)
		|| data.size() > protocol::max_blob)
	{
		return 0;
	}
	const BlobId id = m_impl->next_blob.fetch_add(1, std::memory_order_relaxed);
	auto bytes = std::make_shared<const std::vector<std::byte>>(data.begin(), data.end());
	m_impl->inbox->post(
		[to, id, tag, bytes = std::move(bytes)](SessionCore& core, std::uint64_t now) mutable
		{
			core.send_blob(to, id, tag, std::move(bytes), now);
		});
	return id;
}

void Session::poll(FunctionRef<void(const Event&)> sink)
{
	std::deque<Event> taken;
	{
		const std::scoped_lock guard(m_impl->events_lock);
		taken.swap(m_impl->events);
		m_impl->event_bytes = 0;
	}
	for (const Event& event : taken)
	{
		sink(event);
	}
}

std::uint64_t Session::wakes() const noexcept
{
	return m_impl->wakes.load(std::memory_order_relaxed);
}

std::uint64_t Session::host_time_us() const noexcept
{
	if (!m_impl->clock_valid.load(std::memory_order_acquire))
	{
		return 0;
	}
	return static_cast<std::uint64_t>(
		static_cast<std::int64_t>(steady_now_us()) + m_impl->clock_offset.load(std::memory_order_relaxed));
}

} // namespace e33::net
