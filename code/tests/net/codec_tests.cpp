// The building blocks: XXH64, serialization, addresses, the fixed header.

#include "protocol.hpp"
#include "public_ip.hpp"

#include <e33/net/address.hpp>
#include <e33/net/hash.hpp>
#include <e33/net/serialize.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <limits>
#include <random>
#include <string>
#include <vector>

using namespace e33::net;

namespace
{

std::span<const std::byte> bytes_of(std::string_view text)
{
	return std::as_bytes(std::span(text.data(), text.size()));
}

} // namespace

TEST_CASE("xxh64 matches the published test vectors", "[net][hash]")
{
	CHECK(xxh64(bytes_of("")) == 0xEF46DB3751D8E999ull);
	CHECK(xxh64(bytes_of("a")) == 0xD24EC4F1A98C6E5Bull);
	CHECK(xxh64(bytes_of("abc")) == 0x44BC2CF5AD770999ull);
	CHECK(xxh64(bytes_of("Nobody inspects the spammish repetition")) == 0xFBCEA83C8A378BF1ull);
	CHECK(xxh64(bytes_of("abc"), 1) != xxh64(bytes_of("abc"), 0));
}

TEST_CASE("the incremental hash equals the one-shot hash however the input is split", "[net][hash]")
{
	std::vector<std::byte> data(1000);
	std::mt19937 random(7);
	for (std::byte& b : data)
	{
		b = static_cast<std::byte>(random());
	}
	for (const std::size_t piece : { std::size_t{ 1 }, std::size_t{ 7 }, std::size_t{ 31 }, std::size_t{ 32 },
			 std::size_t{ 33 }, std::size_t{ 500 } })
	{
		Hasher hasher(99);
		for (std::size_t at = 0; at < data.size(); at += piece)
		{
			hasher.update(std::span(data).subspan(at, std::min(piece, data.size() - at)));
		}
		CHECK(hasher.digest() == xxh64(data, 99));
	}
	CHECK(Hasher().digest() == xxh64({}));
}

TEST_CASE("serialization round-trips every kind of field", "[net][serialize]")
{
	std::vector<std::byte> buffer;
	Writer writer(buffer);
	writer.u8(0xAB);
	writer.u16(0xBEEF);
	writer.u32(0xDEADBEEF);
	writer.u64(0x0123456789ABCDEFull);
	writer.f32(-1.5f);
	writer.f64(3.25);
	for (const std::uint64_t v : { std::uint64_t{ 0 }, std::uint64_t{ 127 }, std::uint64_t{ 128 },
			 std::uint64_t{ 16383 }, std::uint64_t{ 16384 }, std::numeric_limits<std::uint64_t>::max() })
	{
		writer.varint(v);
	}
	for (const std::int64_t v : { std::int64_t{ 0 }, std::int64_t{ -1 }, std::int64_t{ 1 },
			 std::numeric_limits<std::int64_t>::min(), std::numeric_limits<std::int64_t>::max() })
	{
		writer.svarint(v);
	}
	writer.string("Привет", 32);
	writer.bytes(std::vector<std::byte>{ std::byte{ 1 }, std::byte{ 2 } }, 8);

	Reader reader(buffer);
	std::uint8_t a = 0;
	std::uint16_t b = 0;
	std::uint32_t c = 0;
	std::uint64_t d = 0;
	float e = 0;
	double f = 0;
	REQUIRE(reader.u8(a));
	REQUIRE(reader.u16(b));
	REQUIRE(reader.u32(c));
	REQUIRE(reader.u64(d));
	REQUIRE(reader.f32(e));
	REQUIRE(reader.f64(f));
	CHECK(a == 0xAB);
	CHECK(b == 0xBEEF);
	CHECK(c == 0xDEADBEEF);
	CHECK(d == 0x0123456789ABCDEFull);
	CHECK(e == -1.5f);
	CHECK(f == 3.25);
	for (const std::uint64_t expected : { std::uint64_t{ 0 }, std::uint64_t{ 127 }, std::uint64_t{ 128 },
			 std::uint64_t{ 16383 }, std::uint64_t{ 16384 }, std::numeric_limits<std::uint64_t>::max() })
	{
		std::uint64_t v = 1;
		REQUIRE(reader.varint(v));
		CHECK(v == expected);
	}
	for (const std::int64_t expected : { std::int64_t{ 0 }, std::int64_t{ -1 }, std::int64_t{ 1 },
			 std::numeric_limits<std::int64_t>::min(), std::numeric_limits<std::int64_t>::max() })
	{
		std::int64_t v = 1;
		REQUIRE(reader.svarint(v));
		CHECK(v == expected);
	}
	std::string text;
	std::vector<std::byte> blob;
	REQUIRE(reader.string(text, 32));
	REQUIRE(reader.bytes(blob, 8));
	CHECK(text == "Привет");
	CHECK(blob.size() == 2);
	CHECK(reader.at_end());
	CHECK(reader.ok());
}

