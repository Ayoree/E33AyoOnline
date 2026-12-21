#include "roster_adapter.hpp"

#include "ue_access.hpp"

#include <e33/ue/frame.hpp>
#include <e33/ue/memory.hpp>
#include <e33/ue/values.hpp>

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <utility>

namespace e33::game
{

namespace
{

using access::warn_once;
using ue::UObject;

constexpr std::wstring_view manager_class
	= L"/Game/jRPGTemplate/Blueprints/Components/AC_jRPG_CharactersManager.AC_jRPG_CharactersManager_C";
constexpr std::wstring_view instance_class
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_GI_Custom.BP_jRPG_GI_Custom_C";
constexpr std::wstring_view controller_class
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_Controller_World.BP_jRPG_Controller_World_C";
constexpr std::wstring_view dialogue_class = L"/Game/Gameplay/DialogueSystem/BP_Dialogue.BP_Dialogue_C";
constexpr std::wstring_view companion_action_class
	= L"/Game/Gameplay/GameActionsSystem/Companions/"
	  L"BP_GameActionInstance_RemoveExternalCompanion.BP_GameActionInstance_RemoveExternalCompanion_C";
constexpr std::wstring_view join_writer = L"AddNewCharacterToCollection";

struct Hooked
{
	std::wstring_view klass;
	std::wstring_view function;
};

// The roster's writers in play but the join, whose hook also reads its state, and the party removal, which starts its
// span as one
constexpr std::wstring_view removal_writer = L"RemoveCharacterFromParty";
constexpr std::array writers{
	Hooked{ manager_class, L"RemoveCharacterFromCollection" },
	Hooked{ manager_class, L"AddCharacterToParty" },
	Hooked{ manager_class, L"SetParty" },
	Hooked{ manager_class, L"ReplaceCharacterInParty" },
	Hooked{ manager_class, L"SetCharacterExclusions" },
	Hooked{ manager_class, L"SetCharacterHP" },
	Hooked{ manager_class, L"RestoreHP" },
	Hooked{ instance_class, L"SetBattleParty" },
	// Both write the GameInstance's array themselves: the dialogue its PreviousParty back, the action an
	// Array_RemoveItem
	Hooked{ dialogue_class, L"RestoreBattleParty" },
	Hooked{ companion_action_class, L"ExecuteGameAction" },
};

// World heals already update health on every machine
constexpr std::array heals{
	Hooked{ manager_class, L"FullHealAllCharacters" },
	Hooked{ controller_class, L"HealParty" },
};

std::wstring hook_path(std::wstring_view klass, std::wstring_view function)
{
	return std::wstring(klass) + L":" + std::wstring(function);
}

ue::ArrayHeader array_at(const void* base, std::uint32_t offset)
{
	ue::ArrayHeader array;
	std::memcpy(&array, static_cast<const std::byte*>(base) + offset, sizeof(array));
	return array;
}

bool is_array_of_names(const ue::reflection::Property& property)
{
	return property.class_name == L"ArrayProperty"
		   && ue::reflection::type_matches(ue::reflection::array_inner(property), ue::type_spec<ue::FName>());
}

} // namespace

RosterAdapter::RosterAdapter(GameAdapter& game) : m_game(game)
{}

void RosterAdapter::add_hooks(const AddHook& add)
{
	const auto started = [this](ue::Call&)
	{
		m_roster->writer_started();
	};
	const auto ended = [this](ue::Call&)
	{
		m_roster->writer_ended();
	};
	for (const Hooked& writer : writers)
	{
		add(hook_path(writer.klass, writer.function), started, ended);
	}
	add(
		hook_path(manager_class, join_writer),
		[this](ue::Call& call)
		{
			m_roster->writer_started();
			joining(call);
		},
		ended);
	add(
		hook_path(manager_class, removal_writer),
		[this](ue::Call&)
		{
			m_roster->writer_started(RosterState::Writer::party_removal);
		},
		ended);
	for (const Hooked& heal : heals)
	{
		add(
			hook_path(heal.klass, heal.function),
			[this](ue::Call&)
			{
				m_roster->heal_started();
			},
			[this](ue::Call&)
			{
				m_roster->heal_ended();
			});
	}
}

void RosterAdapter::joining(const ue::Call& call)
{
	const ue::reflection::Property state
		= ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(call.function()), L"CharacterSaveState");
	const ue::reflection::Property id
		= ue::reflection::find_property_prefix(ue::reflection::struct_of(state), L"CharacterHardcodedName_");
	const auto* value = static_cast<const std::byte*>(call.param_address(L"CharacterSaveState"));
	if (value == nullptr || !ue::reflection::type_matches(id, ue::type_spec<ue::FName>()))
	{
		warn_once("roster: AddNewCharacterToCollection's CharacterSaveState is not laid out as expected");
		return;
	}
	auto bytes = ue::values::encode(state, value);
	if (!bytes)
	{
		warn_once("roster: a joining character's state: " + bytes.error());
		return;
	}
	ue::FName character;
	std::memcpy(&character, value + id.offset, sizeof(character));
	m_roster->member_joining(text_of(character), std::move(*bytes));
}

