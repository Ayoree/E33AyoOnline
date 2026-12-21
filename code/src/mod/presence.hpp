#pragma once

#include <e33/ui/overlay.hpp>

#include <cstdint>
#include <optional>

namespace e33::net
{
class Session;
} // namespace e33::net

namespace e33::game
{
class Coop;
} // namespace e33::game

// This player's rich presence: built every game tick from the views and handed to the services when it changes.
namespace e33::mod::presence
{

class Tracker
{
public:
	// When the session `session_id` began, in Unix seconds: `now` when the id is first seen, kept while it stays (a
	// client's reconnect keeps it; every new session draws a new one).
	[[nodiscard]] std::int64_t start(std::uint64_t session_id, std::int64_t now) noexcept
	{
		if (!m_session || *m_session != session_id)
		{
			m_session = session_id;
			m_start = now;
		}
		return m_start;
	}
	// Whether `presence` differs from the one last given here; the first call always does.
	[[nodiscard]] bool changed(const std::optional<ui::Presence>& presence)
	{
		if (m_last && *m_last == presence)
		{
			return false;
		}
		m_last = presence;
		return true;
	}

private:
	std::optional<std::uint64_t> m_session;
	std::int64_t m_start = 0;
	std::optional<std::optional<ui::Presence>> m_last;
};

// Adds the game tick that follows the presence. Once.
void install(net::Session& session, game::Coop& coop);

} // namespace e33::mod::presence
