#pragma once

#include "reflected.hpp"

#include <e33/game/pause_menu.hpp>
#include <e33/ue/hooks.hpp>
#include <e33/ue/objects.hpp>

#include <optional>
#include <string_view>
#include <vector>

// The pause menu's entry on the real game: a WBP_BaseButton_C with a WBP_WrappingText_C centred in an Overlay built
// into each WBP_PauseMenu_C at its Construct, brought up to date at each opening and each tick while the menu is
// active, its click bound to the menu's teleport button event, which a pre hook takes for it. Game thread only.
namespace e33::game
{

class PauseMenuAdapter
{
public:
	explicit PauseMenuAdapter(pause_menu::Options options);

	void add_hooks();
	void tick();

private:
	void build(ue::UObject* menu);
	void activated(ue::UObject* menu);
	// Brings the widgets to `entry`, calling them only for what changed since the last time.
	void apply(const pause_menu::Entry& entry);
	[[nodiscard]] ue::UObject* create(ue::UObject* menu, std::wstring_view klass);
	// GameplayStatics' SpawnObject, for a widget that is no user widget.
	[[nodiscard]] ue::UObject* spawn(ue::UObject* outer, std::wstring_view klass);
	bool set_style(ue::UObject* text, std::wstring_view style);
	bool call(ue::Frame* frame, ue::UObject* object);

	pause_menu::Options m_options;
	Reflected m_reflected;
	std::vector<ue::Handle> m_hooks;
	ue::Weak m_menu;
	ue::Weak m_button;
	ue::Weak m_text;
	std::optional<pause_menu::Entry> m_applied; // none: the widgets' state is not known
};

} // namespace e33::game
