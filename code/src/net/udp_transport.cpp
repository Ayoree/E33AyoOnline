#include "udp_transport.hpp"

#include <e33/net/session.hpp>

#include <winsock2.h>
#include <ws2tcpip.h>

#include <iphlpapi.h>
#include <mswsock.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <vector>

namespace e33::net
{

namespace
{

bool winsock_ready() noexcept
{
	// WSACleanup is never called: the process exit cleans up, and the network thread lives until then.
	static const bool ready = []
	{
		WSADATA data{};
		return WSAStartup(MAKEWORD(2, 2), &data) == 0;
	}();
	return ready;
}

sockaddr_in6 to_sockaddr(const Address& address) noexcept
{
	sockaddr_in6 out{};
	out.sin6_family = AF_INET6;
	out.sin6_port = htons(address.port);
	std::memcpy(&out.sin6_addr, address.ip.data(), address.ip.size());
	return out;
}

std::optional<Address> from_sockaddr(const sockaddr* raw) noexcept
{
	Address address;
	if (raw->sa_family == AF_INET6)
	{
		const auto* v6 = reinterpret_cast<const sockaddr_in6*>(raw);
		std::memcpy(address.ip.data(), &v6->sin6_addr, address.ip.size());
		address.port = ntohs(v6->sin6_port);
		return address;
	}
	if (raw->sa_family == AF_INET)
	{
		const auto* v4 = reinterpret_cast<const sockaddr_in*>(raw);
		const auto* b = reinterpret_cast<const std::uint8_t*>(&v4->sin_addr);
		return Address::v4(b[0], b[1], b[2], b[3], ntohs(v4->sin_port));
	}
	return std::nullopt;
}

class UdpTransport final : public Transport
{
public:
	UdpTransport(SOCKET socket, WSAEVENT event, std::uint16_t port) noexcept
		: m_socket(socket), m_event(event), m_port(port)
	{}

	~UdpTransport() override
	{
		closesocket(m_socket);
		WSACloseEvent(m_event);
	}

	void send(const Address& to, std::span<const std::byte> data) override
	{
		const sockaddr_in6 target = to_sockaddr(to);
		sendto(m_socket, reinterpret_cast<const char*>(data.data()), static_cast<int>(data.size()), 0,
			reinterpret_cast<const sockaddr*>(&target), sizeof(target));
	}

	void receive(std::uint64_t now, DatagramSink sink) override
	{
		// Reset first, then drain: a datagram arriving after the last WSAEWOULDBLOCK signals the event again.
		WSAResetEvent(m_event);
		std::array<char, 2048> buffer;
		while (true)
		{
			sockaddr_storage from{};
			int from_size = sizeof(from);
			const int received = recvfrom(m_socket, buffer.data(), static_cast<int>(buffer.size()), 0,
				reinterpret_cast<sockaddr*>(&from), &from_size);
			if (received == SOCKET_ERROR)
			{
				const int error = WSAGetLastError();
				if (error == WSAEMSGSIZE || error == WSAECONNRESET)
				{
					continue; // a datagram too large for us, or a stray ICMP report
				}
				break;
			}
			if (const auto address = from_sockaddr(reinterpret_cast<const sockaddr*>(&from)))
			{
				sink(*address, std::as_bytes(std::span(buffer.data(), static_cast<std::size_t>(received))), now);
			}
		}
	}

	[[nodiscard]] void* wait_handle() const noexcept override
	{
		return m_event;
	}

	[[nodiscard]] std::uint16_t local_port() const noexcept override
	{
		return m_port;
	}

private:
	SOCKET m_socket;
	WSAEVENT m_event;
	std::uint16_t m_port;
};

std::string bind_error_text(int error, std::uint16_t port)
{
	switch (error)
	{
		case WSAEADDRINUSE:
			return std::format("UDP port {} is already in use", port);
		case WSAEACCES:
			return std::format("UDP port {} is not allowed (access denied)", port);
		default:
			return std::format("cannot bind UDP port {} (Winsock error {})", port, error);
	}
}

class DnsResolver final : public Resolver
{
public:
	~DnsResolver() override
	{
		cancel();
		// The abandoned requests' memory must outlive their completion; at worst it is left to the process exit.
		for (auto& request : m_abandoned)
		{
			if (WaitForSingleObject(request->overlapped.hEvent, 0) == WAIT_OBJECT_0)
			{
				release(*request);
			}
			else
			{
				static_cast<void>(request.release());
			}
		}
	}

