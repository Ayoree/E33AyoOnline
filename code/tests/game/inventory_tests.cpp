// The shared inventory over an in-memory host and clients.
#include "replication_harness.hpp"

#include "inventory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

using namespace e33::game;
using e33::tests::bytes_of;
using e33::tests::Peer;
using e33::tests::Star;
using e33::tests::Wires;
namespace net = e33::net;

namespace
{

ItemChange add(std::string item, std::int32_t amount = 1)
{
	return { .kind = ItemChange::Kind::add, .item = std::move(item), .amount = amount };
}

ItemChange gold_change(ItemChange::Kind kind, std::int32_t amount)
{
	return { .kind = kind, .item = {}, .amount = amount };
}

// The inventory manager. Its writers go through the hooks, as in the game: the subsystem hears its own calls.
class FakeInventory final : public InventoryGame
{
public:
	std::map<std::string, std::int32_t> items;
	std::map<std::string, std::int32_t> levels;
	std::int32_t gold = 0;
	int refills = 0;
	std::map<std::string, std::map<std::string, std::int32_t>> stock;
	int stock_writes = 0;
	// An add of one of these also gives this much gold, inside it: a duplicate gear item's
	std::map<std::string, std::int32_t> duplicate_gold;
	bool manager = true;
	bool dispatch = true;
	std::vector<ItemChange> applied; // what the subsystem ran here
	std::vector<std::int32_t> shown; // the gold changes shown here
	Inventory* inventory = nullptr;

	bool ready() override
	{
		return manager;
	}
	bool apply(const ItemChange& change) override
	{
		applied.push_back(change);
		return call(change);
	}
	bool write_stock(const Stock& written) override
	{
		auto& rows = stock[written.merchant];
		for (const auto& [row, remaining] : written.rows)
		{
			rows[row] = remaining;
		}
		++stock_writes;
		return true;
	}
	void show_gold(std::int32_t change) override
	{
		shown.push_back(change);
	}

	// The game itself calls a writer
	bool play(const ItemChange& change)
	{
		return call(change);
	}
	// A snapshot's load: the other machine's inventory, no writer called
	void load(const FakeInventory& from)
	{
		items = from.items;
		levels = from.levels;
		gold = from.gold;
		stock = from.stock;
	}

private:
	bool call(const ItemChange& change)
	{
		// Skipped, the call runs its post hook alone
		if (inventory->writer_started(change, dispatch))
		{
			inventory->writer_ended(false);
			return false;
		}
		bool success = true;
		switch (change.kind)
		{
			case ItemChange::Kind::add:
				items[change.item] += change.amount;
				if (const auto found = duplicate_gold.find(change.item); found != duplicate_gold.end())
				{
					call(gold_change(ItemChange::Kind::receive_gold, found->second));
				}
				break;
			case ItemChange::Kind::add_instance:
				call(add(change.item, change.amount));
				levels[change.item] = std::max(levels[change.item], change.gear_level);
				break;
			case ItemChange::Kind::remove:
				items[change.item] -= change.amount;
				if (items[change.item] <= 0 && !change.keep_empty_stack)
				{
					items.erase(change.item);
				}
				break;
			case ItemChange::Kind::receive_gold:
				gold += change.amount;
				break;
			case ItemChange::Kind::spend_gold:
				success = gold >= change.amount;
				if (success)
				{
					gold -= change.amount;
				}
				break;
			case ItemChange::Kind::refill:
				++refills;
				break;
		}
		inventory->writer_ended(success);
		return success;
	}
};

struct InventoryPeer
{
	explicit InventoryPeer(Peer& peer)
		: inventory(peer.replicator, game,
			  [this]
			  {
				  return in_copy;
			  })
	{
		game.inventory = &inventory;
		peer.replicator.add(inventory);
	}
	FakeInventory game;
	bool in_copy = false; // another machine's cinematic plays here
	Inventory inventory;
};

struct InventoryStar
{
	InventoryStar()
	{
		star.join(star.client(0));
		star.join(star.client(1));
	}
	std::array<InventoryPeer*, 3> all()
	{
		return { &host, &first, &second };
	}
	Star star;
	InventoryPeer host{ star.host };
	InventoryPeer first{ star.client(0) };
	InventoryPeer second{ star.client(1) };
};

std::uint64_t requests_in(Peer& host)
{
	for (const auto& row : host.replicator.view().subsystems)
	{
		if (row.name == "inventory")
		{
			return row.requests_in;
		}
	}
	return 0;
}

} // namespace

