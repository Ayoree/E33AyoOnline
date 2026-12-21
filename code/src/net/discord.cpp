#include <e33/core/log.hpp>
#include <e33/net/discord.hpp>

#include <windows.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <mutex>
#include <set>
#include <thread>

namespace e33::net::discord
{

namespace
{

constexpr std::size_t header_size = 8;
// Far past any frame Discord sends (its READY, the largest, is a few kilobytes): a longer length means a lost stream.
constexpr std::uint32_t max_frame = 1u << 20;
constexpr std::size_t npos = std::string_view::npos;

std::uint32_t read_le32(std::string_view bytes)
{
	std::uint32_t value = 0;
	for (std::size_t i = 0; i < 4; ++i)
	{
		value |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i])) << (8 * i);
	}
	return value;
}

void append_le32(std::string& out, std::uint32_t value)
{
	for (std::size_t i = 0; i < 4; ++i)
	{
		out.push_back(static_cast<char>((value >> (8 * i)) & 0xFF));
	}
}

bool is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

std::size_t skip_space(std::string_view s, std::size_t i)
{
	while (i < s.size() && is_space(s[i]))
	{
		++i;
	}
	return i;
}

// Past the closing quote of the string that starts at `i`; npos when it is torn.
std::size_t skip_string(std::string_view s, std::size_t i)
{
	for (++i; i < s.size(); ++i)
	{
		if (s[i] == '\\')
		{
			++i;
		}
		else if (s[i] == '"')
		{
			return i + 1;
		}
	}
	return npos;
}

// Past the value that starts at `i`; npos when it is torn.
std::size_t skip_value(std::string_view s, std::size_t i)
{
	if (i >= s.size())
	{
		return npos;
	}
	if (s[i] == '"')
	{
		return skip_string(s, i);
	}
	if (s[i] == '{' || s[i] == '[')
	{
		int depth = 0;
		while (i < s.size())
		{
			const char c = s[i];
			if (c == '"')
			{
				i = skip_string(s, i);
				if (i == npos)
				{
					return npos;
				}
				continue;
			}
			if (c == '{' || c == '[')
			{
				++depth;
			}
			else if ((c == '}' || c == ']') && --depth == 0)
			{
				return i + 1;
			}
			++i;
		}
		return npos;
	}
	while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']' && !is_space(s[i]))
	{
		++i;
	}
	return i;
}

// The raw value of the top-level `key` of the object `s`.
std::optional<std::string_view> field(std::string_view s, std::string_view key)
{
	std::size_t i = skip_space(s, 0);
	if (i >= s.size() || s[i] != '{')
	{
		return std::nullopt;
	}
	i = skip_space(s, i + 1);
	while (i < s.size() && s[i] == '"')
	{
		const std::size_t key_end = skip_string(s, i);
		if (key_end == npos)
		{
			return std::nullopt;
		}
		const std::string_view name = s.substr(i + 1, key_end - i - 2);
		i = skip_space(s, key_end);
		if (i >= s.size() || s[i] != ':')
		{
			return std::nullopt;
		}
		i = skip_space(s, i + 1);
		const std::size_t end = skip_value(s, i);
		if (end == npos || end == i)
		{
			return std::nullopt;
		}
		if (name == key)
		{
			return s.substr(i, end - i);
		}
		i = skip_space(s, end);
		if (i >= s.size() || s[i] != ',')
		{
			return std::nullopt;
		}
		i = skip_space(s, i + 1);
	}
	return std::nullopt;
}

void append_utf8(std::string& out, std::uint32_t cp)
{
	if (cp < 0x80)
	{
		out.push_back(static_cast<char>(cp));
	}
	else if (cp < 0x800)
	{
		out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
		out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
	}
	else if (cp < 0x10000)
	{
		out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
		out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
		out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
	}
	else
	{
		out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
		out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
		out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
		out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
	}
}

std::optional<std::uint32_t> hex4(std::string_view s, std::size_t i)
{
	std::uint32_t value = 0;
	if (i + 4 > s.size() || std::from_chars(s.data() + i, s.data() + i + 4, value, 16).ptr != s.data() + i + 4)
	{
		return std::nullopt;
	}
	return value;
}