	void start(const std::string& host, std::uint16_t port) override
	{
		cancel();
		reap();
		auto request = std::make_unique<Request>();
		request->port = port;
		request->overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		ADDRINFOEXW hints{};
		hints.ai_family = AF_UNSPEC;
		hints.ai_socktype = SOCK_DGRAM;
		hints.ai_protocol = IPPROTO_UDP;
		const std::wstring name = widen(host);
		const INT result = GetAddrInfoExW(name.c_str(), nullptr, NS_DNS, nullptr, &hints, &request->result, nullptr,
			&request->overlapped, nullptr, &request->cancel);
		if (result != WSA_IO_PENDING)
		{
			request->immediate = true;
			request->immediate_error = result;
			SetEvent(request->overlapped.hEvent);
		}
		m_current = std::move(request);
	}

	void cancel() override
	{
		if (!m_current)
		{
			return;
		}
		if (!m_current->immediate)
		{
			GetAddrInfoExCancel(&m_current->cancel);
		}
		m_abandoned.push_back(std::move(m_current));
	}

	[[nodiscard]] std::optional<std::expected<Address, std::string>> poll() override
	{
		reap();
		if (!m_current || WaitForSingleObject(m_current->overlapped.hEvent, 0) != WAIT_OBJECT_0)
		{
			return std::nullopt;
		}
		const INT error
			= m_current->immediate ? m_current->immediate_error : GetAddrInfoExOverlappedResult(&m_current->overlapped);
		std::expected<Address, std::string> outcome = std::unexpected(std::format("name lookup failed ({})", error));
		if (error == 0)
		{
			outcome = std::unexpected(std::string("the name has no IP address"));
			for (const ADDRINFOEXW* info = m_current->result; info != nullptr; info = info->ai_next)
			{
				if (auto address = from_sockaddr(info->ai_addr))
				{
					address->port = m_current->port;
					outcome = *address;
					break;
				}
			}
		}
		release(*m_current);
		m_current.reset();
		return outcome;
	}

	[[nodiscard]] void* wait_handle() const noexcept override
	{
		return m_current ? m_current->overlapped.hEvent : nullptr;
	}

private:
	struct Request
	{
		OVERLAPPED overlapped{};
		ADDRINFOEXW* result = nullptr;
		HANDLE cancel = nullptr;
		std::uint16_t port = 0;
		bool immediate = false;
		INT immediate_error = 0;
	};

	static std::wstring widen(const std::string& text)
	{
		std::wstring out(text.size(), L'\0');
		const int size = MultiByteToWideChar(
			CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()));
		out.resize(static_cast<std::size_t>(std::max(size, 0)));
		return out;
	}

	static void release(Request& request) noexcept
	{
		if (request.result != nullptr)
		{
			FreeAddrInfoExW(request.result);
			request.result = nullptr;
		}
		CloseHandle(request.overlapped.hEvent);
	}

	// Frees the cancelled requests that have completed.
	void reap()
	{
		std::erase_if(m_abandoned,
			[](const std::unique_ptr<Request>& request)
			{
				if (WaitForSingleObject(request->overlapped.hEvent, 0) != WAIT_OBJECT_0)
				{
					return false;
				}
				if (!request->immediate)
				{
					GetAddrInfoExOverlappedResult(&request->overlapped);
				}
				release(*request);
				return true;
			});
	}

	std::unique_ptr<Request> m_current;
	std::vector<std::unique_ptr<Request>> m_abandoned;
};

} // namespace