const RosterAdapter::Containers* RosterAdapter::containers()
{
	if (m_containers)
	{
		return &*m_containers;
	}
	const UObject* instance = m_game.game_instance();
	if (instance == nullptr)
	{
		return nullptr;
	}
	const ue::UStruct* owner = access::struct_of(instance);
	auto collection = ue::maps::Map::of<UObject*>(ue::reflection::find_property(owner, L"CharactersCollection"));
	const ue::reflection::Property party = ue::reflection::find_property(owner, L"CurrentParty");
	const ue::reflection::Property slot
		= party.class_name == L"ArrayProperty" ? ue::reflection::array_inner(party) : ue::reflection::Property{};
	const ue::reflection::Property member
		= ue::reflection::find_property_prefix(ue::reflection::struct_of(slot), L"CharacterHardcodedName_");
	const ue::reflection::Property companions = ue::reflection::find_property(owner, L"ExternalCompanions");
	if (!collection)
	{
		warn_once("roster: " + collection.error());
		return nullptr;
	}
	if (!ue::reflection::type_matches(member, ue::type_spec<ue::FName>()) || !is_array_of_names(companions))
	{
		warn_once("roster: the GameInstance's CurrentParty or ExternalCompanions are not laid out as expected");
		return nullptr;
	}
	m_containers.emplace(Containers{ .collection = std::move(*collection),
		.party = party.offset,
		.slot_size = static_cast<std::uint32_t>(slot.element_size),
		.slot_name = member.offset,
		.companions = companions.offset });
	return &*m_containers;
}

UObject* RosterAdapter::manager()
{
	return m_reflected.object_field(m_game.world_controller(), L"AC_jRPG_CharactersManager");
}

std::optional<CharacterRoster> RosterAdapter::read()
{
	const UObject* instance = m_game.game_instance();
	const Containers* found = instance != nullptr ? containers() : nullptr;
	if (found == nullptr)
	{
		return std::nullopt;
	}
	CharacterRoster roster;
	for (const auto& [id, value] : found->collection.pairs(instance))
	{
		CharacterRoster::Member member{ .name = text_of(id) };
		if (const UObject* data = *static_cast<UObject* const*>(value);
			data != nullptr && !ue::objects::is_garbage(data))
		{
			member.excluded = m_reflected.read_bool(data, L"IsExcluded").value_or(false);
			member.hp = m_reflected.read<double>(data, L"CurrentHP").value_or(0);
		}
		roster.members.push_back(std::move(member));
	}
	const ue::ArrayHeader party = array_at(instance, found->party);
	for (std::int32_t i = 0; party.data != nullptr && i < party.num; ++i)
	{
		ue::FName slot;
		std::memcpy(&slot,
			static_cast<const std::byte*>(party.data) + static_cast<std::size_t>(i) * found->slot_size
				+ found->slot_name,
			sizeof(slot));
		roster.party.push_back(text_of(slot));
	}
	const ue::ArrayHeader companions = array_at(instance, found->companions);
	const auto* names = static_cast<const ue::FName*>(companions.data);
	for (std::int32_t i = 0; names != nullptr && i < companions.num; ++i)
	{
		roster.companions.push_back(text_of(names[i]));
	}
	return roster;
}

bool RosterAdapter::ready()
{
	return manager() != nullptr;
}

std::optional<std::string> RosterAdapter::toggle_takes_out(const ue::Call& call)
{
	const UObject* hovered = m_reflected.object_field(call.object(), L"HoveredCharacterData");
	const auto id = hovered != nullptr ? m_reflected.read<ue::FName>(hovered, L"HardcodedNameID") : std::nullopt;
	const std::optional<CharacterRoster> roster = id ? read() : std::nullopt;
	if (!roster)
	{
		return std::nullopt;
	}
	std::string character = text_of(*id);
	if (!game::toggle_takes_out(*roster, character))
	{
		return std::nullopt;
	}
	return character;
}

