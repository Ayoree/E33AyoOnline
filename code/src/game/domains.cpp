#include "domains.hpp"

#include "gvas_hash.hpp"

#include <e33/net/hash.hpp>

#include <algorithm>
#include <map>
#include <utility>

namespace e33::game
{

namespace
{

struct Entry
{
	std::string_view property;
	Domain domain;
};

constexpr std::array domain_table{
	Entry{ "CurrentParty", Domain::party },
	Entry{ "CharactersCollection", Domain::party },
	Entry{ "ExternalCompanions", Domain::party },
	Entry{ "PassiveEffectsProgressions", Domain::party },
	Entry{ "PassiveEffectsSetCollection", Domain::party },
	Entry{ "EquippedConsumableShards", Domain::party },
	Entry{ "InventoryItems", Domain::inventory },
	Entry{ "Inventory", Domain::inventory },
	Entry{ "Gold", Domain::inventory },
	Entry{ "WeaponProgressions", Domain::inventory },
	Entry{ "MerchantStates", Domain::inventory },
	Entry{ "MapToLoad", Domain::world },
	Entry{ "GPE_States", Domain::world },
	Entry{ "MovingPlatformsStates", Domain::world },
	Entry{ "InteractedObjects", Domain::world },
	Entry{ "TransientInteractedObjects", Domain::world },
	Entry{ "BattledEnemies", Domain::world },
	Entry{ "TransientBattledEnemies", Domain::world },
	Entry{ "EncounteredEnemies", Domain::world },
	Entry{ "LiftsFloor", Domain::world },
	Entry{ "UnlockedSpawnPoints", Domain::world },
	Entry{ "UnlockedMapSections", Domain::world },
	Entry{ "VisitedLevelRowNames", Domain::world },
	Entry{ "ManorGestrals", Domain::world },
	Entry{ "99Gestrals", Domain::world },
	Entry{ "NamedIDsStates", Domain::story },
	Entry{ "QuestStatuses", Domain::story },
	Entry{ "InteractedCinematics", Domain::story },
	Entry{ "InteractedDialogs", Domain::story },
	Entry{ "InteractedDialogues", Domain::story },
	Entry{ "InteractedTutorials", Domain::story },
	Entry{ "SoundNotif", Domain::story },
	Entry{ "Relationship_Level", Domain::story },
	Entry{ "ExplorationProgression", Domain::story },
	Entry{ "BattleTowerSaveData", Domain::story },
	Entry{ "ActivatedChallengeIDs", Domain::story },
	Entry{ "FinishedGameCount", Domain::story },
	Entry{ "GameDifficultyData", Domain::story },
};

// Where the player is and when, presentation, roaming enemies, the record of the DLC given (its items are hashed), the
// character each player walks as, whether it rides Esquie
constexpr std::array<std::string_view, 21> left_out{
	"TimePlayed",
	"SaveDateTime",
	"AreaName",
	"LastTransform",
	"LastWorldMapTransform",
	"SpawnPointTagToLoadAt",
	"ReturnSpawnPointTag",
	"MapToLoadAfterCamp",
	"LastUsedSavePoint",
	"PreviousManorDoorInfo",
	"LastLightingScenario",
	"LastAudioParameters",
	"NotificationPools",
	"FavoritePools",
	"TransientEnemyTransforms",
	"TransientEnemyRoamingPointIndexes",
	"TransientEnemyLastFleePoints",
	"EntitlementData",
	"SaveVersion",
	"CurrentCharacterWorld",
	"IsMountInUse",
};

// Struct fields a load sets afresh, so the host's live value and a client's loaded one differ: a hero's CurrentMP,
// the AP it kept from its last battle, which BP_CharacterData.LoadCharacterState sets to its battle-start count, as
// the next battle's start does
constexpr std::array<std::string_view, 1> reset_on_load{ "CurrentMP_57_41D543664CC0A23407A2D4B4D32029F6" };

// Arrays the save fills from a map's values, in the order of the map's slots: a removal frees a slot the next addition
// takes, so each machine's own history orders them, and a load another
constexpr std::array<std::string_view, 9> any_order{ "WeaponProgressions", "UnlockedSpawnPoints",
	"PassiveEffectsProgressions",
	// A hero's skills learnt and Luminas worn, which a load puts in its own order: first the skill graph's starting
	// skills it can learn now, and the Luminas of the pictos it equips, then the save's
	"UnlockedSkills_197_FAA1BD934F68CFC542FB048E3C0F3592",
	"EquippedPassiveEffects_176_BE669BB547A1E730FDBF5AB2F0675853",
	// Sets kept as arrays, each machine appending its own and the others' in the order it learns them: the revealed
	// map, and a level's unlocked rest points in UnlockedSpawnPoints
	"UnlockedMapSections", "SpawnPointTags_3_511D41A44873049B1F83559F7CCBA8D7",
	// The exploration and world map capacities in ExplorationProgression
	"ExplorationCapacities_22_D278AAE341C821F118686B81FD83BBB0",
	"WorldMapCapacities_18_A3C2B46042CDC1AD2B027BB41415D062" };

std::uint64_t property_hash(const gvas::Property& property, std::span<const std::byte> data)
{
	return gvas::canonical_hash(data.subspan(property.begin, property.end - property.begin), reset_on_load, any_order);
}

} // namespace

std::string_view to_string(Domain domain) noexcept
{
	switch (domain)
	{
		case Domain::party:
			return "party";
		case Domain::inventory:
			return "inventory";
		case Domain::world:
			return "world";
		case Domain::story:
			return "story";
	}
	return "?";
}

std::optional<Domain> domain_of(std::string_view property) noexcept
{
	for (const Entry& entry : domain_table)
	{
		if (entry.property == property)
		{
			return entry.domain;
		}
	}
	return std::nullopt;
}

bool is_known(std::string_view property) noexcept
{
	return domain_of(property) || std::ranges::find(left_out, property) != left_out.end();
}

Digest digest(const gvas::File& file, std::span<const std::byte> data, std::span<const std::string_view> left_out)
{
	Digest result;
	std::array<std::vector<const gvas::Property*>, domain_count> grouped;
	for (const gvas::Property& property : file.properties)
	{
		if (std::ranges::contains(left_out, property.name))
		{
			continue;
		}
		if (const auto domain = domain_of(property.name))
		{
			grouped[static_cast<std::size_t>(*domain)].push_back(&property);
		}
		else if (!is_known(property.name))
		{
			result.unknown.push_back(property.name);
		}
	}
	for (std::size_t d = 0; d < domain_count; ++d)
	{
		// A static array repeats a name, once per index, in index order: the file position keeps that order
		std::ranges::sort(grouped[d],
			[](const gvas::Property* a, const gvas::Property* b)
			{
				return std::pair(std::string_view(a->name), a->begin) < std::pair(std::string_view(b->name), b->begin);
			});
		net::Hasher hasher;
		for (const gvas::Property* property : grouped[d])
		{
			hasher.value(property_hash(*property, data));
		}
		result.hashes[d] = hasher.digest();
	}
	return result;
}

std::vector<Difference> differences(const gvas::File& host, std::span<const std::byte> host_data,
	const gvas::File& here, std::span<const std::byte> here_data, std::span<const std::string_view> left_out)
{
	struct Hashed
	{
		net::Hasher hasher;
		std::size_t size = 0;
		std::vector<std::span<const std::byte>> slices; // more than one for a static array
	};
	const auto hash_all = [left_out](const gvas::File& file, std::span<const std::byte> data)
	{
		std::map<std::string, Hashed> out;
		for (const gvas::Property& property : file.properties)
		{
			if (domain_of(property.name) && !std::ranges::contains(left_out, property.name))
			{
				Hashed& hashed = out[property.name];
				hashed.hasher.value(property_hash(property, data));
				hashed.size += property.end - property.begin;
				hashed.slices.push_back(data.subspan(property.begin, property.end - property.begin));
			}
		}
		return out;
	};
	const auto by_key = [](const Hashed& hashed)
	{
		std::optional<std::map<std::string, std::uint64_t>> out;
		if (hashed.slices.size() != 1)
		{
			return out;
		}
		const auto entries = gvas::entries(hashed.slices.front(), reset_on_load, any_order);
		if (!entries)
		{
			return out;
		}
		out.emplace();
		for (const gvas::Keyed& entry : *entries)
		{
			out->emplace(entry.key, entry.value);
		}
		return out;
	};
	const std::map<std::string, Hashed> theirs = hash_all(host, host_data);
	const std::map<std::string, Hashed> ours = hash_all(here, here_data);
	std::vector<Difference> out;
	for (const auto& [name, hashed] : theirs)
	{
		const auto found = ours.find(name);
		if (found != ours.end() && found->second.hasher.digest() == hashed.hasher.digest())
		{
			continue;
		}
		Difference difference{ name, *domain_of(name), hashed.size, found != ours.end() ? found->second.size : 0, {},
			{}, {} };
		const auto host_entries = by_key(hashed);
		const auto here_entries = found != ours.end() ? by_key(found->second) : std::nullopt;
		if (host_entries && here_entries)
		{
			for (const auto& [key, value] : *host_entries)
			{
				const auto other = here_entries->find(key);
				if (other == here_entries->end())
				{
					difference.only_host.push_back(key);
				}
				else if (other->second != value)
				{
					difference.changed.push_back(key);
				}
			}
			for (const auto& [key, value] : *here_entries)
			{
				if (!host_entries->contains(key))
				{
					difference.only_here.push_back(key);
				}
			}
		}
		out.push_back(std::move(difference));
	}
	for (const auto& [name, hashed] : ours)
	{
		if (!theirs.contains(name))
		{
			out.push_back({ name, *domain_of(name), 0, hashed.size, {}, {}, {} });
		}
	}
	return out;
}

std::uint8_t differing(const Hashes& a, const Hashes& b) noexcept
{
	std::uint8_t mask = 0;
	for (std::size_t d = 0; d < domain_count; ++d)
	{
		if (a[d] != b[d])
		{
			mask = static_cast<std::uint8_t>(mask | (1u << d));
		}
	}
	return mask;
}

std::string describe(std::uint8_t domains)
{
	std::string text;
	for (std::size_t d = 0; d < domain_count; ++d)
	{
		if ((domains & (1u << d)) != 0)
		{
			text += (text.empty() ? "" : ", ") + std::string(to_string(static_cast<Domain>(d)));
		}
	}
	return text;
}

} // namespace e33::game
