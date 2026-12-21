// The shared progression over an in-memory host and clients.
#include "replication_harness.hpp"

#include "inventory.hpp"
#include "progression.hpp"
#include "roster.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace e33::game;
using e33::tests::bytes_of;
using e33::tests::Packet;
using e33::tests::Peer;
using e33::tests::Star;
using e33::tests::Wires;
namespace net = e33::net;

namespace
{

ProgressionCall equip(std::string character, std::string gear)
{
	return {
		.kind = ProgressionKind::equip, .character = std::move(character), .name = std::move(gear), .slot_type = 1
	};
}

ProgressionCall named(ProgressionKind kind, std::string character, std::string name)
{
	return { .kind = kind, .character = std::move(character), .name = std::move(name) };
}

ProgressionCall point(std::string character)
{
	return { .kind = ProgressionKind::lumina_point, .character = std::move(character) };
}

ProgressionCall picto_on(std::string character, std::string picto, std::int32_t slot)
{
	return { .kind = ProgressionKind::equip,
		.character = std::move(character),
		.name = std::move(picto),
		.slot_type = 2,
		.index = slot };
}

ProgressionCall picto_off(std::string character, std::int32_t slot)
{
	return { .kind = ProgressionKind::unequip, .character = std::move(character), .slot_type = 2, .index = slot };
}

ItemChange item(ItemChange::Kind kind, std::string name)
{
	return { .kind = kind, .item = std::move(name), .amount = 1 };
}

// The inventory manager: its writers go through inventory hooks, as in the game
class FakeItems final : public InventoryGame
{
public:
	std::map<std::string, std::int32_t> items;
	bool manager = true;
	std::vector<std::string>* log = nullptr; // the order this machine applies the others' changes and calls in
	Inventory* inventory = nullptr;

	bool ready() override
	{
		return manager;
	}
	bool apply(const ItemChange& change) override
	{
		log->push_back("item " + change.item);
		return play(change);
	}
	bool write_stock(const Stock&) override
	{
		return true;
	}
	void show_gold(std::int32_t) override
	{}
	bool play(const ItemChange& change)
	{
		// Skipped, the call runs its post hook alone
		if (inventory->writer_started(change, true))
		{
			inventory->writer_ended(false);
			return false;
		}
		items[change.item] += change.kind == ItemChange::Kind::remove ? -change.amount : change.amount;
		inventory->writer_ended(true);
		return true;
	}
};

// One character's progression, as the menus' writers leave it
struct Character
{
	std::map<std::uint8_t, std::int32_t> attributes;
	std::vector<std::string> luminas;
	std::int32_t lumina_points = 0;
	std::map<std::pair<std::uint8_t, std::int32_t>, std::string> gear;
	std::string skin;
	std::string face;
	std::vector<std::string> skills;
	std::map<std::int32_t, std::string> slotted;
	friend bool operator==(const Character&, const Character&) = default;
};

// The characters, the Lumina sets and the upgrades. Its writers go through the hooks, as in the game: the subsystem
// hears its own calls, and the nested ones (a reset's load, a Lumina's list) too.
class FakeProgression final : public ProgressionGame
{
public:
	std::map<std::string, Character> characters{ { "Gustave", {} }, { "Lune", {} }, { "Maelle", {} } };
	std::map<std::string, std::vector<std::string>> sets; // a set's Luminas
	std::map<std::string, std::int32_t> weapons; // a weapon's level
	std::map<std::string, std::int32_t> tints; // a shard's level
	std::set<std::string> refused; // the names whose call fails here
	bool dispatch = true;
	std::vector<ProgressionCall> applied; // what the subsystem ran here
	std::vector<std::string>* log = nullptr;
	Progression* progression = nullptr;
	FakeItems* items = nullptr;

	bool apply(const ProgressionCall& call) override
	{
		applied.push_back(call);
		log->push_back(describe(call));
		return play(call);
	}
	std::vector<std::string> wearers(std::string_view gear) override
	{
		std::vector<std::string> out;
		for (const auto& [name, character] : characters)
		{
			if (std::ranges::any_of(character.gear,
					[&](const auto& slot)
					{
						return slot.second == gear;
					}))
			{
				out.push_back(name);
			}
		}
		return out;
	}

	// The game itself calls a writer; false as its success output, or with no owner to call it on
	bool play(const ProgressionCall& call)
	{
		Character* character = nullptr;
		if (call.kind <= ProgressionKind::skill_off || call.kind == ProgressionKind::set_saved
			|| call.kind == ProgressionKind::set_worn)
		{
			const auto found = characters.find(call.character);
			if (found == characters.end())
			{
				return false;
			}
			character = &found->second;
		}
		progression->call_started(call, dispatch);
		const bool success = !refused.contains(call.name) && run(call, character);
		progression->call_ended(success);
		return success;
	}

	// A snapshot's load: the other machine's state, no writer called
	void load(const FakeProgression& from)
	{
		characters = from.characters;
		sets = from.sets;
		weapons = from.weapons;
		tints = from.tints;
	}

