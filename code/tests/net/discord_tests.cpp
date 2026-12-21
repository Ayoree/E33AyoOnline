// Discord's rich presence: the frames, the JSON, the pacing, and the client against a pipe that plays Discord.

#include <e33/net/discord.hpp>

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

#include <array>
#include <format>
#include <optional>
#include <string>

using namespace e33::net::discord;
using namespace std::chrono_literals;

namespace
{

std::string bytes(std::initializer_list<int> values)
{
	std::string out;
	for (const int value : values)
	{
		out.push_back(static_cast<char>(value));
	}
	return out;
}

Activity line(std::string details, std::string state = {})
{
	return Activity{ .details = std::move(details), .state = std::move(state), .party_id = {}, .start = 0 };
}

// One pipe instance that answers as Discord would; every wait ends with a timeout so a broken client fails the test
// instead of hanging it.
class FakeDiscord
{
public:
	explicit FakeDiscord(const std::wstring& name)
	{
		m_pipe
			= CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
				PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 4096, 4096, 0, nullptr);
		m_connect.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		m_io = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	}
	~FakeDiscord()
	{
		CancelIoEx(m_pipe, nullptr);
		CloseHandle(m_pipe);
		CloseHandle(m_connect.hEvent);
		CloseHandle(m_io);
	}
	FakeDiscord(const FakeDiscord&) = delete;
	FakeDiscord& operator=(const FakeDiscord&) = delete;

	[[nodiscard]] bool valid() const
	{
		return m_pipe != INVALID_HANDLE_VALUE;
	}

	// Whether a client connected within the timeout; a connect still waiting stays for the next call.
	bool accept(DWORD timeout_ms)
	{
		if (!m_connecting)
		{
			const HANDLE event = m_connect.hEvent;
			m_connect = {};
			m_connect.hEvent = event;
			if (!ConnectNamedPipe(m_pipe, &m_connect))
			{
				const DWORD error = GetLastError();
				if (error == ERROR_PIPE_CONNECTED)
				{
					return true;
				}
				if (error != ERROR_IO_PENDING)
				{
					return false;
				}
			}
			m_connecting = true;
		}
		if (WaitForSingleObject(m_connect.hEvent, timeout_ms) != WAIT_OBJECT_0)
		{
			return false;
		}
		m_connecting = false;
		DWORD ignored = 0;
		return GetOverlappedResult(m_pipe, &m_connect, &ignored, FALSE) != FALSE;
	}

	void disconnect()
	{
		DisconnectNamedPipe(m_pipe);
		m_received.clear();
	}

	// The next frame the client sent, or nullopt when none came within the timeout or the client closed.
	std::optional<Frame> read(DWORD timeout_ms)
	{
		while (true)
		{
			const Decoded decoded = decode_frame(m_received);
			if (decoded.result == Decoded::Result::frame)
			{
				m_received.erase(0, decoded.size);
				return decoded.frame;
			}
			if (decoded.result == Decoded::Result::invalid || !receive(timeout_ms))
			{
				return std::nullopt;
			}
		}
	}

	// Whether the client closed its end within the timeout.
	bool closed(DWORD timeout_ms)
	{
		while (receive(timeout_ms))
		{
		}
		return m_closed;
	}