bool RosterAdapter::write(const RosterWrite& write)
{
	switch (write.kind)
	{
		case RosterKind::member:
			return write.in ? join(write) : leave(write.name);
		case RosterKind::party:
		{
			UObject* instance = m_game.game_instance();
			const auto party = names(write.names);
			ue::Frame* set = m_reflected.frame(instance, L"SetBattleParty");
			if (!party || set == nullptr)
			{
				return false;
			}
			set->set_names(L"CharacterHardcodedName", *party);
			return call(set, instance);
		}
		case RosterKind::exclusion:
		{
			UObject* characters = manager();
			const std::optional<ue::FName> character = name(write.name);
			ue::Frame* exclusions = m_reflected.frame(characters, L"SetCharacterExclusions");
			if (!character || exclusions == nullptr)
			{
				return false;
			}
			const std::span<const ue::FName> one(&*character, 1);
			exclusions->set_names(L"CharactersToExclude", write.in ? one : std::span<const ue::FName>{})
				.set_names(L"CharactersToInclude", write.in ? std::span<const ue::FName>{} : one);
			return call(exclusions, characters);
		}
		case RosterKind::health:
		{
			UObject* characters = manager();
			const std::optional<ue::FName> character = name(write.name);
			ue::Frame* set = m_reflected.frame(characters, L"SetCharacterHP");
			if (!character || set == nullptr)
			{
				return false;
			}
			set->set<ue::FName>(L"CharacterHardcodedName", *character).set<double>(L"Value", write.hp);
			return call(set, characters);
		}
		case RosterKind::companions:
			return write_companions(write.names);
	}
	return false;
}

bool RosterAdapter::join(const RosterWrite& write)
{
	UObject* characters = manager();
	if (characters == nullptr)
	{
		return false;
	}
	// A frame of its own: a frame keeps its first error, and a state that does not decode fails this join alone
	auto add = ue::Frame::resolve(ue::objects::class_of(characters), join_writer);
	if (!add)
	{
		warn_once("roster: " + add.error());
		return false;
	}
	add->set_decoded(L"CharacterSaveState", write.state,
		[this](std::wstring_view text)
		{
			return m_reflected.name(std::wstring(text));
		});
	if (const auto called = add->invoke(characters); !called)
	{
		core::log::warn("roster: {} could not join here: {}", write.name, called.error());
		return false;
	}
	return true;
}

bool RosterAdapter::leave(const std::string& character)
{
	const UObject* instance = m_game.game_instance();
	const Containers* found = instance != nullptr ? containers() : nullptr;
	const std::optional<ue::FName> id = found != nullptr ? name(character) : std::nullopt;
	void* data = id ? found->collection.find(instance, *id) : nullptr;
	UObject* characters = manager();
	ue::Frame* remove = m_reflected.frame(characters, L"RemoveCharacterFromCollection");
	if (data == nullptr || remove == nullptr)
	{
		return false;
	}
	remove->set<UObject*>(L"CharacterData", *static_cast<UObject**>(data));
	return call(remove, characters);
}

bool RosterAdapter::write_companions(const std::vector<std::string>& companions)
{
	UObject* instance = m_game.game_instance();
	const Containers* found = instance != nullptr ? containers() : nullptr;
	const auto ids = found != nullptr ? names(companions) : std::nullopt;
	if (!ids)
	{
		return false;
	}
	// No writer exists (the game action removes in place): a new array on the engine heap for the old one
	void* data = nullptr;
	if (!ids->empty())
	{
		data = ue::memory::alloc(ids->size() * sizeof(ue::FName));
		if (data == nullptr)
		{
			warn_once("roster: no engine memory for the external companions");
			return false;
		}
		std::memcpy(data, ids->data(), ids->size() * sizeof(ue::FName));
	}
	auto* header = reinterpret_cast<ue::ArrayHeader*>(reinterpret_cast<std::byte*>(instance) + found->companions);
	ue::memory::free(header->data);
	const auto count = static_cast<std::int32_t>(ids->size());
	*header = { .data = data, .num = count, .max = count };
	return true;
}

bool RosterAdapter::call(ue::Frame* frame, UObject* object)
{
	if (const auto called = frame->invoke(object); !called)
	{
		warn_once("roster: " + called.error());
		return false;
	}
	return true;
}

std::optional<ue::FName> RosterAdapter::name(const std::string& text)
{
	return m_reflected.name(core::text::to_wide(text));
}

std::optional<std::vector<ue::FName>> RosterAdapter::names(const std::vector<std::string>& texts)
{
	std::vector<ue::FName> out;
	for (const std::string& text : texts)
	{
		const std::optional<ue::FName> id = name(text);
		if (!id)
		{
			return std::nullopt;
		}
		out.push_back(*id);
	}
	return out;
}

std::string RosterAdapter::text_of(ue::FName name)
{
	const std::wstring text = ue::names::to_string(name);
	m_reflected.remember_name(text, name);
	return core::text::to_utf8(text);
}

} // namespace e33::game