	[[nodiscard]] bool same(const FakeProgression& other) const
	{
		return characters == other.characters && sets == other.sets && weapons == other.weapons && tints == other.tints;
	}

private:
	bool run(const ProgressionCall& call, Character* character)
	{
		switch (call.kind)
		{
			case ProgressionKind::attributes:
				character->attributes = { call.points.begin(), call.points.end() };
				return true;
			case ProgressionKind::attributes_reset:
				play({ .kind = ProgressionKind::attributes, .character = call.character });
				return true;
			case ProgressionKind::lumina_worn:
				if (std::ranges::find(character->luminas, call.name) == character->luminas.end())
				{
					character->luminas.push_back(call.name);
				}
				return true;
			case ProgressionKind::lumina_off:
				play({ .kind = ProgressionKind::luminas_off, .character = call.character, .luminas = { call.name } });
				return true;
			case ProgressionKind::luminas_off:
				for (const std::string& name : call.luminas)
				{
					std::erase(character->luminas, name);
				}
				return true;
			case ProgressionKind::lumina_point:
				++character->lumina_points;
				return true;
			case ProgressionKind::equip:
				character->gear[{ call.slot_type, call.index }] = call.name;
				return true;
			case ProgressionKind::unequip:
				character->gear.erase({ call.slot_type, call.index });
				return true;
			case ProgressionKind::customization:
				character->skin = call.name.empty() ? character->skin : call.name;
				character->face = call.other.empty() ? character->face : call.other;
				return true;
			case ProgressionKind::skill_learnt:
				// CanLearnSkill refuses a skill learnt
				if (std::ranges::find(character->skills, call.name) != character->skills.end())
				{
					return false;
				}
				character->skills.push_back(call.name);
				return true;
			case ProgressionKind::skills_reset:
				character->skills.clear();
				character->slotted.clear();
				return true;
			case ProgressionKind::skill_slotted:
				character->slotted[call.index] = call.name;
				return true;
			case ProgressionKind::skill_off:
				std::erase_if(character->slotted,
					[&](const auto& slot)
					{
						return slot.second == call.name;
					});
				return true;
			case ProgressionKind::set_saved:
				sets[call.name] = character->luminas;
				return true;
			case ProgressionKind::set_renamed:
				if (auto set = sets.extract(call.name))
				{
					set.key() = call.other;
					sets.insert(std::move(set));
				}
				return true;
			case ProgressionKind::set_deleted:
				sets.erase(call.name);
				return true;
			case ProgressionKind::set_worn:
				character->luminas = sets[call.name];
				return true;
			case ProgressionKind::weapon_upgrade:
				++weapons[call.name];
				return true;
			case ProgressionKind::tint_upgrade:
			{
				// It spends and swaps its consumables inside itself, through the inventory's writers
				const std::int32_t level = tints[call.name]++;
				items->play(item(ItemChange::Kind::remove, call.name + std::to_string(level)));
				items->play(item(ItemChange::Kind::add, call.name + std::to_string(level + 1)));
				return true;
			}
		}
		return false;
	}
};

struct ProgressionPeer
{
	explicit ProgressionPeer(Peer& peer)
		: inventory(peer.replicator, items,
			  [this]
			  {
				  return in_copy;
			  }),
		  progression(peer.replicator, game,
			  { .in_battle =
					  [this]
				  {
					  return in_battle;
				  },
				  .in_copy =
					  [this]
				  {
					  return in_copy;
				  },
				  .in_inventory_writer =
					  [this]
				  {
					  return inventory.in_writer();
				  },
				  .must_wait =
					  [this]
				  {
					  return !items.ready() || inventory.holds() || roster_holds;
				  },
				  .scope_started =
					  [this]
				  {
					  inventory.scope_started();
				  },
				  .scope_ended =
					  [this]
				  {
					  inventory.scope_ended();
				  },
				  .may_change =
					  [this](net::PlayerId player, std::string_view character)
				  {
					  if (!owners)
					  {
						  return true;
					  }
					  const auto found = owners->find(std::string(character));
					  return may_change(player, found != owners->end() ? std::optional(found->second) : std::nullopt);
				  } })
	{
		items.log = &log;
		items.inventory = &inventory;
		game.log = &log;
		game.progression = &progression;
		game.items = &items;
		peer.replicator.add(inventory);
		peer.replicator.add(progression);
	}
	// As Coop ticks them: the inventory before the progression
	void tick()
	{
		inventory.tick();
		progression.tick();
	}
	[[nodiscard]] const Character& maelle() const
	{
		return game.characters.at("Maelle");
	}

	std::vector<std::string> log;
	FakeItems items;
	Inventory inventory;
	FakeProgression game;
	Progression progression;
	bool in_battle = false;
	bool in_copy = false;
	bool roster_holds = false; // roster changes pending
	// The party's distribution for the host's rule; none: every player may change every character
	std::optional<std::map<std::string, net::PlayerId>> owners;
};

struct ProgressionStar
{
	ProgressionStar()
	{
		star.join(star.client(0));
		star.join(star.client(1));
	}
	std::array<ProgressionPeer*, 3> all()
	{
		return { &host, &first, &second };
	}
	// Carries only the messages to `to`; the others stay in order, before any these make.
	void deliver_to(net::PlayerId to)
	{
		std::deque<Packet> carried;
		std::deque<Packet> rest;
		for (Packet& packet : star.wires.packets)
		{
			(packet.to == to ? carried : rest).push_back(std::move(packet));
		}
		star.wires.packets = std::move(rest);
		for (const Packet& packet : carried)
		{
			star.find(to)->replicator.message(packet.from, packet.data);
		}
	}
	Star star;
	ProgressionPeer host{ star.host };
	ProgressionPeer first{ star.client(0) };
	ProgressionPeer second{ star.client(1) };
};

const std::pair<std::uint8_t, std::int32_t> weapon_slot{ 1, 0 };

} // namespace

