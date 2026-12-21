#include "public_ip.hpp"

#include <e33/net/address.hpp>

#include <windows.h>

#include <winhttp.h>

#include <format>
#include <memory>
#include <string>
#include <thread>

namespace e33::net
{

namespace
{

struct CloseInternet
{
	void operator()(HINTERNET handle) const noexcept
	{
		WinHttpCloseHandle(handle);
	}
};
using Internet = std::unique_ptr<void, CloseInternet>;

std::unexpected<std::string> failure()
{
	const DWORD error = GetLastError();
	switch (error)
	{
		case ERROR_WINHTTP_NAME_NOT_RESOLVED:
			// A DNS filter that answers 0.0.0.0 for the name ends here too.
			return std::unexpected(std::string("the name does not resolve; a DNS filter or VPN may block it"));
		case ERROR_WINHTTP_CANNOT_CONNECT:
			return std::unexpected(std::string("cannot connect; a VPN or firewall may block it"));
		case ERROR_WINHTTP_TIMEOUT:
			return std::unexpected(std::string("timeout"));
		case ERROR_WINHTTP_SECURE_FAILURE:
			return std::unexpected(std::string("the secure connection failed"));
		default:
			return std::unexpected(std::format("WinHTTP error {}", error));
	}
}

std::wstring widen(std::string_view ascii)
{
	return std::wstring(ascii.begin(), ascii.end());
}

} // namespace

PublicIpResult fetch_public_ip(std::string_view service)
{
	const Internet session(WinHttpOpen(
		L"E33AyoOnline", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
	if (!session)
	{
		return failure();
	}
	// Per step (resolve, connect, send, receive): half the overall 10 s, so a hung first service leaves the second
	// a chance before the caller gives up.
	constexpr int timeout_ms = 5'000;
	WinHttpSetTimeouts(session.get(), timeout_ms, timeout_ms, timeout_ms, timeout_ms);
	const Internet connection(WinHttpConnect(session.get(), widen(service).c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0));
	if (!connection)
	{
		return failure();
	}
	const Internet request(WinHttpOpenRequest(connection.get(), L"GET", L"/", nullptr, WINHTTP_NO_REFERER,
		WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
	if (!request
		|| !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
		|| !WinHttpReceiveResponse(request.get(), nullptr))
	{
		return failure();
	}
	DWORD status = 0;
	DWORD status_size = sizeof(status);
	if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
			WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX))
	{
		return failure();
	}
	if (status != 200)
	{
		return std::unexpected(std::format("HTTP status {}", status));
	}
	// An IPv4 address is at most 15 characters; anything longer is not the answer we want.
	std::string body;
	char buffer[64];
	DWORD read = 0;
	while (body.size() < 64 && WinHttpReadData(request.get(), buffer, sizeof(buffer), &read) && read > 0)
	{
		body.append(buffer, read);
	}
	if (auto address = parse_public_ip(body))
	{
		return PublicIpAnswer{ std::move(*address), std::string(service) };
	}
	return std::unexpected(std::string("the answer is not an IPv4 address"));
}

void lookup_public_ip(PublicIpDone done)
{
	std::thread(
		[done = std::move(done)]
		{
			std::string reasons;
			for (const std::string_view service : public_ip_services)
			{
				PublicIpResult result = fetch_public_ip(service);
				if (result)
				{
					done(std::move(result));
					return;
				}
				reasons += std::format("{}{}: {}", reasons.empty() ? "" : "; ", service, result.error());
			}
			done(std::unexpected(std::move(reasons)));
		})
		.detach();
}

std::optional<std::string> parse_public_ip(std::string_view body)
{
	const auto first = body.find_first_not_of(" \t\r\n");
	if (first == std::string_view::npos)
	{
		return std::nullopt;
	}
	const auto last = body.find_last_not_of(" \t\r\n");
	const std::string_view text = body.substr(first, last - first + 1);
	const auto address = parse_ip(text, 0);
	if (!address || !address->is_v4())
	{
		return std::nullopt;
	}
	return address->ip_string();
}

} // namespace e33::net
