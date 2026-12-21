// Real Winsock sockets on loopback, and the public Session over them.

#include "public_ip.hpp"
#include "udp_transport.hpp"

#include <e33/net/session.hpp>

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace e33::net;
using namespace std::chrono_literals;

namespace
{

std::vector<std::vector<std::byte>> receive_for(Transport& transport, std::chrono::milliseconds limit)
{
	std::vector<std::vector<std::byte>> received;
	const auto until = std::chrono::steady_clock::now() + limit;
	while (received.empty() && std::chrono::steady_clock::now() < until)
	{
		WaitForSingleObject(transport.wait_handle(), 50);
		transport.receive(0,
			[&](const Address&, std::span<const std::byte> data, std::uint64_t)
			{
				received.emplace_back(data.begin(), data.end());
			});
	}
	return received;
}

template<typename Predicate> bool wait_for(Predicate predicate, std::chrono::milliseconds limit = 5s)
{
	const auto until = std::chrono::steady_clock::now() + limit;
	while (!predicate())
	{
		if (std::chrono::steady_clock::now() >= until)
		{
			return false;
		}
		std::this_thread::sleep_for(5ms);
	}
	return true;
}

Identity identity(std::string name)
{
	return Identity{ "0.1.0", "build-1", [name]
		{
			return name;
		} };
}

Options test_options()
{
	Options options;
	options.look_up_public_ip = false;
	return options;
}

} // namespace

TEST_CASE("a datagram goes from one UDP socket to another", "[net][udp]")
{
	auto a = open_udp(0);
	auto b = open_udp(0);
	REQUIRE(a);
	REQUIRE(b);
	REQUIRE((*b)->local_port() != 0);
	const std::vector<std::byte> hello{ std::byte{ 1 }, std::byte{ 2 }, std::byte{ 3 } };
	(*a)->send(Address::v4(127, 0, 0, 1, (*b)->local_port()), hello);
	const auto received = receive_for(**b, 1000ms);
	REQUIRE(received.size() == 1);
	CHECK(received[0] == hello);
}

TEST_CASE("a send to a closed port does not break the next receive", "[net][udp]")
{
	auto a = open_udp(0);
	auto b = open_udp(0);
	std::uint16_t closed_port = 0;
	{
		auto gone = open_udp(0);
		closed_port = (*gone)->local_port();
	}
	REQUIRE(a);
	REQUIRE(b);
	const std::vector<std::byte> ping{ std::byte{ 7 } };
	(*a)->send(Address::v4(127, 0, 0, 1, closed_port), ping); // answered by ICMP port unreachable
	std::this_thread::sleep_for(50ms);
	(*a)->receive(0, [](const Address&, std::span<const std::byte>, std::uint64_t) {});
	(*b)->send(Address::v4(127, 0, 0, 1, (*a)->local_port()), ping);
	CHECK(receive_for(**a, 1000ms).size() == 1);
}

TEST_CASE("a second host on a used port fails clearly", "[net][udp]")
{
	std::uint16_t port = 0;
	{
		auto probe = open_udp(0); // a port that was free a moment ago
		REQUIRE(probe);
		port = (*probe)->local_port();
	}
	auto first = open_udp(port);
	REQUIRE(first);
	auto second = open_udp(port);
	REQUIRE_FALSE(second);
	CHECK(second.error().find("already in use") != std::string::npos);
}