TEST_CASE("every kind of call the host makes reaches each client once, with its parameters", "[game][progression]")
{
	ProgressionStar world;
	const std::string fire = "/Game/Gameplay/Skills/DA_Skill_Fire.DA_Skill_Fire";
	const std::vector<ProgressionCall> every{
		{ .kind = ProgressionKind::attributes, .character = "Maelle", .points = { { 1, 12 }, { 4, 3 } } },
		named(ProgressionKind::lumina_worn, "Maelle", "Lumina_A"),
		named(ProgressionKind::lumina_worn, "Maelle", "Lumina_B"),
		named(ProgressionKind::lumina_worn, "Maelle", "Lumina_C"),
		named(ProgressionKind::lumina_off, "Maelle", "Lumina_A"),
		{ .kind = ProgressionKind::luminas_off, .character = "Maelle", .luminas = { "Lumina_B" } },
		point("Maelle"),
		equip("Maelle", "Sword_A"),
		{ .kind = ProgressionKind::equip, .character = "Maelle", .name = "Picto_A", .slot_type = 2, .index = 1 },
		{ .kind = ProgressionKind::equip, .character = "Maelle", .name = "Picto_B", .slot_type = 2, .index = 2 },
		{ .kind = ProgressionKind::unequip, .character = "Maelle", .slot_type = 2, .index = 1 },
		{ .kind = ProgressionKind::customization,
			.character = "Maelle",
			.name = "Skin_Flowers",
			.other = "Face_Flowers" },
		{ .kind = ProgressionKind::customization, .character = "Maelle", .name = {}, .other = "Face_Gommage" },
		named(ProgressionKind::skill_learnt, "Lune", fire),
		{ .kind = ProgressionKind::skill_slotted, .character = "Lune", .name = fire, .index = 2 },
		named(ProgressionKind::skill_off, "Lune", fire),
		{ .kind = ProgressionKind::set_saved, .character = "Maelle", .name = "Fire build" },
		{ .kind = ProgressionKind::set_renamed, .name = "Fire build", .other = "Ice build" },
		{ .kind = ProgressionKind::set_worn, .character = "Gustave", .name = "Ice build" },
		{ .kind = ProgressionKind::set_deleted, .name = "Ice build" },
		{ .kind = ProgressionKind::weapon_upgrade, .name = "Sword_A" },
		{ .kind = ProgressionKind::tint_upgrade, .name = "Shard_Heal" },
		{ .kind = ProgressionKind::skills_reset, .character = "Lune" },
		{ .kind = ProgressionKind::attributes_reset, .character = "Gustave" },
	};
	for (const ProgressionCall& call : every)
	{
		CHECK(world.host.game.play(call));
	}
	world.star.deliver();

	const Character& maelle = world.host.maelle();
	CHECK(maelle.attributes == std::map<std::uint8_t, std::int32_t>{ { 1, 12 }, { 4, 3 } });
	CHECK(maelle.luminas == std::vector<std::string>{ "Lumina_C" });
	CHECK(maelle.gear
		  == std::map<std::pair<std::uint8_t, std::int32_t>, std::string>{
			  { weapon_slot, "Sword_A" }, { { 2, 2 }, "Picto_B" } });
	CHECK(maelle.skin == "Skin_Flowers");
	CHECK(maelle.face == "Face_Gommage");
	CHECK(world.host.game.characters.at("Gustave").luminas == std::vector<std::string>{ "Lumina_C" });
	CHECK(world.host.progression.view().sent == every.size());
	for (const ProgressionPeer* client : { &world.first, &world.second })
	{
		CHECK(client->game.applied == every);
		CHECK(client->game.same(world.host.game));
		CHECK(client->items.items == world.host.items.items);
		const Progression::View view = client->progression.view();
		CHECK(view.applied == every.size());
		CHECK(view.sent == 0); // applying them sent nothing back
		REQUIRE_FALSE(view.calls.empty());
		CHECK(view.calls[0].origin == net::host_player);
		CHECK(view.calls[0].number == every.size());
		CHECK(view.calls[0].call == every.back());
		CHECK(view.calls[0].state == Progression::State::applied);
	}
}

TEST_CASE(
	"a client's call reaches the host and the other client, and is not run twice at its origin", "[game][progression]")
{
	ProgressionStar world;
	const ProgressionCall worn = named(ProgressionKind::lumina_worn, "Maelle", "Lumina_A");
	CHECK(world.first.game.play(worn));
	world.star.deliver();
	CHECK(world.host.game.applied == std::vector{ worn });
	CHECK(world.second.game.applied == std::vector{ worn });
	CHECK(world.second.progression.view().calls[0].origin == 1);
	CHECK(world.first.game.applied.empty());
	CHECK(world.first.game.same(world.host.game));
	const Progression::View view = world.first.progression.view();
	CHECK(view.sent == 1);
	CHECK(view.echoes_skipped == 1);
	CHECK(view.echoes_run == 0);
	REQUIRE(view.calls.size() == 1);
	CHECK(view.calls[0].state == Progression::State::echo_skipped);
}

TEST_CASE("only the outermost call is sent: the ones nested in it are its consequences", "[game][progression]")
{
	ProgressionStar world;
	for (ProgressionPeer* peer : world.all())
	{
		peer->game.characters.at("Maelle").attributes = { { 2, 5 } };
		peer->game.characters.at("Maelle").luminas = { "Lumina_A", "Lumina_B" };
	}
	const ProgressionCall reset{ .kind = ProgressionKind::attributes_reset, .character = "Maelle" };
	const ProgressionCall off = named(ProgressionKind::lumina_off, "Maelle", "Lumina_A");
	world.host.game.play(reset);
	world.host.game.play(off);
	// A call whose parameters could not be read is not sent, and still holds the calls inside it
	world.host.progression.call_started(std::nullopt, true);
	world.host.game.play(point("Maelle"));
	world.host.progression.call_ended(true);
	world.star.deliver();
	CHECK(world.host.progression.view().sent == 2);
	CHECK(world.first.game.applied == std::vector{ reset, off });
	CHECK(world.first.maelle().attributes.empty());
	CHECK(world.first.maelle().luminas == std::vector<std::string>{ "Lumina_B" });
	CHECK(world.first.maelle().lumina_points == 0);
}