// A raw JSON string's text; empty for anything else.
std::string string_value(std::optional<std::string_view> raw)
{
	std::string out;
	if (!raw || raw->size() < 2 || raw->front() != '"')
	{
		return out;
	}
	const std::string_view in = raw->substr(1, raw->size() - 2);
	for (std::size_t i = 0; i < in.size(); ++i)
	{
		if (in[i] != '\\')
		{
			out.push_back(in[i]);
			continue;
		}
		if (++i >= in.size())
		{
			break;
		}
		switch (in[i])
		{
			case 'b':
				out.push_back('\b');
				break;
			case 'f':
				out.push_back('\f');
				break;
			case 'n':
				out.push_back('\n');
				break;
			case 'r':
				out.push_back('\r');
				break;
			case 't':
				out.push_back('\t');
				break;
			case 'u':
			{
				std::optional<std::uint32_t> cp = hex4(in, i + 1);
				if (!cp)
				{
					return out;
				}
				i += 4;
				if (*cp >= 0xD800 && *cp < 0xDC00 && i + 2 < in.size() && in[i + 1] == '\\' && in[i + 2] == 'u')
				{
					const std::optional<std::uint32_t> low = hex4(in, i + 3);
					if (low && *low >= 0xDC00 && *low < 0xE000)
					{
						cp = 0x10000 + ((*cp - 0xD800) << 10) + (*low - 0xDC00);
						i += 6;
					}
				}
				append_utf8(out, *cp);
				break;
			}
			default:
				out.push_back(in[i]);
				break;
		}
	}
	return out;
}

std::optional<std::int64_t> int_value(std::optional<std::string_view> raw)
{
	std::int64_t value = 0;
	if (!raw || std::from_chars(raw->data(), raw->data() + raw->size(), value).ptr != raw->data() + raw->size())
	{
		return std::nullopt;
	}
	return value;
}

} // namespace

std::string encode_frame(Opcode opcode, std::string_view json)
{
	std::string out;
	out.reserve(header_size + json.size());
	append_le32(out, static_cast<std::uint32_t>(opcode));
	append_le32(out, static_cast<std::uint32_t>(json.size()));
	out.append(json);
	return out;
}

Decoded decode_frame(std::string_view bytes)
{
	if (bytes.size() < header_size)
	{
		return {};
	}
	const std::uint32_t opcode = read_le32(bytes);
	const std::uint32_t length = read_le32(bytes.substr(4));
	if (opcode > static_cast<std::uint32_t>(Opcode::pong) || length > max_frame)
	{
		return { .result = Decoded::Result::invalid, .frame = {}, .size = 0 };
	}
	if (bytes.size() - header_size < length)
	{
		return {};
	}
	return {
		.result = Decoded::Result::frame,
		.frame = { .opcode = static_cast<Opcode>(opcode), .json = std::string(bytes.substr(header_size, length)) },
		.size = header_size + length,
	};
}

std::string escape_json(std::string_view text)
{
	std::string out;
	out.reserve(text.size());
	for (const char c : text)
	{
		switch (c)
		{
			case '"':
				out += "\\\"";
				break;
			case '\\':
				out += "\\\\";
				break;
			case '\n':
				out += "\\n";
				break;
			case '\r':
				out += "\\r";
				break;
			case '\t':
				out += "\\t";
				break;
			case '\b':
				out += "\\b";
				break;
			case '\f':
				out += "\\f";
				break;
			default:
				if (static_cast<unsigned char>(c) < 0x20)
				{
					out += std::format("\\u{:04x}", static_cast<unsigned>(c));
				}
				else
				{
					out.push_back(c);
				}
				break;
		}
	}
	return out;
}

std::string handshake_json(std::string_view client_id)
{
	return std::format(R"({{"v":1,"client_id":"{}"}})", escape_json(client_id));
}

