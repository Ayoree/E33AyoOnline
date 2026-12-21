// One link between two Connections over a simulated network, without sessions or transports.

#include "connection.hpp"
#include "protocol.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstring>
#include <map>
#include <random>
#include <vector>

using namespace e33::net;
using protocol::ChannelId;
using protocol::ms;
using protocol::seconds;

namespace
{

struct Bad
{
	double latency_ms = 0;
	double jitter_ms = 0;
	double loss = 0; // 0..1
	double duplicate = 0; // 0..1
};

struct Delivered
{
	ChannelId channel;
	std::vector<std::byte> data;
};

// Two ends; each direction delays, drops and duplicates datagrams.
class Link
{
public:
	explicit Link(Bad bad, std::uint64_t seed = 1) : a(1, now), b(1, now), m_bad(bad), m_random(seed)
	{}

	std::uint64_t now = 10 * seconds;
	Connection a;
	Connection b;
	std::vector<Delivered> at_a;
	std::vector<Delivered> at_b;
	// The ids of the reliable messages of every datagram a sent, in order.
	std::vector<std::pair<std::uint64_t, std::uint16_t>> a_sent_reliable;
	bool drop_all = false;
	// The next `drop_times` datagrams from a that carry reliable message `drop_id` are lost.
	std::uint16_t drop_id = 0;
	int drop_times = 0;

	void step(std::uint64_t dt = ms)
	{
		now += dt;
		deliver_due();
		a.flush(now,
			[&](std::span<const std::byte> d)
			{
				send(d, true);
			});
		b.flush(now,
			[&](std::span<const std::byte> d)
			{
				send(d, false);
			});
	}

	void run(std::uint64_t duration)
	{
		const std::uint64_t until = now + duration;
		while (now < until)
		{
			step();
		}
	}

private:
	struct InFlight
	{
		std::uint64_t at;
		bool to_b;
		std::vector<std::byte> data;
	};

	void send(std::span<const std::byte> datagram, bool from_a)
	{
		if (from_a && record_reliable(datagram) && drop_times > 0)
		{
			--drop_times;
			return;
		}
		std::uniform_real_distribution<double> unit(0.0, 1.0);
		if (drop_all || unit(m_random) < m_bad.loss)
		{
			return;
		}
		const int copies = unit(m_random) < m_bad.duplicate ? 2 : 1;
		for (int i = 0; i < copies; ++i)
		{
			const double delay = m_bad.latency_ms + unit(m_random) * m_bad.jitter_ms;
			m_flight.push_back(InFlight{ now + static_cast<std::uint64_t>(delay * 1000.0), from_a,
				std::vector<std::byte>(datagram.begin(), datagram.end()) });
		}
	}

	void deliver_due()
	{
		std::vector<InFlight> due;
		std::erase_if(m_flight,
			[&](InFlight& f)
			{
				if (f.at > now)
				{
					return false;
				}
				due.push_back(std::move(f));
				return true;
			});
		for (const InFlight& f : due)
		{
			Reader reader(f.data);
			protocol::PayloadHeader header;
			REQUIRE(protocol::read_header(reader));
			REQUIRE(protocol::serialize(reader, header));
			Connection& to = f.to_b ? b : a;
			auto& sink = f.to_b ? at_b : at_a;
			const bool ok = to.on_packet(header, reader, f.data.size(), now,
				[&](ChannelId channel, std::span<const std::byte> data)
				{
					sink.push_back(Delivered{ channel, std::vector<std::byte>(data.begin(), data.end()) });
				});
			REQUIRE(ok);
		}
	}

	// Whether the datagram carries reliable message `drop_id`.
	bool record_reliable(std::span<const std::byte> datagram)
	{
		bool carries = false;
		Reader reader(datagram);
		protocol::PayloadHeader header;
		static_cast<void>(protocol::read_header(reader));
		protocol::serialize(reader, header);
		while (!reader.at_end())
		{
			std::uint8_t flags = 0;
			std::uint16_t id = 0;
			std::uint64_t size = 0;
			std::span<const std::byte> data;
			reader.u8(flags);
			const auto kind = protocol::kind_of(static_cast<ChannelId>(flags & protocol::channel_mask));
			if (kind != protocol::ChannelKind::unreliable)
			{
				reader.u16(id);
			}
			reader.varint(size);
			reader.raw(data, static_cast<std::size_t>(size));
			if (kind == protocol::ChannelKind::reliable_ordered)
			{
				a_sent_reliable.emplace_back(now, id);
				carries = carries || id == drop_id;
			}
		}
		return carries;
	}