TEST_CASE("character progression changes stay local outside a session", "[game][progression]")
{
	Wires wires;
	Peer alone(wires, net::host_player);
	ProgressionPeer peer(alone);
	CHECK(peer.game.play(point("Maelle")));
	CHECK(wires.packets.empty());
	CHECK(peer.progression.view().sent == 0);
}

TEST_CASE("a call with dispatch off, inside an inventory writer, in shared battle, in another machine's "
		  "cinematic, failed or too long is this machine's own",
	"[game][progression]")
{
	ProgressionStar world;
	ProgressionPeer& host = world.host;

	// A load's: the character's dispatch off
	host.game.dispatch = false;
	host.game.play(point("Maelle"));
	host.game.dispatch = true;
	// An item's add that gives a skin: inventory replay runs the add whole
	CHECK_FALSE(host.inventory.writer_started(item(ItemChange::Kind::add, "Skin_Flowers"), true));
	host.game.play({ .kind = ProgressionKind::customization, .character = "Maelle", .name = "Skin_Flowers" });
	host.inventory.writer_ended(true);
	host.in_battle = true;
	host.game.play(point("Maelle"));
	host.in_battle = false;
	host.in_copy = true;
	host.game.play({ .kind = ProgressionKind::customization, .character = "Lune", .name = "Skin_After" });
	host.in_copy = false;
	host.game.refused.insert("Lumina_Costly");
	CHECK_FALSE(host.game.play(named(ProgressionKind::lumina_worn, "Maelle", "Lumina_Costly")));
	CHECK(host.game.play(named(ProgressionKind::lumina_worn, "Maelle", std::string(max_progression_name + 1, 'L'))));
	world.star.deliver();

	CHECK(host.progression.view().sent == 0);
	CHECK(host.inventory.view().sent == 1);
	for (const ProgressionPeer* client : { &world.first, &world.second })
	{
		CHECK(client->game.applied.empty());
		CHECK(client->items.items.at("Skin_Flowers") == 1);
	}
}

TEST_CASE("a client's echo runs again when a call from another origin ran here before it; a relative one never",
	"[game][progression]")
{
	ProgressionStar world;
	// The host's equip is on its way to the first client when that client equips the same slot: the host runs the
	// host's first
	const ProgressionCall host_sword = equip("Maelle", "Sword_Host");
	const ProgressionCall first_sword = equip("Maelle", "Sword_First");
	world.host.game.play(host_sword);
	world.first.game.play(first_sword);
	world.star.deliver();
	for (const ProgressionPeer* peer : world.all())
	{
		CHECK(peer->maelle().gear.at(weapon_slot) == "Sword_First");
	}
	CHECK(world.first.game.applied == std::vector{ host_sword, first_sword });
	Progression::View view = world.first.progression.view();
	CHECK(view.echoes_run == 1);
	REQUIRE(view.calls.size() == 2);
	CHECK(view.calls[1].state == Progression::State::echo_run); // its sent line, before the host's

	// A Lumina point adds: both count once everywhere
	world.host.game.play(point("Maelle"));
	world.first.game.play(point("Maelle"));
	world.star.deliver();
	for (const ProgressionPeer* peer : world.all())
	{
		CHECK(peer->maelle().lumina_points == 2);
	}
	view = world.first.progression.view();
	CHECK(view.echoes_run == 1);
	CHECK(view.echoes_skipped == 1);
}

TEST_CASE("an echo run again counts as an echo whatever the call returns", "[game][progression]")
{
	ProgressionStar world;
	const ProgressionCall fire
		= named(ProgressionKind::skill_learnt, "Lune", "/Game/Skills/DA_Skill_Fire.DA_Skill_Fire");
	world.host.game.play(point("Lune"));
	world.first.game.play(fire);
	world.star.deliver();
	// Learnt already here, the skill's call fails when it runs again
	const Progression::View view = world.first.progression.view();
	CHECK(view.echoes_run == 1);
	CHECK(view.failed == 0);
	CHECK(world.first.game.same(world.host.game));
}

TEST_CASE("a client's two calls on one slot with another origin's between them both run again, in order",
	"[game][progression]")
{
	ProgressionStar world;
	world.host.game.play(equip("Maelle", "Sword_Host"));
	world.first.game.play(equip("Maelle", "Sword_1"));
	// The host's call runs on the first client before its second call: the host runs both of the client's after it
	world.deliver_to(1);
	CHECK(world.first.maelle().gear.at(weapon_slot) == "Sword_Host");
	world.first.game.play(equip("Maelle", "Sword_2"));
	world.star.deliver();
	// The first echo undoes the second call here; nothing of another origin came after the second, yet it runs again
	for (const ProgressionPeer* peer : world.all())
	{
		CHECK(peer->maelle().gear.at(weapon_slot) == "Sword_2");
	}
	CHECK(world.first.progression.view().echoes_run == 2);
}

TEST_CASE("two clients setting one slot end with the host's last everywhere, either way round", "[game][progression]")
{
	for (const bool first_ahead : { true, false })
	{
		ProgressionStar world;
		if (first_ahead)
		{
			world.first.game.play(equip("Maelle", "Sword_First"));
			world.second.game.play(equip("Maelle", "Sword_Second"));
		}
		else
		{
			world.second.game.play(equip("Maelle", "Sword_Second"));
			world.first.game.play(equip("Maelle", "Sword_First"));
		}
		world.star.deliver();
		const std::string last = first_ahead ? "Sword_Second" : "Sword_First";
		for (const ProgressionPeer* peer : world.all())
		{
			CHECK(peer->maelle().gear.at(weapon_slot) == last);
		}
	}
}