std::string set_activity_json(std::uint32_t pid, const std::optional<Activity>& activity, std::uint64_t nonce)
{
	std::string args = std::format(R"("pid":{})", pid);
	if (activity)
	{
		std::string fields;
		const auto add = [&fields](std::string_view text)
		{
			if (!fields.empty())
			{
				fields.push_back(',');
			}
			fields += text;
		};
		if (!activity->details.empty())
		{
			add(std::format(R"("details":"{}")", escape_json(activity->details)));
		}
		if (!activity->state.empty())
		{
			add(std::format(R"("state":"{}")", escape_json(activity->state)));
		}
		if (activity->start != 0)
		{
			add(std::format(R"("timestamps":{{"start":{}}})", activity->start));
		}
		if (!activity->party_id.empty())
		{
			add(std::format(R"("party":{{"id":"{}"}})", escape_json(activity->party_id)));
		}
		args += std::format(R"(,"activity":{{{}}})", fields);
	}
	return std::format(R"({{"cmd":"SET_ACTIVITY","args":{{{}}},"nonce":"{}"}})", args, nonce);
}

std::optional<Answer> read_answer(std::string_view json)
{
	const std::size_t begin = skip_space(json, 0);
	if (begin >= json.size() || json[begin] != '{' || skip_value(json, begin) == npos)
	{
		return std::nullopt;
	}
	Answer answer{
		.cmd = string_value(field(json, "cmd")),
		.evt = string_value(field(json, "evt")),
		.code = int_value(field(json, "code")),
		.message = string_value(field(json, "message")),
	};
	if (!answer.code)
	{
		if (const std::optional<std::string_view> data = field(json, "data"))
		{
			answer.code = int_value(field(*data, "code"));
			answer.message = string_value(field(*data, "message"));
		}
	}
	return answer;
}

std::optional<std::optional<Activity>> Outbox::take(Clock::time_point now)
{
	if (m_shown == m_wanted || (m_sends.size() >= burst && now - m_sends.front() < window))
	{
		return std::nullopt;
	}
	m_sends.push_back(now);
	if (m_sends.size() > burst)
	{
		m_sends.pop_front();
	}
	m_shown = m_wanted;
	return m_wanted;
}

std::optional<Outbox::Clock::time_point> Outbox::due(Clock::time_point now) const
{
	if (m_shown == m_wanted)
	{
		return std::nullopt;
	}
	if (m_sends.size() < burst)
	{
		return now;
	}
	return std::max(now, m_sends.front() + window);
}

struct Client::Impl
{
	using Clock = Outbox::Clock;

	Options options;
	HANDLE wake = nullptr; // auto-reset: a new activity
	HANDLE stop = nullptr; // manual-reset
	HANDLE read_event = nullptr; // manual-reset, as overlapped I/O wants
	HANDLE write_event = nullptr;
	std::thread thread;

	std::mutex lock;
	Outbox outbox; // under `lock`

	// The thread's own
	HANDLE pipe = INVALID_HANDLE_VALUE;
	OVERLAPPED read_overlapped{};
	std::array<char, 4096> read_buffer{};
	bool reading = false;
	std::string received;
	bool ready = false; // Discord answered the handshake
	int pipe_index = 0;
	std::uint64_t nonce = 0;
	Clock::time_point next_try{};
	bool absent_logged = false;
	std::set<std::int64_t> logged_codes;

	~Impl()
	{
		for (HANDLE handle : { wake, stop, read_event, write_event })
		{
			if (handle != nullptr)
			{
				CloseHandle(handle);
			}
		}
	}