	void write(Opcode opcode, std::string_view json)
	{
		const std::string frame = encode_frame(opcode, json);
		OVERLAPPED overlapped{};
		overlapped.hEvent = m_io;
		DWORD written = 0;
		if (!WriteFile(m_pipe, frame.data(), static_cast<DWORD>(frame.size()), nullptr, &overlapped)
			&& GetLastError() == ERROR_IO_PENDING)
		{
			GetOverlappedResult(m_pipe, &overlapped, &written, TRUE);
		}
	}

private:
	bool receive(DWORD timeout_ms)
	{
		m_closed = false;
		std::array<char, 4096> chunk{};
		OVERLAPPED overlapped{};
		overlapped.hEvent = m_io;
		DWORD read = 0;
		if (!ReadFile(m_pipe, chunk.data(), static_cast<DWORD>(chunk.size()), nullptr, &overlapped))
		{
			const DWORD error = GetLastError();
			if (error != ERROR_IO_PENDING)
			{
				m_closed = error == ERROR_BROKEN_PIPE || error == ERROR_PIPE_NOT_CONNECTED;
				return false;
			}
			if (WaitForSingleObject(m_io, timeout_ms) != WAIT_OBJECT_0)
			{
				CancelIoEx(m_pipe, &overlapped);
			}
		}
		if (!GetOverlappedResult(m_pipe, &overlapped, &read, TRUE))
		{
			const DWORD error = GetLastError();
			m_closed = error == ERROR_BROKEN_PIPE || error == ERROR_PIPE_NOT_CONNECTED;
			return false;
		}
		m_received.append(chunk.data(), read);
		return true;
	}

	HANDLE m_pipe = INVALID_HANDLE_VALUE;
	OVERLAPPED m_connect{};
	bool m_connecting = false;
	HANDLE m_io = nullptr;
	std::string m_received;
	bool m_closed = false;
};

const Activity fighting{
	.details = "Fighting Goblu with friends",
	.state = "Party of 2",
	.party_id = "0123456789abcdef",
	.start = 1'700'000'000,
};

} // namespace

TEST_CASE("discord: a frame is its opcode and length, little-endian, then its JSON", "[discord]")
{
	const std::string frame = encode_frame(Opcode::frame, "{}");
	CHECK(frame == bytes({ 1, 0, 0, 0, 2, 0, 0, 0, '{', '}' }));

	const Decoded whole = decode_frame(frame + encode_frame(Opcode::ping, "[1]"));
	REQUIRE(whole.result == Decoded::Result::frame);
	CHECK(whole.frame.opcode == Opcode::frame);
	CHECK(whole.frame.json == "{}");
	CHECK(whole.size == frame.size());

	const std::string handshake = encode_frame(Opcode::handshake, std::string(300, 'x'));
	CHECK(handshake.substr(0, 8) == bytes({ 0, 0, 0, 0, 0x2C, 0x01, 0, 0 }));
	const Decoded long_one = decode_frame(handshake);
	REQUIRE(long_one.result == Decoded::Result::frame);
	CHECK(long_one.frame.json.size() == 300);
}

TEST_CASE("discord: a short or torn frame is refused until it is whole", "[discord]")
{
	const std::string frame = encode_frame(Opcode::frame, R"({"cmd":"x"})");
	CHECK(decode_frame("").result == Decoded::Result::partial);
	CHECK(decode_frame(frame.substr(0, 5)).result == Decoded::Result::partial);
	CHECK(decode_frame(frame.substr(0, frame.size() - 1)).result == Decoded::Result::partial);
	CHECK(decode_frame(frame).result == Decoded::Result::frame);

	CHECK(decode_frame(bytes({ 5, 0, 0, 0, 0, 0, 0, 0 })).result == Decoded::Result::invalid);
	CHECK(decode_frame(bytes({ 1, 0, 0, 0, 0, 0, 0, 0x40 })).result == Decoded::Result::invalid);
}

TEST_CASE("discord: the handshake and SET_ACTIVITY", "[discord]")
{
	CHECK(handshake_json("1570668966198775838") == R"({"v":1,"client_id":"1570668966198775838"})");

	CHECK(set_activity_json(4242, fighting, 7)
		  == R"({"cmd":"SET_ACTIVITY","args":{"pid":4242,"activity":{"details":"Fighting Goblu with friends",)"
			 R"("state":"Party of 2","timestamps":{"start":1700000000},"party":{"id":"0123456789abcdef"}}},)"
			 R"("nonce":"7"})");

	// A client before its first accept has no party id yet
	CHECK(set_activity_json(1, line("Playing", "Party of 1"), 2)
		  == R"({"cmd":"SET_ACTIVITY","args":{"pid":1,"activity":{"details":"Playing","state":"Party of 1"}},)"
			 R"("nonce":"2"})");

	CHECK(set_activity_json(4242, std::nullopt, 8) == R"({"cmd":"SET_ACTIVITY","args":{"pid":4242},"nonce":"8"})");
}