TEST_CASE("an inventory change the host's game makes reaches every client once", "[game][inventory]")
{
	InventoryStar world;
	world.host.game.play(add("Potion", 2));
	world.star.deliver();
	for (const InventoryPeer* client : { &world.first, &world.second })
	{
		CHECK(client->game.items.at("Potion") == 2);
		CHECK(client->game.applied.size() == 1);
		const Inventory::View view = client->inventory.view();
		CHECK(view.applied == 1);
		CHECK(view.sent == 0); // applying it sent nothing back
		REQUIRE(view.changes.size() == 1);
		CHECK(view.changes[0].origin == net::host_player);
		CHECK(view.changes[0].number == 1);
		CHECK(view.changes[0].kind == ItemChange::Kind::add);
		CHECK(view.changes[0].name == "Potion");
		CHECK(view.changes[0].state == Inventory::State::applied);
	}
	CHECK(requests_in(world.star.host) == 0);
	CHECK(world.host.inventory.view().sent == 1);
}

TEST_CASE(
	"a client's change reaches the host and the other client, and is not run twice at its origin", "[game][inventory]")
{
	InventoryStar world;
	world.first.game.play(add("Potion"));
	world.star.deliver();
	CHECK(world.host.game.items.at("Potion") == 1);
	CHECK(world.second.game.items.at("Potion") == 1);
	CHECK(world.second.inventory.view().changes[0].origin == 1);
	CHECK(world.first.game.items.at("Potion") == 1);
	CHECK(world.first.game.applied.empty());
	const Inventory::View view = world.first.inventory.view();
	CHECK(view.sent == 1);
	CHECK(view.echoes == 1);
	REQUIRE(view.changes.size() == 1);
	CHECK(view.changes[0].state == Inventory::State::echo);
}

TEST_CASE("a change's line is not taken by a line of an earlier session", "[game][inventory]")
{
	InventoryStar world;
	Peer& client = world.star.client(0);
	// This machine hosted a session first: its line of that session has the host's origin and number 1
	client.replicator.start_host(1);
	world.first.game.play(add("Earlier"));
	world.star.wires.packets.clear();
	client.replicator.start_client(client.id);
	world.star.join(client);

	world.host.game.play(add("Potion"));
	world.star.deliver();
	const Inventory::View view = world.first.inventory.view();
	REQUIRE(view.changes.size() == 2);
	CHECK(view.changes[0].name == "Potion");
	CHECK(view.changes[0].state == Inventory::State::applied);
	CHECK(view.changes[1].name == "Earlier");
	CHECK(view.changes[1].state == Inventory::State::sent);
}

TEST_CASE("every kind and a stock travel with their parameters and run again elsewhere", "[game][inventory]")
{
	InventoryStar world;
	world.host.game.gold = 100;
	world.first.game.gold = 100;
	const std::vector<ItemChange> changes{
		{ .kind = ItemChange::Kind::add, .item = "Potion", .amount = 3, .encounter_level = 7 },
		{ .kind = ItemChange::Kind::add_instance,
			.item = "Sword",
			.amount = 1,
			.encounter_level = -1,
			.gear_level = 12 },
		{ .kind = ItemChange::Kind::remove, .item = "Potion", .amount = 3, .keep_empty_stack = true },
		gold_change(ItemChange::Kind::receive_gold, 250),
		gold_change(ItemChange::Kind::spend_gold, 30),
		{ .kind = ItemChange::Kind::refill, .item = {} },
	};
	for (const ItemChange& change : changes)
	{
		world.host.game.play(change);
	}
	const Stock stock{ "Merchant_Gestral", { { "Potion", 2 }, { "Sword", 0 } } };
	world.host.inventory.stock_changed(stock);
	world.star.deliver();

	CHECK(world.first.game.applied == changes);
	CHECK(world.first.game.items == world.host.game.items);
	CHECK(world.first.game.items.at("Potion") == 0); // the empty stack kept
	CHECK(world.first.game.levels.at("Sword") == 12);
	CHECK(world.first.game.gold == 320);
	CHECK(world.first.game.refills == 1);
	CHECK(world.first.game.stock.at("Merchant_Gestral")
		  == std::map<std::string, std::int32_t>{ { "Potion", 2 }, { "Sword", 0 } });
	CHECK(world.first.inventory.view().applied == 7);
	CHECK(world.first.inventory.view().changes[0].amount == 2); // the stock's rows
}