TEST_CASE(
	"a Lumina set saved, then the Luminas changed before its echo, holds what the host's holds", "[game][progression]")
{
	ProgressionStar world;
	for (ProgressionPeer* peer : world.all())
	{
		peer->game.characters.at("Maelle").luminas = { "Lumina_A", "Lumina_B" };
	}
	world.first.game.play({ .kind = ProgressionKind::set_saved, .character = "Maelle", .name = "Build" });
	world.first.game.play(named(ProgressionKind::lumina_off, "Maelle", "Lumina_A"));
	world.star.deliver();
	for (const ProgressionPeer* peer : world.all())
	{
		CHECK(peer->game.sets.at("Build") == std::vector<std::string>{ "Lumina_A", "Lumina_B" });
		CHECK(peer->maelle().luminas == std::vector<std::string>{ "Lumina_B" });
	}
	CHECK(world.first.progression.view().echoes_skipped == 2);
}

TEST_CASE("two clients' Lumina points both count", "[game][progression]")
{
	ProgressionStar world;
	world.first.game.play(point("Maelle"));
	world.second.game.play(point("Maelle"));
	world.star.deliver();
	for (const ProgressionPeer* peer : world.all())
	{
		CHECK(peer->maelle().lumina_points == 2);
	}
}

TEST_CASE("a client runs the echo of a call it made before it started over from a snapshot", "[game][progression]")
{
	ProgressionStar world;
	Peer& client = world.star.client(0);
	// The host takes a resync's snapshot before the client's request reaches it: the load wipes the call here
	const ProgressionCall before = named(ProgressionKind::lumina_worn, "Maelle", "Lumina_Before");
	world.first.game.play(before);
	client.replicator.hold();
	client.replicator.cut_received(world.star.host.replicator.cut());
	world.first.game.load(world.host.game);
	world.star.deliver();
	client.replicator.in_game();
	CHECK(world.first.maelle().luminas == std::vector<std::string>{ "Lumina_Before" });
	CHECK(world.first.game.applied == std::vector{ before });
	CHECK(world.first.progression.view().calls[0].state == Progression::State::echo_run);

	// One made since is not run again
	world.first.game.play(named(ProgressionKind::lumina_worn, "Maelle", "Lumina_After"));
	world.star.deliver();
	CHECK(world.first.game.applied.size() == 1);
	CHECK(world.first.progression.view().echoes_skipped == 1);
	CHECK(world.first.game.same(world.host.game));
	CHECK(world.second.game.same(world.host.game));
}

TEST_CASE("calls wait behind the inventory and the roster, and run in arrival order after them", "[game][progression]")
{
	ProgressionStar world;
	ProgressionPeer& first = world.first;
	// A Colour of Lumina spent, then its point: no inventory manager on the first client
	first.items.manager = false;
	world.host.items.play(item(ItemChange::Kind::remove, "Colour"));
	world.host.game.play(point("Maelle"));
	world.star.deliver();
	CHECK(first.log.empty());
	CHECK(first.inventory.view().waiting == 1);
	CHECK(first.progression.view().waiting == 1);
	CHECK(first.progression.view().calls[0].state == Progression::State::waiting);

	// A manager back, but the roster holds a change: the inventory's applies, the calls wait on; one more comes before
	// the tick and goes after them
	first.items.manager = true;
	first.roster_holds = true;
	world.host.game.play(named(ProgressionKind::lumina_worn, "Maelle", "Lumina_A"));
	world.star.deliver();
	first.tick();
	CHECK(first.log == std::vector<std::string>{ "item Colour" });
	first.roster_holds = false;
	first.tick();
	CHECK(first.log == std::vector<std::string>{ "item Colour", "Lumina point Maelle", "Lumina worn Maelle Lumina_A" });
	CHECK(first.game.same(world.host.game));
	const Progression::View view = first.progression.view();
	CHECK(view.waiting == 0);
	CHECK(view.applied == 2);
	CHECK(std::ranges::all_of(view.calls,
		[](const Progression::Record& line)
		{
			return line.state == Progression::State::applied;
		}));
}

TEST_CASE("a client's echo that waits is decided at its turn, after the calls before it", "[game][progression]")
{
	ProgressionStar world;
	ProgressionPeer& first = world.first;
	first.roster_holds = true;
	world.host.game.play(equip("Maelle", "Sword_Host"));
	first.game.play(equip("Maelle", "Sword_First"));
	world.star.deliver();
	// The host's call waits here, and the echo behind it: the host ran the host's first
	CHECK(first.progression.view().waiting == 2);
	CHECK(first.maelle().gear.at(weapon_slot) == "Sword_First");
	first.roster_holds = false;
	first.tick();
	for (const ProgressionPeer* peer : world.all())
	{
		CHECK(peer->maelle().gear.at(weapon_slot) == "Sword_First");
	}
	const Progression::View view = first.progression.view();
	CHECK(view.echoes_run == 1);
	REQUIRE(view.calls.size() == 2);
	CHECK(view.calls[0].state == Progression::State::applied);
	CHECK(view.calls[1].state == Progression::State::echo_run); // its sent line
}

TEST_CASE("the host runs a request that waited, then sends it on", "[game][progression]")
{
	ProgressionStar world;
	world.host.items.manager = false;
	world.first.game.play(point("Maelle"));
	world.star.deliver();
	CHECK(world.host.progression.view().waiting == 1);
	CHECK(world.second.game.applied.empty());
	world.host.items.manager = true;
	world.host.tick();
	world.star.deliver();
	CHECK(world.host.maelle().lumina_points == 1);
	CHECK(world.second.maelle().lumina_points == 1);
	CHECK(world.first.maelle().lumina_points == 1);
	CHECK(world.first.progression.view().echoes_skipped == 1);
}