TEST_CASE("two Sessions connect over loopback and disconnect", "[net][udp][session]")
{
	auto host = Session::create(identity("Host"), test_options());
	auto client = Session::create(identity("Client"), test_options());
	REQUIRE(host);
	REQUIRE(client);

	(*host)->host(0); // an ephemeral port: the test must not collide with a running game
	REQUIRE(wait_for(
		[&]
		{
			return (*host)->view()->status == Status::hosting;
		}));
	const std::uint16_t port = (*host)->view()->port;
	REQUIRE(port != 0);

	(*client)->join(std::format("127.0.0.1:{}", port));
	REQUIRE(wait_for(
		[&]
		{
			return (*client)->view()->players.size() == 2;
		}));
	REQUIRE(wait_for(
		[&]
		{
			return (*host)->view()->players.size() == 2;
		}));
	CHECK((*client)->view()->status == Status::connected);
	REQUIRE(wait_for(
		[&]
		{
			return (*client)->host_time_us() != 0;
		}));

	const std::vector<std::byte> hello{ std::byte{ 42 } };
	CHECK((*client)->send(host_player, Channel::reliable, hello));
	bool got = false;
	REQUIRE(wait_for(
		[&]
		{
			(*host)->poll(
				[&](const Event& event)
				{
					if (const auto* message = std::get_if<MessageEvent>(&event))
					{
						got = got || message->data == hello;
					}
				});
			return got;
		}));

	(*client)->leave_and_wait(100ms);
	CHECK((*client)->view()->status == Status::ended);
	REQUIRE(wait_for(
		[&]
		{
			return (*host)->view()->players.size() == 1;
		}));
}

// Hidden: these contact api.ipify.org, so they never run in the check. Run them by hand:
//   e33_net_tests "[live]"
// They hold on any network: an answer is a valid IPv4 address, or a failure the window turns into the LAN addresses.

TEST_CASE("the real public IP lookup answers once within 10 s", "[.][live]")
{
	std::mutex lock;
	int calls = 0;
	std::optional<PublicIpResult> result;
	const auto started = std::chrono::steady_clock::now();
	lookup_public_ip(
		[&](PublicIpResult address)
		{
			const std::scoped_lock guard(lock);
			++calls;
			result = std::move(address);
		});
	REQUIRE(wait_for(
		[&]
		{
			const std::scoped_lock guard(lock);
			return calls > 0;
		},
		11s));
	const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
	std::this_thread::sleep_for(200ms);
	const std::scoped_lock guard(lock);
	CHECK(calls == 1);
	REQUIRE(result);
	if (*result)
	{
		CHECK(parse_public_ip((*result)->address) == (*result)->address);
	}
	WARN(std::format("public IP lookup: {} in {} ms",
		*result ? (*result)->address + " from " + (*result)->service : "failed: " + result->error(), took.count()));
}

TEST_CASE("each public IP service answers, or says why not", "[.][live]")
{
	for (const std::string_view service : public_ip_services)
	{
		const auto started = std::chrono::steady_clock::now();
		const PublicIpResult result = fetch_public_ip(service);
		const auto took
			= std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
		if (result)
		{
			CHECK(result->service == service);
			CHECK(parse_public_ip(result->address) == result->address);
		}
		else
		{
			CHECK_FALSE(result.error().empty());
		}
		WARN(std::format(
			"{}: {} in {} ms", service, result ? result->address : "failed: " + result.error(), took.count()));
	}
}

TEST_CASE("hosting looks the public IP up and the view settles within 10 s", "[.][live]")
{
	Options options; // look_up_public_ip is on by default, as in the mod
	auto host = Session::create(identity("Host"), options);
	REQUIRE(host);
	(*host)->host(0);
	REQUIRE(wait_for(
		[&]
		{
			return (*host)->view()->status == Status::hosting;
		}));
	CHECK((*host)->view()->public_ip.state != PublicIp::State::none);
	REQUIRE(wait_for(
		[&]
		{
			const auto state = (*host)->view()->public_ip.state;
			return state == PublicIp::State::found || state == PublicIp::State::failed;
		},
		11s));
	const PublicIp ip = (*host)->view()->public_ip;
	if (ip.state == PublicIp::State::found)
	{
		CHECK(parse_public_ip(ip.address) == ip.address);
	}
	WARN(std::format("hosting: public IP {}",
		ip.state == PublicIp::State::found ? ip.address + " from " + ip.service : std::string("failed")));
	(*host)->leave();
}