TEST_CASE("discord: texts are escaped for JSON, UTF-8 kept", "[discord]")
{
	CHECK(escape_json(R"(say "hi" \ bye)") == R"(say \"hi\" \\ bye)");
	CHECK(escape_json("a\nb\rc\td\be\ff") == R"(a\nb\rc\td\be\ff)");
	CHECK(escape_json(bytes({ 'x', 1, 0x1F, 'y' })) == R"(x\u0001\u001fy)");
	const std::string russian = "В бою с друзьями: Гоблю";
	CHECK(escape_json(russian) == russian);

	const std::string json = set_activity_json(1, line("A \"quoted\" name", russian), 3);
	CHECK(json.find(R"("details":"A \"quoted\" name")") != std::string::npos);
	CHECK(json.find(std::format(R"("state":"{}")", russian)) != std::string::npos);
}

TEST_CASE("discord: an answer's command, event and error", "[discord]")
{
	const auto ready = read_answer(
		R"({"cmd":"DISPATCH","data":{"v":1,"config":{"cdn_host":"cdn"},"user":{"id":"1","username":"a\"}b"}},)"
		R"("evt":"READY","nonce":null})");
	REQUIRE(ready);
	CHECK(ready->cmd == "DISPATCH");
	CHECK(ready->evt == "READY");
	CHECK_FALSE(ready->code);

	const auto error
		= read_answer(R"({ "cmd" : "SET_ACTIVITY", "data" : { "code" : 4000, "message" : "child \"activity\" fails" },)"
					  R"( "evt" : "ERROR", "nonce" : "3" })");
	REQUIRE(error);
	CHECK(error->cmd == "SET_ACTIVITY");
	CHECK(error->evt == "ERROR");
	CHECK(error->code == 4000);
	CHECK(error->message == R"(child "activity" fails)");

	const auto close = read_answer(R"({"code":4000,"message":"Invalid Client ID é😀"})");
	REQUIRE(close);
	CHECK(close->code == 4000);
	CHECK(close->message == "Invalid Client ID \xC3\xA9\xF0\x9F\x98\x80");

	// A value holding a key's name is not that key
	const auto nested = read_answer(R"({"data":{"evt":"ERROR"},"note":"\"evt\":\"ERROR\""})");
	REQUIRE(nested);
	CHECK(nested->evt.empty());

	CHECK_FALSE(read_answer("[1,2]"));
	CHECK_FALSE(read_answer(R"({"cmd":"DISPATCH")"));
	CHECK_FALSE(read_answer(""));
}

TEST_CASE(
	"discord: five updates go at once, the next when the first is 20 s old, a burst sends its newest", "[discord]")
{
	Outbox outbox;
	const auto t0 = Outbox::Clock::time_point{} + 1h;
	CHECK_FALSE(outbox.take(t0));
	CHECK_FALSE(outbox.due(t0));

	for (int i = 0; i < 5; ++i)
	{
		const Activity activity = line(std::format("line {}", i));
		outbox.want(activity);
		CHECK(outbox.due(t0) == t0);
		const auto sent = outbox.take(t0);
		REQUIRE(sent);
		CHECK(*sent == activity);
		CHECK_FALSE(outbox.take(t0));
	}

	outbox.want(line("sixth"));
	CHECK_FALSE(outbox.take(t0 + 1s));
	CHECK(outbox.due(t0 + 1s) == t0 + 20s);
	outbox.want(line("seventh"));
	outbox.want(line("newest"));
	CHECK_FALSE(outbox.take(t0 + 19s));
	const auto late = outbox.take(t0 + 20s);
	REQUIRE(late);
	CHECK(**late == line("newest"));
	CHECK_FALSE(outbox.take(t0 + 20s));
	CHECK_FALSE(outbox.due(t0 + 20s));

	// Back to what Discord shows before a slot frees: nothing to send
	outbox.want(line("other"));
	outbox.want(line("newest"));
	CHECK_FALSE(outbox.due(t0 + 21s));
}

