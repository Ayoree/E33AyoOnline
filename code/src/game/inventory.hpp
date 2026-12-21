#pragma once

#include "replicator.hpp"
#include "subsystem.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

// The party's one inventory, changed by every player: each outermost call of the inventory manager's writers, and a
// merchant's stock after a purchase, run again on every machine in host order. No UE: the game side is an
// InventoryGame.
namespace e33::game
{

// One call of a writer of the inventory manager (AC_jRPG_InventoryManager_C), as another machine runs it again.
struct ItemChange
{
	enum class Kind : std::uint8_t
	{
		add, // AddItemToInventory
		add_instance, // AddItemInstanceToInventory: the add, then the gear's level
		remove, // RemoveItemFromInventory
		receive_gold, // ReceiveGold
		spend_gold, // TrySpendGold
		refill, // RefillConsumables
	};

	Kind kind = Kind::add;
	std::string item; // the adds and the remove
	std::int32_t amount = 0; // items, or gold
	std::int32_t encounter_level = -1; // the adds' loot context; -1: none
	std::int32_t gear_level = 0; // add_instance of a gear item; 0: none
	bool keep_empty_stack = false; // remove
	friend bool operator==(const ItemChange&, const ItemChange&) = default;
};

// A merchant's remaining stock, every row of its table, as a purchase saved it in GI.MerchantStates.
struct Stock
{
	std::string merchant; // its serializable component's GlobalObjectID
	std::vector<std::pair<std::string, std::int32_t>> rows; // the row's name, its remaining count
	friend bool operator==(const Stock&, const Stock&) = default;
};

// What the inventory needs from the game. Game thread.
class InventoryGame
{
public:
	InventoryGame() = default;
	InventoryGame(const InventoryGame&) = delete;
	InventoryGame& operator=(const InventoryGame&) = delete;
	virtual ~InventoryGame() = default;

	// An inventory manager exists: a change can be applied now.
	[[nodiscard]] virtual bool ready() = 0;
	// Runs the change's writer on the manager; false when it could not, or failed (a spend without enough gold).
	virtual bool apply(const ItemChange& change) = 0;
	// Writes every row into the merchant's remaining stock, an empty entry made first when it has none.
	virtual bool write_stock(const Stock& stock) = 0;
	// Another player's gold change ran here: `change` is its amount, negative for a spend. The game's gold counters
	// show the new amount.
	virtual void show_gold(std::int32_t change) = 0;
};

inline constexpr std::size_t inventory_changes_kept = 32;
inline constexpr std::size_t max_waiting_changes = 1024;
inline constexpr std::size_t max_inventory_name = 1024; // the bytes of an item's, row's or merchant's name
inline constexpr std::size_t max_stock_rows = 1024;

class Inventory final : public Subsystem
{
public:
	static constexpr std::uint8_t subsystem_id = 5;

	enum class State : std::uint8_t
	{
		sent, // made here
		applied,
		echo, // made here, come back from the host and skipped
		failed,
		waiting, // for an inventory manager
		dropped, // waiting past the limit, or when this machine started over from a snapshot
	};
	struct Record
	{
		net::PlayerId origin = net::host_player;
		std::uint32_t number = 0; // the origin's
		std::optional<ItemChange::Kind> kind; // nullopt: a merchant's stock
		std::string name; // the item, or the merchant
		std::int32_t amount = 0; // items or gold; a stock's rows
		State state = State::sent;
		friend bool operator==(const Record&, const Record&) = default;
	};
	struct View
	{
		std::vector<Record> changes; // the newest first
		std::uint64_t sent = 0; // this machine's own: events from the host, requests from a client
		std::uint64_t applied = 0;
		std::uint64_t echoes = 0;
		std::uint64_t failed = 0;
		std::size_t waiting = 0;
		std::uint64_t dropped = 0;
		std::uint64_t malformed = 0;
		std::uint64_t skipped = 0; // the game's own writers skipped in a cinematic's copy
		friend bool operator==(const View&, const View&) = default;
	};

	// `in_copy`: this machine plays another machine's cinematic.
	Inventory(Replicator& replicator, InventoryGame& game, std::function<bool()> in_copy);

	[[nodiscard]] std::uint8_t id() const noexcept override
	{
		return subsystem_id;
	}
	[[nodiscard]] std::string_view name() const noexcept override
	{
		return "inventory";
	}

	// The hooks. They call nothing in the game.
	// A writer's call starts: what it does, and whether the manager dispatches its changes now
	// (ShouldDispatchModifications). Only a call outside any other is a change; the calls nested in it are its
	// consequences, which running it again reproduces. True: the call is to be skipped, a change the game makes in a
	// cinematic's copy, which the origin's would make a second time; it still ends with writer_ended.
	[[nodiscard]] bool writer_started(ItemChange change, bool dispatch);
	// The call ends; `success` is TrySpendGold's Success, true for the others. An outermost call is sent when it is not
	// this subsystem's own, dispatched, outside every scope and, for a spend, a success.
	void writer_ended(bool success);
	// A scope (the shared battle's rewards, progression, the party heal) starts or ends: the writers inside it are
	// this machine's own.
	void scope_started();
	void scope_ended();
	// A purchase from a merchant succeeded: its whole stock as the purchase saved it.
	void stock_changed(Stock stock);

	// Every tick: the changes waiting for an inventory manager, applied in order once there is one.
	void tick();
	// The waiting changes overflowed and were dropped: the client needs a fresh snapshot. True once.
	[[nodiscard]] bool take_resync_request() noexcept;
	// A writer's call is in progress.
	[[nodiscard]] bool in_writer() const noexcept
	{
		return m_depth != 0;
	}
	// Changes wait for an inventory manager.
	[[nodiscard]] bool holds() const noexcept
	{
		return !m_waiting.empty();
	}

	void on_event(const wire::Event& event) override;
	void on_request(net::PlayerId from, const wire::Request& request) override;
	void reset() override;

	[[nodiscard]] View view() const;

private:
	using Change = std::variant<ItemChange, Stock>;
	struct Pending
	{
		net::PlayerId origin = net::host_player;
		std::uint32_t number = 0;
		Change change;
	};

	void send(const Change& change);
	// Applied now, or after the changes already waiting.
	void receive(Pending pending);
	// Applies the change; the host then sends it on with its origin.
	void settle(const Pending& pending);
	void drop_waiting();
	void record(const Pending& pending, State state);

	Replicator& m_replicator;
	InventoryGame& m_game;
	std::function<bool()> m_in_copy;
	bool m_applying = false;
	std::uint32_t m_depth = 0; // writers' calls in progress
	std::uint32_t m_scopes = 0;
	std::optional<ItemChange> m_outermost; // the outermost call in progress, when it is to be sent
	std::uint32_t m_next = 1; // the number of this machine's next change
	std::uint32_t m_mark = 1; // the first number made since the last start over from a snapshot
	std::deque<Pending> m_waiting;
	bool m_overflowed = false;
	bool m_resync = false;
	std::deque<Record> m_records;
	View m_counts;
};

[[nodiscard]] std::string_view to_string(ItemChange::Kind kind) noexcept;
[[nodiscard]] std::string_view to_string(Inventory::State state) noexcept;
// A record as the dev window shows it: its change ("stock" for a merchant's), and its amount with the unit ("3",
// "120 gold", "12 rows"; empty for a refill).
[[nodiscard]] std::string_view change_text(const Inventory::Record& record) noexcept;
[[nodiscard]] std::string amount_text(const Inventory::Record& record);

} // namespace e33::game