TEST_CASE(
	"a change the host makes while a client loads its join snapshot reaches it after the cut", "[game][inventory]")
{
	Star star(1);
	InventoryPeer host(star.host);
	InventoryPeer client(star.client(0));
	star.client(0).replicator.hold();
	star.deliver();

	host.game.play(add("Before"));
	const SnapshotCut cut = star.host.replicator.cut();
	client.game.load(host.game);
	host.game.play(add("After"));
	star.deliver();
	star.client(0).replicator.cut_received(cut);
	star.deliver();
	star.client(0).replicator.in_game();

	CHECK(client.game.items == std::map<std::string, std::int32_t>{ { "After", 1 }, { "Before", 1 } });
	REQUIRE(client.game.applied.size() == 1);
	CHECK(client.game.applied[0].item == "After");
}

TEST_CASE(
	"only the outermost writer's call is a change: the ones nested in it are its consequences", "[game][inventory]")
{
	InventoryStar world;
	for (InventoryPeer* peer : world.all())
	{
		peer->game.duplicate_gold["Sword"] = 50;
	}
	world.host.game.play(add("Sword"));
	world.star.deliver();
	CHECK(world.host.inventory.view().sent == 1);
	CHECK(world.first.game.applied == std::vector{ add("Sword") });
	CHECK(world.first.game.gold == 50);
	CHECK(world.first.game.items.at("Sword") == 1);

	// A client's add_instance holds its own add: one change too
	world.first.game.play({ .kind = ItemChange::Kind::add_instance, .item = "Shield", .amount = 1, .gear_level = 4 });
	world.star.deliver();
	CHECK(world.first.inventory.view().sent == 1);
	REQUIRE(world.host.game.applied.size() == 1);
	CHECK(world.host.game.applied[0].kind == ItemChange::Kind::add_instance);
	CHECK(world.second.game.levels.at("Shield") == 4);
}

TEST_CASE("inventory and merchant stock changes stay local outside a session", "[game][inventory]")
{
	Wires wires;
	Peer alone(wires, net::host_player);
	InventoryPeer peer(alone);
	peer.game.play(add("Potion"));
	peer.inventory.stock_changed({ "Merchant", { { "Potion", 1 } } });
	CHECK(wires.packets.empty());
	CHECK(peer.inventory.view().sent == 0);
}

TEST_CASE(
	"a writer with the dispatch off, inside a scope, or a failed spend is this machine's own", "[game][inventory]")
{
	InventoryStar world;

	world.host.game.dispatch = false;
	world.host.game.play(add("Entitlement"));
	world.host.game.dispatch = true;

	world.host.inventory.scope_started();
	world.host.game.play(add("Reward"));
	world.host.inventory.scope_started();
	world.host.game.play(add("Reward"));
	world.host.inventory.scope_ended();
	world.host.game.play(add("Reward"));
	world.host.inventory.scope_ended();
	world.host.game.play(add("Loot"));

	CHECK_FALSE(world.host.game.play(gold_change(ItemChange::Kind::spend_gold, 10)));
	world.star.deliver();

	CHECK(world.first.game.applied == std::vector{ add("Loot") });
	CHECK(world.second.game.items == std::map<std::string, std::int32_t>{ { "Loot", 1 } });
	CHECK(world.host.inventory.view().sent == 1);
}

TEST_CASE("while another machine's cinematic plays here the game's own changes are skipped; applies and scopes run",
	"[game][inventory]")
{
	InventoryStar world;
	world.first.in_copy = true;
	CHECK_FALSE(world.first.game.play(add("Lantern")));
	CHECK_FALSE(world.first.game.play(gold_change(ItemChange::Kind::receive_gold, 30)));
	CHECK(world.first.game.items.empty());
	CHECK(world.first.game.gold == 0);
	CHECK(world.first.inventory.view().skipped == 2);

	// A load's call (no dispatch) and a scope's run as they are
	world.first.game.dispatch = false;
	CHECK(world.first.game.play(add("Entitlement")));
	world.first.game.dispatch = true;
	world.first.inventory.scope_started();
	CHECK(world.first.game.play(add("Reward")));
	world.first.inventory.scope_ended();

	// The origin's change runs here, its nested calls too
	world.host.game.duplicate_gold["Lantern"] = 5;
	world.second.game.duplicate_gold["Lantern"] = 5;
	world.first.game.duplicate_gold["Lantern"] = 5;
	world.host.game.play(add("Lantern"));
	world.star.deliver();
	CHECK(world.first.game.items
		  == std::map<std::string, std::int32_t>{ { "Entitlement", 1 }, { "Reward", 1 }, { "Lantern", 1 } });
	CHECK(world.first.game.gold == 5);
	CHECK(world.first.inventory.view().skipped == 2);
	CHECK(world.first.inventory.view().sent == 0);

	// The copy over, its changes go again
	world.first.in_copy = false;
	CHECK(world.first.game.play(add("Lantern")));
	world.star.deliver();
	CHECK(world.second.game.items.at("Lantern") == 2);
}