TEST_CASE("starting over from a snapshot drops the calls waiting: the snapshot holds them", "[game][progression]")
{
	ProgressionStar world;
	world.first.items.manager = false;
	world.host.game.play(point("Maelle"));
	world.star.deliver();
	CHECK(world.first.progression.view().waiting == 1);
	world.star.join(world.star.client(0));
	world.first.game.load(world.host.game);
	world.first.items.manager = true;
	world.first.tick();
	CHECK(world.first.game.applied.empty());
	CHECK(world.first.maelle().lumina_points == 1);
	const Progression::View view = world.first.progression.view();
	CHECK(view.waiting == 0);
	CHECK(view.dropped == 1);
	CHECK(view.calls[0].state == Progression::State::dropped);
	CHECK_FALSE(world.first.progression.take_resync_request());
}

TEST_CASE("past the limit the waiting calls are dropped and the client asks for a resync", "[game][progression]")
{
	ProgressionStar world;
	world.first.items.manager = false;
	for (std::size_t i = 0; i <= max_waiting_calls; ++i)
	{
		world.host.game.play(point("Maelle"));
	}
	world.star.deliver();
	CHECK(world.first.progression.view().waiting == 0);
	CHECK(world.first.progression.view().dropped == max_waiting_calls + 1);
	CHECK(world.first.progression.take_resync_request());
	CHECK_FALSE(world.first.progression.take_resync_request());
	CHECK_FALSE(world.second.progression.take_resync_request());

	// Until the fresh snapshot nothing more applies: it would come out of order
	world.first.items.manager = true;
	world.host.game.play(point("Lune"));
	world.star.deliver();
	world.first.tick();
	CHECK(world.first.game.applied.empty());

	world.star.join(world.star.client(0));
	world.first.game.load(world.host.game);
	world.host.game.play(point("Gustave"));
	world.star.deliver();
	CHECK(world.first.game.applied == std::vector{ point("Gustave") });
	CHECK(world.first.game.same(world.host.game));
}

TEST_CASE("a call the host refuses is not sent on; one whose character is missing fails here", "[game][progression]")
{
	ProgressionStar world;
	// The client can afford the Lumina, the host cannot
	world.host.game.refused.insert("Lumina_Costly");
	CHECK(world.first.game.play(named(ProgressionKind::lumina_worn, "Maelle", "Lumina_Costly")));
	world.star.deliver();
	CHECK(world.host.progression.view().failed == 1);
	CHECK(world.host.progression.view().calls[0].state == Progression::State::failed);
	CHECK(world.second.game.applied.empty());
	CHECK(world.first.progression.view().calls[0].state == Progression::State::sent);

	world.host.game.characters["Verso"] = {};
	world.first.game.characters["Verso"] = {};
	world.host.game.play(point("Verso"));
	world.star.deliver();
	CHECK(world.first.game.characters.at("Verso").lumina_points == 1);
	const Progression::View view = world.second.progression.view();
	CHECK(view.failed == 1);
	CHECK(view.applied == 0);
	CHECK(view.calls[0].state == Progression::State::failed);
}

TEST_CASE("the host refuses a client's call on a character that client does not control", "[game][progression]")
{
	ProgressionStar world;
	for (ProgressionPeer* peer : world.all())
	{
		// Maelle the first client's, Lune the second's, Gustave the host's, Verso no player's
		peer->owners = std::map<std::string, net::PlayerId>{ { "Maelle", 1 }, { "Lune", 2 }, { "Gustave", 0 } };
		peer->game.characters["Verso"] = {};
	}
	// A client whose panels' hooks are missing changes another player's character, one no player has, and wears a set
	// on the host's
	CHECK(world.first.game.play(equip("Lune", "Sword_Lune")));
	CHECK(world.first.game.play(point("Verso")));
	CHECK(world.first.game.play({ .kind = ProgressionKind::set_worn, .character = "Gustave", .name = "Build" }));
	world.star.deliver();
	Progression::View host = world.host.progression.view();
	CHECK(host.refused == 3);
	CHECK(host.applied == 0);
	REQUIRE(host.calls.size() == 3);
	CHECK(host.calls[0].state == Progression::State::refused);
	CHECK(host.calls[0].origin == 1);
	CHECK(world.host.game.applied.empty());
	CHECK(world.second.game.applied.empty());

	// Its own character, a set saved from another's Luminas and an upgrade change no other player's character; a
	// customization comes from the story too (a game action, a cinematic), its panel the only refusal
	CHECK(world.first.game.play(equip("Maelle", "Sword_Maelle")));
	CHECK(world.first.game.play({ .kind = ProgressionKind::set_saved, .character = "Lune", .name = "Build" }));
	CHECK(world.first.game.play({ .kind = ProgressionKind::weapon_upgrade, .name = "Sword_Lune" }));
	CHECK(world.first.game.play({ .kind = ProgressionKind::customization, .character = "Lune", .name = "Skin_Story" }));
	world.star.deliver();
	host = world.host.progression.view();
	CHECK(host.applied == 4);
	CHECK(host.refused == 3);
	CHECK(world.second.game.applied.size() == 4);
	CHECK(world.first.progression.view().echoes_skipped == 4);

	// The host changes its own character and one no player has (its presses refuse another player's); the refused
	// client differs until its next check
	world.host.game.play(point("Gustave"));
	world.host.game.play(point("Verso"));
	world.star.deliver();
	CHECK(world.second.game.characters.at("Gustave").lumina_points == 1);
	CHECK(world.second.game.characters.at("Verso").lumina_points == 1);
	CHECK(world.first.game.characters.at("Verso").lumina_points == 2);
	CHECK(world.second.game.same(world.host.game));
}

