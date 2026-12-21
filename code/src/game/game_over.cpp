#include "game_over.hpp"

namespace e33::game
{

GameOverWait::FadeIn GameOverWait::fade_in_ended(bool client_in_game) noexcept
{
	if (!client_in_game || m_begun)
	{
		return { .skip = skips_prompt(client_in_game) };
	}
	m_begun = true;
	m_left = false;
	m_out = false;
	m_replayed = false;
	m_popup = false;
	return { .skip = true, .begins = true };
}

bool GameOverWait::skips_prompt(bool client_in_game) const noexcept
{
	return client_in_game || m_begun;
}

void GameOverWait::replayed() noexcept
{
	m_replayed = true;
}

GameOverWait::Toggle GameOverWait::toggle() noexcept
{
	if (!waiting())
	{
		return Toggle::nothing;
	}
	if (m_popup)
	{
		return Toggle::cancel;
	}
	m_popup = true;
	return Toggle::open;
}

void GameOverWait::popup_gone() noexcept
{
	m_popup = false;
}

bool GameOverWait::answered(std::uint8_t response) noexcept
{
	m_popup = false;
	if (response != 1 || !waiting())
	{
		return false;
	}
	m_left = true;
	return true;
}

bool GameOverWait::left_host_game() noexcept
{
	const bool first = !m_out;
	m_out = true;
	m_left = true;
	return first;
}

void GameOverWait::end() noexcept
{
	*this = {};
}

} // namespace e33::game