TEST_CASE("a change that fails at the replay is warned about and counted", "[game][inventory]")
{
	InventoryStar world;
	world.host.game.gold = 100;
	world.second.game.gold = 100;
	world.host.game.play(gold_change(ItemChange::Kind::spend_gold, 50));
	world.star.deliver();
	CHECK(world.second.game.gold == 50);
	CHECK(world.first.game.gold == 0);
	const Inventory::View view = world.first.inventory.view();
	CHECK(view.failed == 1);
	CHECK(view.applied == 0);
	CHECK(view.changes[0].state == Inventory::State::failed);

	// The host sends on only what it ran: the other clients stay as the host is
	world.first.game.gold = 10;
	world.first.game.play(gold_change(ItemChange::Kind::spend_gold, 10));
	world.host.game.gold = 0;
	world.star.deliver();
	CHECK(world.host.inventory.view().failed == 1);
	CHECK(world.second.game.gold == 50);
	CHECK(world.second.game.applied.size() == 1);
}

TEST_CASE("another player's gold change is shown where it runs; this machine's own and a failed one are not",
	"[game][inventory]")
{
	InventoryStar world;
	for (InventoryPeer* peer : world.all())
	{
		peer->game.gold = 100;
	}
	world.host.game.play(gold_change(ItemChange::Kind::spend_gold, 30));
	world.first.game.play(gold_change(ItemChange::Kind::receive_gold, 50));
	world.first.game.play(add("Potion"));
	world.star.deliver();
	CHECK(world.host.game.shown == std::vector{ 50 });
	CHECK(world.first.game.shown == std::vector{ -30 });
	CHECK(world.second.game.shown == std::vector{ -30, 50 });

	world.second.game.gold = 0;
	world.host.game.play(gold_change(ItemChange::Kind::spend_gold, 70));
	world.star.deliver();
	CHECK(world.first.game.shown == std::vector{ -30, -70 });
	CHECK(world.second.game.shown == std::vector{ -30, 50 }); // it failed here
	CHECK(world.second.inventory.view().failed == 1);

	// A client's own change, run again after a snapshot wiped it, is not another player's
	world.second.game.gold = 100;
	Peer& client = world.star.client(0);
	world.first.game.play(gold_change(ItemChange::Kind::spend_gold, 5));
	client.replicator.hold();
	client.replicator.cut_received(world.star.host.replicator.cut());
	world.first.game.load(world.host.game);
	world.star.deliver();
	client.replicator.in_game();
	CHECK(world.first.game.applied.back() == gold_change(ItemChange::Kind::spend_gold, 5));
	CHECK(world.first.game.shown == std::vector{ -30, -70 });
	CHECK(world.second.game.shown == std::vector{ -30, 50, -5 });
}

TEST_CASE("a malformed inventory request is dropped", "[game][inventory]")
{
	InventoryStar world;
	Peer& client = world.star.client(0);
	CHECK(client.replicator.request(world.first.inventory, 1, bytes_of({ 0 }))); // number 0
	CHECK(client.replicator.request(world.first.inventory, 1, bytes_of({ 1, 2, 'A' }))); // cut short
	CHECK(client.replicator.request(world.first.inventory, 5, bytes_of({ 1, 0 }))); // a refill with more after it
	CHECK(client.replicator.request(world.first.inventory, 2, bytes_of({ 1, 1, 'A', 2, 2 }))); // a flag of 2
	CHECK(client.replicator.request(world.first.inventory, 9, bytes_of({ 1 }))); // no such type
	world.star.deliver();
	CHECK(world.host.inventory.view().malformed == 5);
	CHECK(world.host.game.applied.empty());
	CHECK(world.second.game.applied.empty());
}