TEST_CASE(
	"only the calls that change their character and only a menu makes take the host's rule", "[game][progression]")
{
	using enum ProgressionKind;
	for (const ProgressionKind kind : { attributes, attributes_reset, lumina_worn, lumina_off, luminas_off,
			 lumina_point, equip, unequip, skill_learnt, skills_reset, skill_slotted, skill_off, set_worn })
	{
		CHECK(menu_change(kind));
	}
	// A customization comes from the story too, on any character
	for (const ProgressionKind kind :
		{ customization, set_saved, set_renamed, set_deleted, weapon_upgrade, tint_upgrade })
	{
		CHECK_FALSE(menu_change(kind));
	}
}

TEST_CASE("every player, the host too, changes only the characters it controls", "[game][progression]")
{
	// The host its own and those no player has (outside the party)
	CHECK(may_change(0, 0));
	CHECK(may_change(0, std::nullopt));
	CHECK_FALSE(may_change(0, 1));
	CHECK_FALSE(may_change(0, 2));
	// A client its own only
	CHECK(may_change(1, 1));
	CHECK_FALSE(may_change(1, 2));
	CHECK_FALSE(may_change(1, 0));
	CHECK_FALSE(may_change(1, std::nullopt));
}

TEST_CASE("the host refuses a client's equip of a picto a character that client does not control wears",
	"[game][progression]")
{
	ProgressionStar world;
	for (ProgressionPeer* peer : world.all())
	{
		// Maelle and Verso the first client's, Gustave the host's, Lune no player's; Gustave, Verso and Lune each wear
		// a picto
		peer->owners = std::map<std::string, net::PlayerId>{ { "Maelle", 1 }, { "Verso", 1 }, { "Gustave", 0 } };
		peer->game.characters["Gustave"].gear[{ 2, 0 }] = "Picto_A";
		peer->game.characters["Verso"].gear[{ 2, 0 }] = "Picto_B";
		peer->game.characters["Lune"].gear[{ 2, 0 }] = "Picto_D";
	}
	// A client whose pictos panel's hook is missing takes Gustave's picto for Maelle: the modal's unequip of Gustave,
	// then the equip, which would leave the picto on both
	CHECK(world.first.game.play(picto_off("Gustave", 0)));
	CHECK(world.first.game.play(picto_on("Maelle", "Picto_A", 0)));
	world.star.deliver();
	Progression::View host = world.host.progression.view();
	CHECK(host.refused == 2);
	CHECK(host.applied == 0);
	CHECK(world.host.game.characters.at("Gustave").gear.at({ 2, 0 }) == "Picto_A");
	CHECK(world.host.game.characters.at("Maelle").gear.empty());
	CHECK(world.second.game.same(world.host.game));

	// A picto moved between the client's own characters, and a free one, go through
	CHECK(world.first.game.play(picto_off("Verso", 0)));
	CHECK(world.first.game.play(picto_on("Maelle", "Picto_B", 1)));
	CHECK(world.first.game.play(picto_on("Verso", "Picto_C", 0)));
	world.star.deliver();
	host = world.host.progression.view();
	CHECK(host.refused == 2);
	CHECK(host.applied == 3);
	CHECK(world.host.game.characters.at("Maelle").gear.at({ 2, 1 }) == "Picto_B");
	CHECK(world.second.game.same(world.host.game));

	// The host takes the picto of a character no player has for its own (its presses refuse another player's);
	// the refused client differs until its next check
	CHECK(world.host.game.play(picto_off("Lune", 0)));
	CHECK(world.host.game.play(picto_on("Gustave", "Picto_D", 1)));
	world.star.deliver();
	CHECK(world.second.game.characters.at("Gustave").gear.at({ 2, 1 }) == "Picto_D");
	CHECK_FALSE(world.second.game.characters.at("Lune").gear.contains({ 2, 0 }));
	CHECK(world.second.game.same(world.host.game));
	CHECK(world.first.game.characters.at("Maelle").gear.at({ 2, 0 }) == "Picto_A");
}

TEST_CASE("inventory handles a prior spend, the call handles its own tint swap", "[game][progression]")
{
	ProgressionStar world;
	for (ProgressionPeer* peer : world.all())
	{
		peer->items.items = { { "Colour", 1 }, { "Shard_Heal0", 1 } };
	}
	// The Colour of Lumina's panel spends it, then calls the point
	world.first.items.play(item(ItemChange::Kind::remove, "Colour"));
	world.first.game.play(point("Maelle"));
	// The tint's upgrade swaps its consumable inside itself
	world.host.game.play({ .kind = ProgressionKind::tint_upgrade, .name = "Shard_Heal" });
	world.star.deliver();

	const std::map<std::string, std::int32_t> after{ { "Colour", 0 }, { "Shard_Heal0", 0 }, { "Shard_Heal1", 1 } };
	for (const ProgressionPeer* peer : world.all())
	{
		CHECK(peer->items.items == after);
		CHECK(peer->maelle().lumina_points == 1);
		CHECK(peer->game.tints.at("Shard_Heal") == 1);
	}
	CHECK(world.first.inventory.view().sent == 1);
	CHECK(world.host.inventory.view().sent == 0);
	CHECK(world.second.inventory.view().sent == 0);
	CHECK(world.second.inventory.view().applied == 1);
	// The host ran its own tint before the client's requests reached it
	CHECK(world.second.log
		  == std::vector<std::string>{ "tint upgrade Shard_Heal", "item Colour", "Lumina point Maelle" });
}

