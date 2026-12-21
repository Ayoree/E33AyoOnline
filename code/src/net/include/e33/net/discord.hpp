#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

// This player's rich presence on Discord through its local IPC, no SDK.

namespace e33::net::discord
{

struct Activity
{
	std::string details; // the first line
	std::string state; // the second line
	std::string party_id; // empty for none
	std::int64_t start = 0; // Unix seconds; 0 for none
	friend bool operator==(const Activity&, const Activity&) = default;
};

// A frame: a little-endian 32-bit opcode and length, then that many bytes of UTF-8 JSON.
enum class Opcode : std::uint32_t
{
	handshake = 0,
	frame = 1,
	close = 2,
	ping = 3,
	pong = 4,
};
struct Frame
{
	Opcode opcode = Opcode::frame;
	std::string json;
};
[[nodiscard]] std::string encode_frame(Opcode opcode, std::string_view json);
struct Decoded
{
	enum class Result
	{
		frame, // `frame` is the first frame of the bytes, which took `size` of them
		partial, // the bytes hold less than one whole frame
		invalid, // an unknown opcode or a length past any frame of Discord's: the stream is lost
	};
	Result result = Result::partial;
	Frame frame;
	std::size_t size = 0;
};
[[nodiscard]] Decoded decode_frame(std::string_view bytes);

// `text` as the inside of a JSON string: quotes, backslashes and control characters escaped, UTF-8 kept as it is.
[[nodiscard]] std::string escape_json(std::string_view text);
[[nodiscard]] std::string handshake_json(std::string_view client_id);
// SET_ACTIVITY for the process `pid`; without an activity, the form that clears it.
[[nodiscard]] std::string set_activity_json(
	std::uint32_t pid, const std::optional<Activity>& activity, std::uint64_t nonce);

// What a frame from Discord says: its command and event, and an error's code and message (at the top level, as a
// close frame has them, or in its `data`, as an `ERROR` event has them). Nullopt when it is no JSON object.
struct Answer
{
	std::string cmd;
	std::string evt;
	std::optional<std::int64_t> code;
	std::string message;
};
[[nodiscard]] std::optional<Answer> read_answer(std::string_view json);

// The activity Discord should show against the one it shows, within Discord's limit of 5 updates per 20 seconds: a
// change past it waits for the first free slot, a newer change replacing an older one waiting.
class Outbox
{
public:
	using Clock = std::chrono::steady_clock;
	static constexpr std::size_t burst = 5;
	static constexpr std::chrono::seconds window{ 20 };

	void want(std::optional<Activity> activity)
	{
		m_wanted = std::move(activity);
	}
	[[nodiscard]] const std::optional<Activity>& wanted() const noexcept
	{
		return m_wanted;
	}
	// Discord shows nothing of this client's: a new link, or the link lost.
	void reset() noexcept
	{
		m_shown.reset();
	}
	// What to send now (an activity, or none to clear it), when it differs from what Discord shows and a slot is
	// free; the send is counted.
	[[nodiscard]] std::optional<std::optional<Activity>> take(Clock::time_point now);
	// When the waiting change may go; nullopt when none waits.
	[[nodiscard]] std::optional<Clock::time_point> due(Clock::time_point now) const;

private:
	std::optional<Activity> m_wanted;
	std::optional<Activity> m_shown;
	std::deque<Clock::time_point> m_sends; // the last `burst`
};

// The link to the local Discord, on a thread of its own: open while an activity is wanted, tried again every
// `retry` while Discord is not there, the current activity sent at each connect.
class Client
{
public:
	struct Options
	{
		std::string client_id; // the Discord application's
		std::wstring pipe_prefix = L"\\\\.\\pipe\\discord-ipc-"; // followed by 0 to 9
		std::chrono::milliseconds retry{ 5'000 };
	};
	[[nodiscard]] static std::expected<std::unique_ptr<Client>, std::string> create(Options options);
	~Client();
	Client(const Client&) = delete;
	Client& operator=(const Client&) = delete;

	// Any thread. The activity to show; none clears it and closes the link.
	void set(std::optional<Activity> activity);

private:
	struct Impl;
	explicit Client(std::unique_ptr<Impl> impl);
	std::unique_ptr<Impl> m_impl;
};

} // namespace e33::net::discord