TEST_CASE("a client runs the echo of a change it made before it started over from a snapshot", "[game][inventory]")
{
	InventoryStar world;
	Peer& client = world.star.client(0);
	// The host takes a resync's snapshot before the client's request reaches it: the load wipes the change here
	world.first.game.play(add("Before"));
	client.replicator.hold();
	client.replicator.cut_received(world.star.host.replicator.cut());
	world.first.game.load(world.host.game);
	world.star.deliver();
	client.replicator.in_game();
	CHECK(world.first.game.items.at("Before") == 1);
	CHECK(world.first.game.applied == std::vector{ add("Before") });
	CHECK(world.first.inventory.view().changes[0].state == Inventory::State::applied);

	// One made since is not run again
	world.first.game.play(add("After"));
	world.star.deliver();
	CHECK(world.first.game.items.at("After") == 1);
	CHECK(world.first.inventory.view().echoes == 1);
	CHECK(world.host.game.items == world.first.game.items);
	CHECK(world.second.game.items == world.first.game.items);
}

TEST_CASE("two clients adding and spending at once end equal everywhere", "[game][inventory]")
{
	InventoryStar world;
	for (InventoryPeer* peer : world.all())
	{
		peer->game.gold = 100;
	}
	world.first.game.play(add("Potion"));
	world.first.game.play(gold_change(ItemChange::Kind::spend_gold, 20));
	world.second.game.play(add("Potion", 2));
	world.second.game.play(gold_change(ItemChange::Kind::spend_gold, 30));
	world.host.game.play(add("Potion"));
	world.star.deliver();
	for (const InventoryPeer* peer : world.all())
	{
		CHECK(peer->game.items.at("Potion") == 4);
		CHECK(peer->game.gold == 50);
	}
}

TEST_CASE("changes wait for an inventory manager and run in order once there is one", "[game][inventory]")
{
	InventoryStar world;
	world.first.game.manager = false;
	world.host.game.play(add("Potion", 2));
	world.host.game.play({ .kind = ItemChange::Kind::remove, .item = "Potion", .amount = 1 });
	world.host.game.play(add("Tint"));
	world.star.deliver();
	CHECK(world.first.game.applied.empty());
	CHECK(world.first.inventory.view().waiting == 3);
	CHECK(world.first.inventory.view().changes[0].state == Inventory::State::waiting);

	// Back, but one more comes before the tick: it goes after those waiting
	world.first.game.manager = true;
	world.host.game.play(add("Shard"));
	world.star.deliver();
	CHECK(world.first.game.applied.empty());
	world.first.inventory.tick();
	REQUIRE(world.first.game.applied.size() == 4);
	CHECK(world.first.game.applied[1].kind == ItemChange::Kind::remove);
	CHECK(world.first.game.applied[3].item == "Shard");
	CHECK(world.first.game.items == world.host.game.items);
	const Inventory::View view = world.first.inventory.view();
	CHECK(view.waiting == 0);
	CHECK(view.applied == 4);
	REQUIRE(view.changes.size() == 4);
	CHECK(std::ranges::all_of(view.changes,
		[](const Inventory::Record& line)
		{
			return line.state == Inventory::State::applied;
		}));
}

TEST_CASE("the host runs a request that waited for its inventory manager, then sends it on", "[game][inventory]")
{
	InventoryStar world;
	world.host.game.manager = false;
	world.first.game.play(add("Potion"));
	world.star.deliver();
	CHECK(world.host.inventory.view().waiting == 1);
	CHECK(world.second.game.items.empty());
	world.host.game.manager = true;
	world.host.inventory.tick();
	world.star.deliver();
	CHECK(world.host.game.items.at("Potion") == 1);
	CHECK(world.second.game.items.at("Potion") == 1);
	CHECK(world.first.game.applied.empty());
}

