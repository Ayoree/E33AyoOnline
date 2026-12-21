#pragma once

// Drives SessionCores over the memory network with a fake clock, each endpoint behind its own simulator.

#include "memory_transport.hpp"
#include "protocol.hpp"
#include "session_core.hpp"
#include "simulator.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace e33::net::tests
{

using protocol::ms;
using protocol::seconds;

// Hands datagrams over only every `period`, as a polled transport does, but with the time each one really arrived.
class LateDrain final : public Transport
{
public:
	LateDrain(std::unique_ptr<Transport> inner, std::uint64_t period) : m_inner(std::move(inner)), m_period(period)
	{}

	void send(const Address& to, std::span<const std::byte> data) override
	{
		m_inner->send(to, data);
	}

	void receive(std::uint64_t now, DatagramSink sink) override
	{
		m_inner->receive(now,
			[&](const Address& from, std::span<const std::byte> data, std::uint64_t arrival)
			{
				m_held.push_back(Held{ from, std::vector<std::byte>(data.begin(), data.end()), arrival });
			});
		if (now < m_next)
		{
			return;
		}
		m_next = now + m_period;
		std::vector<Held> due;
		due.swap(m_held);
		for (const Held& held : due)
		{
			sink(held.from, held.data, held.arrival);
		}
	}

	[[nodiscard]] std::optional<std::uint64_t> next_deadline() const override
	{
		return m_inner->next_deadline();
	}

	[[nodiscard]] std::uint16_t local_port() const noexcept override
	{
		return m_inner->local_port();
	}

private:
	struct Held
	{
		Address from;
		std::vector<std::byte> data;
		std::uint64_t arrival;
	};
	std::unique_ptr<Transport> m_inner;
	std::uint64_t m_period;
	std::uint64_t m_next = 0;
	std::vector<Held> m_held;
};

struct Node
{
	std::unique_ptr<SessionCore> core;
	std::vector<Event> events;
	std::size_t event_limit = static_cast<std::size_t>(-1);
	std::shared_ptr<const SessionView> view;
	std::shared_ptr<SimSettings> sim = std::make_shared<SimSettings>();
	std::int64_t skew = 0; // this node's clock minus the world's
	bool clock_valid = false;
	std::int64_t clock_offset = 0;
	std::vector<std::uint64_t> public_ip_requests;

	// Steam: what the core asked of Steam, for the test to answer
	std::uint64_t steam_id = 0;
	std::vector<std::pair<std::uint64_t, int>> lobby_creates; // generation, max members
	std::vector<std::pair<std::uint64_t, std::uint64_t>> lobby_joins; // generation, lobby
	std::vector<std::uint64_t> lobby_leaves;
	std::vector<std::uint64_t> invites;
	std::vector<std::uint64_t> user_lookups;
	std::vector<std::vector<std::uint64_t>> kept_answers; // each list of kept places' accounts told to the dispatch

	[[nodiscard]] Status status() const
	{
		return core->status();
	}
	void set_sim(const SimSettings& settings)
	{
		*sim = settings;
	}
	template<typename T> [[nodiscard]] std::size_t count() const
	{
		std::size_t n = 0;
		for (const Event& event : events)
		{
			n += std::holds_alternative<T>(event) ? 1 : 0;
		}
		return n;
	}
};

struct NodeSpec
{
	std::string mod_version = "0.1.0";
	std::string game_build = "build-1";
	std::string name = "player";
	Options options{};
	SimSettings sim{};
	std::int64_t skew = 0;
	bool public_ip = false;
	std::uint64_t steam_id = 0; // nonzero: the node has Steam, at this SteamID
	std::uint64_t drain_every = 0; // nonzero: the node's IP transport is a LateDrain with this period
};

class World
{
public:
	std::shared_ptr<MemoryNetwork> network = std::make_shared<MemoryNetwork>();
	std::uint64_t now = 100 * seconds;

	Node& add(NodeSpec spec = {})
	{
		auto node = std::make_unique<Node>();
		Node* const raw = node.get();
		raw->set_sim(spec.sim);
		raw->skew = spec.skew;
		raw->steam_id = spec.steam_id;
		const auto octet = static_cast<std::uint8_t>(m_nodes.size() + 1);

		const auto simulate = [this, raw, octet](std::unique_ptr<Transport> endpoint)
		{
			return std::make_unique<Simulator>(
				std::move(endpoint),
				[this, raw]
				{
					return local(*raw);
				},
				1234 + octet, raw->sim);
		};
		Environment env;
		env.open_transport = [this, octet, simulate, drain = spec.drain_every](
								 std::uint16_t port) -> std::expected<std::unique_ptr<Transport>, std::string>
		{
			const std::uint16_t bound = port != 0 ? port : m_next_ephemeral++;
			auto endpoint = network->open(Address::v4(10, 0, 0, octet, bound));
			if (!endpoint)
			{
				return std::unexpected(std::format("UDP port {} is already in use", bound));
			}
			if (drain != 0)
			{
				endpoint = std::make_unique<LateDrain>(std::move(endpoint), drain);
			}
			return simulate(std::move(endpoint));
		};
		if (spec.steam_id != 0)
		{
			env.open_steam_transport = [this, raw, simulate]() -> std::expected<std::unique_ptr<Transport>, std::string>
			{
				auto endpoint = network->open(Address::steam(raw->steam_id));
				if (!endpoint)
				{
					return std::unexpected(std::string("the Steam endpoint is taken"));
				}
				return simulate(std::move(endpoint));
			};
			env.create_lobby = [raw](std::uint64_t generation, int max_members)
			{
				raw->lobby_creates.emplace_back(generation, max_members);
			};
			env.join_lobby = [raw](std::uint64_t generation, std::uint64_t lobby)
			{
				raw->lobby_joins.emplace_back(generation, lobby);
			};
			env.leave_lobby = [raw](std::uint64_t lobby)
			{
				raw->lobby_leaves.push_back(lobby);
			};
			env.invite_friends = [raw](std::uint64_t lobby)
			{
				raw->invites.push_back(lobby);
			};
			env.look_up_user = [raw](std::uint64_t steam_id)
			{
				raw->user_lookups.push_back(steam_id);
			};
			env.answer_kept = [raw](std::vector<std::uint64_t> accounts)
			{
				raw->kept_answers.push_back(std::move(accounts));
			};
		}
		env.random = [this]
		{
			return m_random();
		};
		env.emit = [raw](Event&& event)
		{
			if (raw->events.size() >= raw->event_limit)
			{
				return false;
			}
			raw->events.push_back(std::move(event));
			return true;
		};
		env.publish = [raw](std::shared_ptr<const SessionView> view)
		{
			raw->view = std::move(view);
		};
		env.publish_clock = [raw](bool valid, std::int64_t offset)
		{
			raw->clock_valid = valid;
			raw->clock_offset = offset;
		};
		if (spec.public_ip)
		{
			env.start_public_ip_lookup = [raw](std::uint64_t generation)
			{
				raw->public_ip_requests.push_back(generation);
			};
		}
		Identity identity{ spec.mod_version, spec.game_build, [name = spec.name]
			{
				return name;
			} };
		raw->core = std::make_unique<SessionCore>(std::move(identity), spec.options, std::move(env));
		raw->view = raw->core->view();
		m_nodes.push_back(std::move(node));
		return *raw;
	}

	[[nodiscard]] std::uint64_t local(const Node& node) const
	{
		return static_cast<std::uint64_t>(static_cast<std::int64_t>(now) + node.skew);
	}

	[[nodiscard]] static Address address_of(std::size_t index, std::uint16_t port)
	{
		return Address::v4(10, 0, 0, static_cast<std::uint8_t>(index + 1), port);
	}

	void step(std::uint64_t dt = ms)
	{
		now += dt;
		for (const auto& node : m_nodes)
		{
			node->core->receive(local(*node));
			node->core->update(local(*node));
		}
	}

	void run(std::uint64_t duration, std::uint64_t dt = ms)
	{
		const std::uint64_t until = now + duration;
		while (now < until)
		{
			step(dt);
		}
	}

	template<typename Predicate> bool run_until(Predicate predicate, std::uint64_t limit = 20 * seconds)
	{
		const std::uint64_t until = now + limit;
		while (now < until)
		{
			if (predicate())
			{
				return true;
			}
			step();
		}
		return predicate();
	}

private:
	std::vector<std::unique_ptr<Node>> m_nodes;
	std::mt19937_64 m_random{ 42 };
	std::uint16_t m_next_ephemeral = 50000;
};

} // namespace e33::net::tests