std::expected<std::unique_ptr<Transport>, std::string> open_udp(std::uint16_t port)
{
	if (!winsock_ready())
	{
		return std::unexpected(std::string("Winsock is not available"));
	}
	const SOCKET socket = WSASocketW(AF_INET6, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT);
	if (socket == INVALID_SOCKET)
	{
		return std::unexpected(std::format("cannot create a UDP socket (Winsock error {})", WSAGetLastError()));
	}
	const auto fail = [&](std::string message) -> std::expected<std::unique_ptr<Transport>, std::string>
	{
		closesocket(socket);
		return std::unexpected(std::move(message));
	};

	DWORD v6_only = 0;
	setsockopt(socket, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&v6_only), sizeof(v6_only));
	if (port != 0)
	{
		// A second host on the same port must fail instead of sharing it.
		BOOL exclusive = TRUE;
		setsockopt(
			socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
	}
	sockaddr_in6 local{};
	local.sin6_family = AF_INET6;
	local.sin6_addr = in6addr_any;
	local.sin6_port = htons(port);
	if (bind(socket, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR)
	{
		return fail(bind_error_text(WSAGetLastError(), port));
	}

	// Without this an ICMP "port unreachable" makes the next recvfrom fail with WSAECONNRESET.
	BOOL report_resets = FALSE;
	DWORD returned = 0;
	WSAIoctl(socket, SIO_UDP_CONNRESET, &report_resets, sizeof(report_resets), nullptr, 0, &returned, nullptr, nullptr);

	int buffer_size = 1024 * 1024;
	setsockopt(socket, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buffer_size), sizeof(buffer_size));
	setsockopt(socket, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&buffer_size), sizeof(buffer_size));

	const WSAEVENT event = WSACreateEvent();
	if (event == WSA_INVALID_EVENT || WSAEventSelect(socket, event, FD_READ) == SOCKET_ERROR)
	{
		if (event != WSA_INVALID_EVENT)
		{
			WSACloseEvent(event);
		}
		return fail(std::format("cannot watch the UDP socket (Winsock error {})", WSAGetLastError()));
	}

	sockaddr_in6 bound{};
	int bound_size = sizeof(bound);
	getsockname(socket, reinterpret_cast<sockaddr*>(&bound), &bound_size);
	return std::make_unique<UdpTransport>(socket, event, ntohs(bound.sin6_port));
}

std::unique_ptr<Resolver> make_dns_resolver()
{
	winsock_ready();
	return std::make_unique<DnsResolver>();
}

std::vector<Address> local_addresses()
{
	std::vector<Address> out;
	ULONG size = 16 * 1024;
	std::vector<std::byte> buffer;
	ULONG result = ERROR_BUFFER_OVERFLOW;
	for (int attempt = 0; attempt < 3 && result == ERROR_BUFFER_OVERFLOW; ++attempt)
	{
		buffer.resize(size);
		result = GetAdaptersAddresses(AF_UNSPEC,
			GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
			reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
	}
	if (result != NO_ERROR)
	{
		return out;
	}
	for (auto* adapter = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(buffer.data()); adapter != nullptr;
		adapter = adapter->Next)
	{
		if (adapter->OperStatus != IfOperStatusUp || adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
		{
			continue;
		}
		for (const IP_ADAPTER_UNICAST_ADDRESS* unicast = adapter->FirstUnicastAddress; unicast != nullptr;
			unicast = unicast->Next)
		{
			const auto address = from_sockaddr(unicast->Address.lpSockaddr);
			if (!address)
			{
				continue;
			}
			const bool v4_link_local = address->is_v4() && address->ip[12] == 169 && address->ip[13] == 254;
			const bool v6_link_local = !address->is_v4() && address->ip[0] == 0xFE && (address->ip[1] & 0xC0) == 0x80;
			if (!v4_link_local && !v6_link_local)
			{
				out.push_back(*address);
			}
		}
	}
	std::ranges::stable_partition(out, &Address::is_v4);
	return out;
}

} // namespace e33::net
