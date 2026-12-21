#pragma once

#include "game_adapter.hpp"
#include "reflected.hpp"
#include "roster_state.hpp"

#include <e33/ue/fname.hpp>
#include <e33/ue/hooks.hpp>
#include <e33/ue/maps.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The roster's game side: the hooks on the ten roster writers, a dialogue's restore of its battle party and the game
// action that removes an external companion, each call a span for the subsystem, and on both world heals; the roster
// read from the GameInstance and its character data, and a change applied through the kind's writer. Game thread only.
namespace e33::game
{

class RosterAdapter final : public RosterGame
{
public:
	using AddHook = std::function<void(std::wstring_view path, ue::Pre pre, ue::Post post)>;

	// The team page's toggle pressed: the bound event of its prompt's OnPressed, named by the page's Blueprint after a
	// component since renamed.
	static constexpr std::wstring_view team_toggle_hook
		= L"/Game/UI/Widgets/InGame_Menu/Panel/WBP_GM_TeamOverview3D_Page.WBP_GM_TeamOverview3D_Page_C:"
		  L"BndEvt__WBP_GM_TeamOverview_Page_WBP_GM_PromptGeneric_BackToExploration_1_K2Node_ComponentBoundEvent_0_"
		  L"OnPressed__DelegateSignature";

	explicit RosterAdapter(GameAdapter& game);

	void attach(RosterState& roster) noexcept
	{
		m_roster = &roster;
	}
	void add_hooks(const AddHook& add);

	[[nodiscard]] std::optional<CharacterRoster> read() override;
	[[nodiscard]] bool ready() override;
	bool write(const RosterWrite& write) override;

	// The member a press of the team page's toggle would take out of the party: its hovered character, by
	// game::toggle_takes_out; nullopt for an add or a press the game refuses, or when the page cannot be read.
	[[nodiscard]] std::optional<std::string> toggle_takes_out(const ue::Call& call);

private:
	// The GameInstance's containers the roster reads, checked once.
	struct Containers
	{
		ue::maps::Map collection; // CharactersCollection: FName -> BP_CharacterData_C*
		std::uint32_t party = 0; // CurrentParty: S_jRPG_PartySlot
		std::uint32_t slot_size = 0;
		std::uint32_t slot_name = 0; // the slot's CharacterHardcodedName
		std::uint32_t companions = 0; // ExternalCompanions: FName
	};

	// AddNewCharacterToCollection starts: the member that joins and the state it joins from.
	void joining(const ue::Call& call);
	bool join(const RosterWrite& write);
	bool leave(const std::string& character);
	bool write_companions(const std::vector<std::string>& companions);
	[[nodiscard]] const Containers* containers();
	// The world controller's characters manager; null between maps.
	[[nodiscard]] ue::UObject* manager();
	bool call(ue::Frame* frame, ue::UObject* object);
	[[nodiscard]] std::optional<ue::FName> name(const std::string& text);
	[[nodiscard]] std::optional<std::vector<ue::FName>> names(const std::vector<std::string>& texts);
	// The name as text, kept for name() to give back without a call into the game.
	[[nodiscard]] std::string text_of(ue::FName name);

	GameAdapter& m_game;
	RosterState* m_roster = nullptr;
	Reflected m_reflected;
	std::optional<Containers> m_containers;
};

} // namespace e33::game
