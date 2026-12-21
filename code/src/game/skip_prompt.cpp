#include "skip_prompt.hpp"

#include "game_adapter.hpp"
#include "ue_access.hpp"

#include <e33/ue/frame.hpp>

#include <e33/core/text.hpp>

#include <expected>
#include <utility>

namespace e33::game
{

using ue::UObject;

namespace
{

constexpr std::wstring_view text_library = L"/Script/Engine.KismetTextLibrary";

} // namespace

void SkipPrompt::set(std::string text)
{
	m_text = std::move(text);
}

void SkipPrompt::tick()
{
	if (m_text.empty() && m_shown.empty())
	{
		return;
	}
	UObject* current = prompt();
	if (current != m_prompt.get())
	{
		// The controls are made at each cutscene's start, their prompt with its own label
		m_prompt = current != nullptr ? ue::Weak::from(current) : ue::Weak{};
		m_shown.clear();
	}
	if (current == nullptr || m_shown == m_text)
	{
		return;
	}
	if (m_text.empty())
	{
		// Its own label: the BottomText its construct gave the prompt's text
		if (const auto own = m_reflected.read<ue::TextHeader>(current, L"BottomText");
			own && label(current, ue::Text::copy_of(*own)))
		{
			m_shown.clear();
		}
		return;
	}

	ue::Frame* convert = m_reflected.static_frame(text_library, L"Conv_StringToText");
	if (convert == nullptr)
	{
		return;
	}
	convert->set_string(L"InString", core::text::to_wide(m_text));
	const auto converted = convert->invoke_static();
	const auto made = converted ? convert->get_text(L"ReturnValue") : std::unexpected(converted.error());
	// Released after, so the cached frame keeps no reference to the text
	convert->set_text(L"ReturnValue", {});
	if (!made)
	{
		access::warn_once("notices: the skip prompt's label: " + made.error());
		return;
	}
	if (label(current, *made))
	{
		m_shown = m_text;
	}
}

UObject* SkipPrompt::prompt()
{
	UObject* system = m_reflected.object_field(m_game.world_controller(), L"BP_CinematicSystem");
	UObject* controls = system != nullptr ? m_reflected.object_field(system, L"CurrentCinematicWidget") : nullptr;
	return controls != nullptr ? m_reflected.object_field(controls, L"WBP_GM_PromptGeneric_Skip") : nullptr;
}

bool SkipPrompt::label(UObject* prompt, const ue::Text& text)
{
	ue::Frame* set = m_reflected.frame(prompt, L"SetPromptText");
	if (set == nullptr)
	{
		return false;
	}
	set->set_text(L"Text", text);
	const auto called = set->invoke(prompt);
	set->set_text(L"Text", {});
	if (!called)
	{
		access::warn_once("notices: the skip prompt: " + called.error());
		return false;
	}
	return true;
}

} // namespace e33::game