	void run()
	{
		while (true)
		{
			Clock::time_point now = Clock::now();
			bool wanted = false;
			{
				const std::scoped_lock guard(lock);
				wanted = outbox.wanted().has_value();
			}
			if (!wanted && pipe != INVALID_HANDLE_VALUE)
			{
				std::optional<std::optional<Activity>> clear;
				if (ready)
				{
					const std::scoped_lock guard(lock);
					clear = outbox.take(now);
				}
				if (clear)
				{
					write(Opcode::frame, set_activity_json(GetCurrentProcessId(), std::nullopt, ++nonce));
				}
				// Discord also clears the activity of a link that closes, so a clear still waiting for a slot is
				// not needed.
				close();
			}
			if (wanted && pipe == INVALID_HANDLE_VALUE && now >= next_try && !open())
			{
				next_try = now + options.retry;
			}
			std::optional<Clock::time_point> due;
			if (ready)
			{
				std::optional<std::optional<Activity>> send;
				{
					const std::scoped_lock guard(lock);
					send = outbox.take(now);
					due = outbox.due(now);
				}
				if (send && !write(Opcode::frame, set_activity_json(GetCurrentProcessId(), *send, ++nonce)))
				{
					lose("the activity could not be sent");
					due.reset();
				}
			}
			if (wanted && pipe == INVALID_HANDLE_VALUE)
			{
				due = due ? std::min(*due, next_try) : next_try;
			}

			DWORD wait = INFINITE;
			if (due)
			{
				now = Clock::now();
				const auto left = std::chrono::ceil<std::chrono::milliseconds>(*due - now).count();
				wait = left <= 0 ? 0 : static_cast<DWORD>(left);
			}
			std::array<HANDLE, 3> handles{ stop, wake, read_event };
			const DWORD count = reading ? 3 : 2;
			const DWORD signalled = WaitForMultipleObjects(count, handles.data(), FALSE, wait);
			if (signalled == WAIT_OBJECT_0)
			{
				break;
			}
			if (signalled == WAIT_OBJECT_0 + 2)
			{
				complete_read();
			}
		}
		close();
	}