TEST_CASE("a reader never reads past its input and its error sticks", "[net][serialize]")
{
	const std::vector<std::byte> three{ std::byte{ 1 }, std::byte{ 2 }, std::byte{ 3 } };
	Reader reader(three);
	std::uint32_t v = 0;
	CHECK_FALSE(reader.u32(v));
	CHECK_FALSE(reader.ok());
	std::uint8_t small = 0;
	CHECK_FALSE(reader.u8(small)); // sticky, although one byte is there
	CHECK(reader.remaining() == 0);
}

TEST_CASE("bad varints and oversized strings are refused", "[net][serialize]")
{
	std::vector<std::byte> eleven(11, std::byte{ 0x80 });
	std::uint64_t v = 0;
	CHECK_FALSE(Reader(eleven).varint(v));

	std::vector<std::byte> overflow(9, std::byte{ 0xFF });
	overflow.push_back(std::byte{ 0x02 }); // a tenth byte above 1 does not fit 64 bits
	CHECK_FALSE(Reader(overflow).varint(v));

	std::vector<std::byte> buffer;
	Writer writer(buffer);
	CHECK_FALSE(writer.string("toolong", 3));
	writer.string("12345", 8);
	std::string text;
	CHECK_FALSE(Reader(buffer).string(text, 4));
}

TEST_CASE("join addresses parse with and without ports", "[net][address]")
{
	const auto host = [](std::string_view text)
	{
		return parse_host_port(text, 33033);
	};

	CHECK(host("1.2.3.4")->host == "1.2.3.4");
	CHECK(host("1.2.3.4")->port == 33033);
	CHECK(host(" 1.2.3.4:5 ")->port == 5);
	CHECK(host("[::1]:5")->host == "::1");
	CHECK(host("[::1]:5")->port == 5);
	CHECK(host("::1")->port == 33033);
	CHECK(host("friend.example:7")->host == "friend.example");
	CHECK(host("friend.example:7")->port == 7);

	CHECK_FALSE(host(""));
	CHECK_FALSE(host("1.2.3.4:0"));
	CHECK_FALSE(host("1.2.3.4:65536"));
	CHECK_FALSE(host("1.2.3.4:x"));
	CHECK_FALSE(host("[::1"));
	CHECK_FALSE(host("[nope]:5"));
	CHECK_FALSE(host("bad host!"));
}

TEST_CASE("addresses print IPv4 plainly and IPv6 in brackets", "[net][address]")
{
	CHECK(Address::v4(127, 0, 0, 1, 33033).to_string() == "127.0.0.1:33033");
	CHECK(parse_ip("::1", 5)->to_string() == "[::1]:5");
	CHECK(parse_ip("1.2.3.4", 5)->is_v4());
	CHECK_FALSE(parse_ip("friend.example", 5));
}

TEST_CASE("the public IP answer must be a bare IPv4 address", "[net][public_ip]")
{
	CHECK(parse_public_ip("203.0.113.7") == "203.0.113.7");
	CHECK(parse_public_ip(" 203.0.113.7\n") == "203.0.113.7");
	CHECK_FALSE(parse_public_ip(""));
	CHECK_FALSE(parse_public_ip("2001:db8::1"));
	CHECK_FALSE(parse_public_ip("<html>error</html>"));
	CHECK_FALSE(parse_public_ip("203.0.113.7 extra"));
}

TEST_CASE("only datagrams with our magic have a header", "[net][protocol]")
{
	std::vector<std::byte> garbage(32, std::byte{ 0x42 });
	Reader garbage_reader(garbage);
	CHECK_FALSE(protocol::read_header(garbage_reader));

	const auto request
		= protocol::encode(protocol::PacketType::connect_request, protocol::ConnectRequest{ 7, "a", "b" });
	CHECK(request.size() == max_datagram);
	Reader reader(request);
	const auto header = protocol::read_header(reader);
	REQUIRE(header);
	CHECK(header->version == protocol::version);
	CHECK(header->type == protocol::PacketType::connect_request);
}
