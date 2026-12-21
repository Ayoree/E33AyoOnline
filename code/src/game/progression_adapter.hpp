#pragma once

#include "avatar_adapter.hpp"
#include "game_adapter.hpp"
#include "progression.hpp"
#include "reflected.hpp"

#include <e33/ue/fname.hpp>
#include <e33/ue/hooks.hpp>
#include <e33/ue/maps.hpp>
#include <e33/ue/objects.hpp>

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The progression's game side: the hooks on the nineteen menu writers, which read the call and hand it to the
// subsystem; a call run again through the same writer on this machine's owner; a customization's look on this machine's
// pawns. Game thread only.
namespace e33::game
{

class ProgressionAdapter final : public ProgressionGame
{
public:
	using AddHook = std::function<void(std::wstring_view path, ue::Pre pre, ue::Post post)>;
	// Whether a menu press that would change the character is refused here.
	using Refuse = std::function<bool(const std::string& character)>;

	ProgressionAdapter(GameAdapter& game, AvatarAdapter& avatars);

	void attach(Progression& progression) noexcept
	{
		m_progression = &progression;
	}
	void add_hooks(const AddHook& add);
	// The menus' presses that change one character: a pre hook on each reads its panel's character and skips the press
	// when `refuse` says so, before the panel writes or spends anything. The pictos panel's answer to taking a picto
	// another character wears, or swapping with it, asks `refuse_taking` about that character and becomes the modal's
	// cancel when refused.
	void add_press_hooks(const AddHook& add, Refuse refuse, Refuse refuse_taking);
	// The skill tree on a character `forbidden` says this player may not change: the game's own read-only page, its
	// rest point line hidden where the read-only is this rule's alone; a node the page refuses then asks `refuse` for
	// the notice.
	void add_view_hooks(const AddHook& add, Refuse forbidden, Refuse refuse);
	// A gear's level raised by loot or a merchant's merge: while `active`, the characters wearing it wear what the new
	// level unlocks, as the game's own upgrade has them do.
	void add_level_hooks(const AddHook& add, std::function<bool()> active);
	// Every character wears what its gear unlocks, as a load of this game would have it.
	void wear_unlocked();

	bool apply(const ProgressionCall& call) override;
	std::vector<std::string> wearers(std::string_view gear) override;

private:
	// The writer's call as the subsystem takes it, read in its pre hook; nullopt when a parameter cannot be read.
	// `data` is the character's data for kinds 1 to 13, null for the others.
	[[nodiscard]] std::optional<ProgressionCall> call_of(
		ProgressionKind kind, const ue::Call& call, const ue::UObject* data);
	// The character's data a call of kinds 1 to 13 acts on: the call's object, or the one whose skill graph it is.
	[[nodiscard]] ue::UObject* data_of(ProgressionKind kind, ue::UObject* object);
	// The object the kind's writer is called on here; null when it is missing.
	[[nodiscard]] ue::UObject* owner_of(const ProgressionCall& call);
	[[nodiscard]] bool set_parameters(ue::Frame& frame, const ProgressionCall& call);
	// The character's look, written by the second call, on this machine's own world character.
	void show_look(const ProgressionCall& call, ue::UObject* data);
	// GI.CharactersCollection: FName -> BP_CharacterData_C*; checked once.
	[[nodiscard]] const ue::maps::Map* collection();
	[[nodiscard]] ue::UObject* character(const std::string& name);
	// Every character's data in the collection.
	[[nodiscard]] std::vector<ue::UObject*> characters();
	// The gear instances the character's data wears (its EquipmentInstancePerSlot).
	[[nodiscard]] std::vector<ue::UObject*> worn(const ue::UObject* data);
	// The character wears what the gear instance unlocks (EquipMissingLuminaPassivesFromItemInstance); each Lumina it
	// takes on is logged.
	void wear_unlocked(ue::UObject* data, ue::UObject* instance);
	[[nodiscard]] std::optional<std::string> character_name(const ue::UObject* data);
	// The other character wearing the picto the pictos panel is equipping (its ProcessedCurrentlyAssignedCharacter).
	[[nodiscard]] std::optional<std::string> wearer_of(const ue::UObject* panel);
	// The skill tree page's character's name; nullopt when it has none.
	[[nodiscard]] std::optional<std::string> tree_character(const ue::UObject* page);
	// Whether the page is read-only by this rule alone: the game's own value is not.
	[[nodiscard]] bool read_only_ours(const ue::UObject* page);
	// The page read-only as the game set it, or for a character `forbidden` names; the game's line hidden when ours.
	void fit_tree(ue::UObject* page, const Refuse& forbidden);
	[[nodiscard]] ue::UObject* gear(const std::string& item);
	[[nodiscard]] ue::UObject* skill(const std::string& path);
	bool call(ue::Frame* frame, ue::UObject* object);
	[[nodiscard]] std::optional<ue::FName> name(const std::string& text);
	// The name as text, kept for name() to give back without a call into the game.
	[[nodiscard]] std::string text_of(ue::FName name);

	GameAdapter& m_game;
	AvatarAdapter& m_avatars;
	Progression* m_progression = nullptr;
	Reflected m_reflected;
	std::optional<ue::maps::Map> m_collection;
	std::optional<ue::maps::Map> m_equipment; // BP_CharacterData_C.EquipmentInstancePerSlot
	// The skill tree page whose read-only value the game last set, and that value (its class default until the game
	// sets one)
	ue::Weak m_tree;
	bool m_tree_read_only = true;
	bool m_fitting = false; // this adapter's own BPI_SetIsReadOnly
};

} // namespace e33::game