	Bad m_bad;
	std::mt19937_64 m_random;
	std::vector<InFlight> m_flight;
};

std::vector<std::byte> numbered(std::uint32_t n, std::size_t size = 4)
{
	std::vector<std::byte> data(std::max<std::size_t>(size, 4));
	std::memcpy(data.data(), &n, 4);
	return data;
}

std::uint32_t number_of(const std::vector<std::byte>& data)
{
	std::uint32_t n = 0;
	std::memcpy(&n, data.data(), 4);
	return n;
}

void check_in_order(const std::vector<Delivered>& delivered, ChannelId channel, std::uint32_t count)
{
	std::uint32_t expected = 0;
	for (const Delivered& d : delivered)
	{
		if (d.channel == channel)
		{
			REQUIRE(number_of(d.data) == expected);
			++expected;
		}
	}
	CHECK(expected == count);
}

} // namespace

TEST_CASE("reliable messages arrive once and in order through loss, duplicates and reordering", "[net][connection]")
{
	for (const double loss : { 0.02, 0.20 })
	{
		Link link(Bad{ .latency_ms = 30, .jitter_ms = 20, .loss = loss, .duplicate = 0.05 });
		constexpr std::uint32_t count = 500;
		for (std::uint32_t i = 0; i < count; ++i)
		{
			REQUIRE(link.a.queue(ChannelId::reliable, numbered(i, 100)));
			if (i % 10 == 0)
			{
				link.step();
			}
		}
		link.run(20 * seconds);
		check_in_order(link.at_b, ChannelId::reliable, count);
	}
}

TEST_CASE("a sequenced channel never delivers an older message after a newer one", "[net][connection]")
{
	Link link(Bad{ .latency_ms = 20, .jitter_ms = 40, .loss = 0.1, .duplicate = 0.1 });
	for (std::uint32_t i = 0; i < 300; ++i)
	{
		REQUIRE(link.a.queue(ChannelId::state, numbered(i)));
		link.run(10 * ms);
	}
	link.run(1 * seconds);
	std::int64_t last = -1;
	std::size_t delivered = 0;
	for (const Delivered& d : link.at_b)
	{
		if (d.channel == ChannelId::state)
		{
			REQUIRE(static_cast<std::int64_t>(number_of(d.data)) > last);
			last = number_of(d.data);
			++delivered;
		}
	}
	CHECK(delivered > 100);
}

TEST_CASE("a 64 KiB message is fragmented and reassembled", "[net][connection]")
{
	Link link(Bad{ .latency_ms = 10, .jitter_ms = 10, .loss = 0.05 });
	std::vector<std::byte> big(protocol::max_reliable_message);
	for (std::size_t i = 0; i < big.size(); ++i)
	{
		big[i] = static_cast<std::byte>(i * 31);
	}
	REQUIRE(link.a.queue(ChannelId::reliable, big));
	REQUIRE(link.a.queue(ChannelId::reliable, numbered(7)));
	link.run(5 * seconds);
	REQUIRE(link.at_b.size() == 2);
	CHECK(link.at_b[0].data == big);
	CHECK(number_of(link.at_b[1].data) == 7);
}

TEST_CASE("too large messages are refused", "[net][connection]")
{
	Link link(Bad{});
	CHECK_FALSE(link.a.queue(ChannelId::reliable, std::vector<std::byte>(protocol::max_reliable_message + 1)));
	CHECK_FALSE(link.a.queue(ChannelId::state, std::vector<std::byte>(protocol::max_message_in_packet + 1)));
	CHECK(link.a.queue(ChannelId::state, std::vector<std::byte>(protocol::max_message_in_packet)));
}

TEST_CASE("the window holds back messages past 1024 in flight", "[net][connection]")
{
	Link link(Bad{ .latency_ms = 10 });
	link.drop_all = true;
	for (std::uint32_t i = 0; i < 3000; ++i)
	{
		REQUIRE(link.a.queue(ChannelId::reliable, numbered(i)));
	}
	link.run(1 * seconds);
	std::uint16_t highest = 0;
	for (const auto& [at, id] : link.a_sent_reliable)
	{
		highest = std::max(highest, id);
	}
	CHECK(highest == protocol::reliable_window - 1);

	link.drop_all = false;
	link.run(30 * seconds);
	check_in_order(link.at_b, ChannelId::reliable, 3000);
}