TEST_CASE("discord: a clear goes when something shows, and a new link sends the activity again", "[discord]")
{
	Outbox outbox;
	const auto t0 = Outbox::Clock::time_point{} + 1h;
	outbox.want(std::nullopt);
	CHECK_FALSE(outbox.take(t0));

	outbox.want(fighting);
	REQUIRE(outbox.take(t0));
	outbox.reset();
	const auto again = outbox.take(t0);
	REQUIRE(again);
	CHECK(*again == fighting);

	outbox.want(std::nullopt);
	const auto clear = outbox.take(t0);
	REQUIRE(clear);
	CHECK_FALSE(clear->has_value());
	outbox.reset();
	CHECK_FALSE(outbox.take(t0));
}

TEST_CASE("discord: the client against a pipe that plays Discord", "[discord]")
{
	const std::wstring prefix = std::format(L"\\\\.\\pipe\\e33-tests-discord-{}-", GetCurrentProcessId());
	FakeDiscord discord(prefix + L"0");
	REQUIRE(discord.valid());
	const DWORD pid = GetCurrentProcessId();
	const std::string id = "1570668966198775838";
	auto client = Client::create({ .client_id = id, .pipe_prefix = prefix, .retry = 50ms });
	REQUIRE(client);
	constexpr DWORD wait_ms = 5'000;
	const std::string ready = R"({"cmd":"DISPATCH","data":{"v":1},"evt":"READY","nonce":null})";
	const auto handshake = [&]
	{
		REQUIRE(discord.accept(wait_ms));
		const auto frame = discord.read(wait_ms);
		REQUIRE(frame);
		CHECK(frame->opcode == Opcode::handshake);
		CHECK(frame->json == handshake_json(id));
	};
	const auto expect_activity = [&](const std::optional<Activity>& activity, std::uint64_t nonce)
	{
		const auto frame = discord.read(wait_ms);
		REQUIRE(frame);
		CHECK(frame->opcode == Opcode::frame);
		CHECK(frame->json == set_activity_json(pid, activity, nonce));
	};

	SECTION("no link while nothing is wanted")
	{
		CHECK_FALSE(discord.accept(200));
	}

	SECTION("the activity after READY, pings, changes, reconnects and the clear")
	{
		(*client)->set(fighting);
		handshake();
		CHECK_FALSE(discord.read(200));
		discord.write(Opcode::frame, ready);
		expect_activity(fighting, 1);

		discord.write(Opcode::ping, R"({"n":7})");
		const auto pong = discord.read(wait_ms);
		REQUIRE(pong);
		CHECK(pong->opcode == Opcode::pong);
		CHECK(pong->json == R"({"n":7})");

		const Activity exploring = line("Exploring Lumière with friends", "Party of 2");
		(*client)->set(exploring);
		expect_activity(exploring, 2);

		// Discord refuses the link: the client closes it and tries again, the activity sent at the new READY
		discord.write(Opcode::close, R"({"code":4000,"message":"Invalid Client ID"})");
		CHECK(discord.closed(wait_ms));
		discord.disconnect();
		handshake();
		discord.write(Opcode::frame, ready);
		expect_activity(exploring, 3);

		// Discord closed: the same again
		discord.disconnect();
		handshake();
		discord.write(Opcode::frame, ready);
		expect_activity(exploring, 4);

		(*client)->set(std::nullopt);
		expect_activity(std::nullopt, 5);
		CHECK(discord.closed(wait_ms));
		discord.disconnect();
		CHECK_FALSE(discord.accept(200));
	}
}