TEST_CASE("a malformed progression request is dropped", "[game][progression]")
{
	ProgressionStar world;
	Peer& client = world.star.client(0);
	const std::vector<std::vector<std::byte>> payloads{
		bytes_of({ 1, 0, 0 }), // the number cut short
		bytes_of({ 0, 0, 0, 0, 6, 1, 'M' }), // number 0
		bytes_of({ 1, 0, 0, 0, 0 }), // no kind 0
		bytes_of({ 1, 0, 0, 0, 20 }), // nor 20
		bytes_of({ 1, 0, 0, 0, 1, 1, 'M', 1, 7, 2 }), // attribute 7
		bytes_of({ 1, 0, 0, 0, 1, 1, 'M', 8 }), // 8 attributes
		bytes_of({ 1, 0, 0, 0, 5, 1, 'M', 65 }), // 65 Luminas
		bytes_of({ 1, 0, 0, 0, 6, 0 }), // an empty character
		bytes_of({ 1, 0, 0, 0, 3, 1, 'M', 0 }), // an empty Lumina
		bytes_of({ 1, 0, 0, 0, 18, 0 }), // an empty gear
		bytes_of({ 1, 0, 0, 0, 10, 1, 'M', 0 }), // an empty skill
		bytes_of({ 1, 0, 0, 0, 19, 0 }), // an empty shard
		bytes_of({ 1, 0, 0, 0, 6, 1, 'M', 0 }), // a byte left over
	};
	for (const std::vector<std::byte>& payload : payloads)
	{
		CHECK(client.replicator.request(world.first.progression, 1, payload));
	}
	CHECK(client.replicator.request(world.first.progression, 2, bytes_of({ 1, 0, 0, 0, 6, 1, 'M' }))); // no type 2
	world.star.deliver();
	CHECK(world.host.progression.view().malformed == payloads.size() + 1);
	CHECK(world.host.game.applied.empty());
	CHECK(world.second.game.applied.empty());
}

TEST_CASE("a call's text names its kind, its character and its parameters, for the logs and the dev window",
	"[game][progression]")
{
	CHECK(describe({ .kind = ProgressionKind::attributes, .character = "Maelle", .points = { { 1, 12 }, { 4, 3 } } })
		  == "attributes Maelle 1 = 12, 4 = 3");
	CHECK(describe({ .kind = ProgressionKind::attributes, .character = "Maelle" }) == "attributes Maelle none");
	CHECK(describe({ .kind = ProgressionKind::attributes_reset, .character = "Maelle" }) == "attributes reset Maelle");
	CHECK(describe(named(ProgressionKind::lumina_off, "Lune", "Lumina_A")) == "Lumina off Lune Lumina_A");
	CHECK(describe({ .kind = ProgressionKind::luminas_off, .character = "Lune", .luminas = { "Lumina_A", "Lumina_B" } })
		  == "Luminas off Lune Lumina_A, Lumina_B");
	CHECK(describe(point("Maelle")) == "Lumina point Maelle");
	CHECK(parameters_text(equip("Maelle", "Sword_A")) == "slot 1:0 = Sword_A");
	CHECK(describe({ .kind = ProgressionKind::unequip, .character = "Maelle", .slot_type = 2, .index = 1 })
		  == "unequip Maelle slot 2:1");
	CHECK(parameters_text({ .kind = ProgressionKind::customization, .name = "Skin_A", .other = "Face_B" })
		  == "skin Skin_A, face Face_B");
	CHECK(parameters_text({ .kind = ProgressionKind::customization, .name = "Skin_A" }) == "skin Skin_A");
	CHECK(parameters_text({ .kind = ProgressionKind::customization, .name = {}, .other = "Face_B" }) == "face Face_B");
	CHECK(parameters_text({ .kind = ProgressionKind::customization }).empty());
	CHECK(describe(named(ProgressionKind::skill_learnt, "Lune", "/Game/Skills/DA_Skill_Fire.DA_Skill_Fire"))
		  == "skill learnt Lune DA_Skill_Fire");
	CHECK(parameters_text(named(ProgressionKind::skill_off, "Lune", "/Game/Skills/DA_Skill_Ice")) == "DA_Skill_Ice");
	CHECK(describe({ .kind = ProgressionKind::skill_slotted,
			  .character = "Lune",
			  .name = "/Game/DA_Skill_Fire.DA_Skill_Fire",
			  .index = 2 })
		  == "skill slotted Lune DA_Skill_Fire at 2");
	CHECK(describe({ .kind = ProgressionKind::set_worn, .character = "Gustave", .name = "Ice build" })
		  == "set worn Gustave \"Ice build\"");
	CHECK(describe({ .kind = ProgressionKind::set_renamed, .name = "Fire build", .other = "Ice build" })
		  == "set renamed \"Fire build\" to \"Ice build\"");
	CHECK(describe({ .kind = ProgressionKind::weapon_upgrade, .name = "Sword_A" }) == "weapon upgrade Sword_A");
	CHECK(to_string(ProgressionKind::tint_upgrade) == "tint upgrade");
	CHECK(to_string(Progression::State::echo_run) == "echo, run again");
	CHECK(to_string(Progression::State::echo_skipped) == "echo, skipped");
	CHECK(is_relative(ProgressionKind::lumina_point));
	CHECK(is_relative(ProgressionKind::weapon_upgrade));
	CHECK(is_relative(ProgressionKind::tint_upgrade));
	CHECK_FALSE(is_relative(ProgressionKind::equip));
	CHECK_FALSE(is_relative(ProgressionKind::set_saved));
}