TEST_CASE("resends of one message back off, doubling up to 2 s", "[net][connection]")
{
	Link link(Bad{ .latency_ms = 10 });
	link.drop_all = true;
	REQUIRE(link.a.queue(ChannelId::reliable, numbered(1)));
	link.run(20 * seconds);
	std::vector<std::uint64_t> times;
	for (const auto& [at, id] : link.a_sent_reliable)
	{
		if (id == 0)
		{
			times.push_back(at);
		}
	}
	REQUIRE(times.size() >= 6);
	for (std::size_t i = 2; i < times.size(); ++i)
	{
		const std::uint64_t previous = times[i - 1] - times[i - 2];
		const std::uint64_t gap = times[i] - times[i - 1];
		CHECK(gap <= protocol::rto_max + ms);
		CHECK(gap + 2 * ms >= std::min(2 * previous, protocol::rto_max));
	}
}

TEST_CASE("a resend the acks show lost goes again at once, not at its doubled RTO", "[net][connection]")
{
	Link link(Bad{ .latency_ms = 20 });
	std::uint32_t n = 0;
	const auto stream = [&](std::uint64_t duration)
	{
		const std::uint64_t until = link.now + duration;
		while (link.now < until)
		{
			REQUIRE(link.a.queue(ChannelId::reliable, numbered(n++)));
			link.run(10 * ms);
		}
	};
	stream(2 * seconds);
	const std::uint64_t rto = link.a.stats()->rto_us.load();
	link.drop_id = static_cast<std::uint16_t>(n);
	link.drop_times = 2;
	stream(1 * seconds);
	link.run(1 * seconds);

	std::vector<std::uint64_t> times;
	for (const auto& [at, id] : link.a_sent_reliable)
	{
		if (id == link.drop_id)
		{
			times.push_back(at);
		}
	}
	REQUIRE(times.size() == 3);
	// Its first send's loss shows at its RTO first, which the round trip has made tight; the resend's loss shows in
	// the acks of the messages after it, a round trip and the reordering window later.
	CHECK(times[1] - times[0] <= rto + 10 * ms);
	CHECK(times[2] - times[1] < 2 * rto - 10 * ms);
	check_in_order(link.at_b, ChannelId::reliable, n);
}

TEST_CASE("reordering without loss resends next to nothing", "[net][connection]")
{
	for (const double jitter_ms : { 4.0, 40.0 })
	{
		Link link(Bad{ .latency_ms = 20, .jitter_ms = jitter_ms });
		constexpr std::uint32_t count = 3000;
		for (std::uint32_t i = 0; i < count; ++i)
		{
			REQUIRE(link.a.queue(ChannelId::reliable, numbered(i, 100)));
			link.run(10 * ms);
		}
		link.run(1 * seconds);
		check_in_order(link.at_b, ChannelId::reliable, count);
		// Within a quarter of the least round trip: none. Beyond it a few, until the losses the acks disprove have
		// widened the window to the reordering; the RTO alone resends a few here too, before its variance settles.
		CHECK(link.a.stats()->resends.load() <= (jitter_ms < 5.0 ? 0u : 20u));
	}
}

TEST_CASE("srtt converges to the round trip and the RTO stays within its clamps", "[net][connection]")
{
	Link link(Bad{ .latency_ms = 50 });
	for (int i = 0; i < 200; ++i)
	{
		link.a.queue(ChannelId::reliable, numbered(1));
		link.run(10 * ms);
	}
	CHECK(link.a.srtt() >= 95 * ms);
	CHECK(link.a.srtt() <= 110 * ms);
	const std::uint32_t rto = link.a.stats()->rto_us.load();
	CHECK(rto >= protocol::rto_min);
	CHECK(rto <= protocol::rto_max);
}

TEST_CASE("silence for 10 s times the link out; keepalives prevent it", "[net][connection]")
{
	Link quiet(Bad{ .latency_ms = 10 });
	quiet.run(12 * seconds);
	CHECK_FALSE(quiet.a.timed_out(quiet.now)); // keepalives flow both ways

	Link cut(Bad{ .latency_ms = 10 });
	cut.drop_all = true;
	cut.run(10 * seconds + ms);
	CHECK(cut.a.timed_out(cut.now));
}