	bool open()
	{
		for (int index = 0; index < 10; ++index)
		{
			const std::wstring name = options.pipe_prefix + std::to_wstring(index);
			const HANDLE handle = CreateFileW(
				name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
			if (handle == INVALID_HANDLE_VALUE)
			{
				continue;
			}
			pipe = handle;
			ready = false;
			received.clear();
			{
				const std::scoped_lock guard(lock);
				outbox.reset();
			}
			if (!write(Opcode::handshake, handshake_json(options.client_id)))
			{
				lose("the handshake could not be sent");
				return false;
			}
			absent_logged = false;
			pipe_index = index;
			start_read();
			return pipe != INVALID_HANDLE_VALUE;
		}
		if (!absent_logged)
		{
			absent_logged = true;
			core::log::info("discord: not running; trying again every {} s",
				std::chrono::duration_cast<std::chrono::seconds>(options.retry).count());
		}
		return false;
	}

	void close()
	{
		if (pipe == INVALID_HANDLE_VALUE)
		{
			return;
		}
		if (reading)
		{
			CancelIoEx(pipe, &read_overlapped);
			DWORD ignored = 0;
			GetOverlappedResult(pipe, &read_overlapped, &ignored, TRUE);
			reading = false;
		}
		CloseHandle(pipe);
		pipe = INVALID_HANDLE_VALUE;
		ready = false;
		received.clear();
		const std::scoped_lock guard(lock);
		outbox.reset();
	}

	void lose(std::string_view reason)
	{
		// Only a link Discord accepted: one it refuses is logged once by its close frame, not at every try.
		if (ready)
		{
			core::log::info("discord: the link closed ({})", reason);
		}
		close();
		next_try = Clock::now() + options.retry;
	}

	// Waits for the write to finish, or for the client to stop.
	bool write(Opcode opcode, std::string_view json)
	{
		const std::string frame = encode_frame(opcode, json);
		OVERLAPPED overlapped{};
		overlapped.hEvent = write_event;
		if (!WriteFile(pipe, frame.data(), static_cast<DWORD>(frame.size()), nullptr, &overlapped)
			&& GetLastError() != ERROR_IO_PENDING)
		{
			return false;
		}
		const std::array<HANDLE, 2> handles{ write_event, stop };
		DWORD written = 0;
		if (WaitForMultipleObjects(2, handles.data(), FALSE, INFINITE) != WAIT_OBJECT_0)
		{
			CancelIoEx(pipe, &overlapped);
			GetOverlappedResult(pipe, &overlapped, &written, TRUE);
			return false;
		}
		return GetOverlappedResult(pipe, &overlapped, &written, FALSE) && written == frame.size();
	}

	void start_read()
	{
		read_overlapped = {};
		read_overlapped.hEvent = read_event;
		if (!ReadFile(pipe, read_buffer.data(), static_cast<DWORD>(read_buffer.size()), nullptr, &read_overlapped)
			&& GetLastError() != ERROR_IO_PENDING)
		{
			lose("Discord closed it");
			return;
		}
		reading = true;
	}

	void complete_read()
	{
		reading = false;
		DWORD read = 0;
		if (!GetOverlappedResult(pipe, &read_overlapped, &read, FALSE))
		{
			lose("Discord closed it");
			return;
		}
		received.append(read_buffer.data(), read);
		while (pipe != INVALID_HANDLE_VALUE)
		{
			const Decoded decoded = decode_frame(received);
			if (decoded.result == Decoded::Result::partial)
			{
				break;
			}
			if (decoded.result == Decoded::Result::invalid)
			{
				lose("a frame Discord sent is not one");
				return;
			}
			received.erase(0, decoded.size);
			handle(decoded.frame);
		}
		if (pipe != INVALID_HANDLE_VALUE)
		{
			start_read();
		}
	}

	void handle(const Frame& frame)
	{
		switch (frame.opcode)
		{
			case Opcode::frame:
			{
				const std::optional<Answer> answer = read_answer(frame.json);
				if (!answer)
				{
					return;
				}
				if (answer->cmd == "DISPATCH" && answer->evt == "READY")
				{
					ready = true;
					core::log::info("discord: connected through pipe {}", pipe_index);
				}
				else if (answer->evt == "ERROR")
				{
					log_once(std::format("{} refused", answer->cmd), *answer);
				}
				return;
			}
			case Opcode::close:
			{
				if (const std::optional<Answer> answer = read_answer(frame.json))
				{
					log_once("closed the link", *answer);
				}
				close();
				next_try = Clock::now() + options.retry;
				return;
			}
			case Opcode::ping:
				if (!write(Opcode::pong, frame.json))
				{
					lose("a pong could not be sent");
				}
				return;
			case Opcode::handshake:
			case Opcode::pong:
				return;
		}
	}

	void log_once(std::string_view what, const Answer& answer)
	{
		const std::int64_t code = answer.code.value_or(0);
		if (logged_codes.insert(code).second)
		{
			core::log::warn("discord: {}: {} (code {})", what, answer.message, code);
		}
	}
};

std::expected<std::unique_ptr<Client>, std::string> Client::create(Options options)
{
	auto impl = std::make_unique<Impl>();
	impl->options = std::move(options);
	impl->wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	impl->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	impl->read_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	impl->write_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (impl->wake == nullptr || impl->stop == nullptr || impl->read_event == nullptr || impl->write_event == nullptr)
	{
		return std::unexpected(std::format("cannot create the Discord thread's events (error {})", GetLastError()));
	}
	Impl* const raw = impl.get();
	try
	{
		raw->thread = std::thread(
			[raw]
			{
				SetThreadDescription(GetCurrentThread(), L"E33 Discord");
				raw->run();
			});
	}
	catch (const std::system_error& error)
	{
		return std::unexpected(std::format("cannot start the Discord thread: {}", error.what()));
	}
	return std::unique_ptr<Client>(new Client(std::move(impl)));
}

Client::Client(std::unique_ptr<Impl> impl) : m_impl(std::move(impl))
{}

Client::~Client()
{
	SetEvent(m_impl->stop);
	if (m_impl->thread.joinable())
	{
		m_impl->thread.join();
	}
}

void Client::set(std::optional<Activity> activity)
{
	{
		const std::scoped_lock guard(m_impl->lock);
		m_impl->outbox.want(std::move(activity));
	}
	SetEvent(m_impl->wake);
}

} // namespace e33::net::discord