TEST_CASE("past the limit the waiting changes are dropped and the client asks for a resync", "[game][inventory]")
{
	InventoryStar world;
	world.first.game.manager = false;
	for (std::size_t i = 0; i <= max_waiting_changes; ++i)
	{
		world.host.game.play(add("Potion"));
	}
	world.star.deliver();
	CHECK(world.first.inventory.view().waiting == 0);
	CHECK(world.first.inventory.view().dropped == max_waiting_changes + 1);
	CHECK(world.first.inventory.take_resync_request());
	CHECK_FALSE(world.first.inventory.take_resync_request());
	CHECK_FALSE(world.second.inventory.take_resync_request());

	// Until the fresh snapshot nothing more applies: it would come out of order
	world.first.game.manager = true;
	world.host.game.play(add("Tint"));
	world.star.deliver();
	world.first.inventory.tick();
	CHECK(world.first.game.applied.empty());

	world.star.join(world.star.client(0));
	world.first.game.load(world.host.game);
	world.host.game.play(add("Shard"));
	world.star.deliver();
	CHECK(world.first.game.applied == std::vector{ add("Shard") });
	CHECK(world.first.game.items == world.host.game.items);
}

TEST_CASE("starting over from a snapshot drops the changes waiting: the snapshot holds them", "[game][inventory]")
{
	InventoryStar world;
	world.first.game.manager = false;
	world.host.game.play(add("Potion"));
	world.star.deliver();
	CHECK(world.first.inventory.view().waiting == 1);
	world.star.join(world.star.client(0));
	world.first.game.load(world.host.game);
	world.first.game.manager = true;
	world.first.inventory.tick();
	CHECK(world.first.game.applied.empty());
	CHECK(world.first.game.items.at("Potion") == 1);
	const Inventory::View view = world.first.inventory.view();
	CHECK(view.waiting == 0);
	CHECK(view.dropped == 1);
	CHECK(view.changes[0].state == Inventory::State::dropped);
	CHECK_FALSE(world.first.inventory.take_resync_request());
}

TEST_CASE(
	"a merchant's whole stock reaches everyone, and the last in host order wins, echoes included", "[game][inventory]")
{
	InventoryStar world;
	world.first.inventory.stock_changed({ "Merchant", { { "Potion", 2 }, { "Sword", 0 }, { "Shield", 1 } } });
	world.star.deliver();
	const std::map<std::string, std::int32_t> bought{ { "Potion", 2 }, { "Shield", 1 }, { "Sword", 0 } };
	CHECK(world.host.game.stock.at("Merchant") == bought);
	CHECK(world.second.game.stock.at("Merchant") == bought);
	CHECK(world.first.game.stock_writes == 1); // its own echo, written over what it had

	// Both clients buy at once from a merchant whose panel each had open
	world.first.inventory.stock_changed({ "Merchant", { { "Potion", 1 }, { "Sword", 0 }, { "Shield", 1 } } });
	world.second.inventory.stock_changed({ "Merchant", { { "Potion", 2 }, { "Sword", 0 }, { "Shield", 0 } } });
	world.star.deliver();
	const std::map<std::string, std::int32_t> last{ { "Potion", 2 }, { "Shield", 0 }, { "Sword", 0 } };
	for (const InventoryPeer* peer : world.all())
	{
		CHECK(peer->game.stock.at("Merchant") == last);
	}
	CHECK(world.first.inventory.view().echoes == 0);
}

TEST_CASE("a change's line names its change and the amount's unit, for the dev window", "[game][inventory]")
{
	const auto line = [](std::optional<ItemChange::Kind> kind, std::int32_t amount)
	{
		return Inventory::Record{ .origin = 1,
			.number = 7,
			.kind = kind,
			.name = "Potion",
			.amount = amount,
			.state = Inventory::State::applied };
	};
	CHECK(change_text(line(ItemChange::Kind::add, 3)) == "add");
	CHECK(amount_text(line(ItemChange::Kind::add, 3)) == "3");
	CHECK(change_text(line(ItemChange::Kind::add_instance, 1)) == "add instance");
	CHECK(amount_text(line(ItemChange::Kind::remove, 2)) == "2");
	CHECK(amount_text(line(ItemChange::Kind::receive_gold, 120)) == "120 gold");
	CHECK(change_text(line(ItemChange::Kind::spend_gold, 45)) == "spend gold");
	CHECK(amount_text(line(ItemChange::Kind::spend_gold, 45)) == "45 gold");
	CHECK(amount_text(line(ItemChange::Kind::refill, 0)).empty());
	CHECK(change_text(line(std::nullopt, 12)) == "stock");
	CHECK(amount_text(line(std::nullopt, 12)) == "12 rows");
	CHECK(amount_text(line(std::nullopt, 1)) == "1 row");
}
