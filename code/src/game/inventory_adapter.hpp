#pragma once

#include "game_adapter.hpp"
#include "inventory.hpp"
#include "reflected.hpp"

#include <e33/ue/hooks.hpp>
#include <e33/ue/maps.hpp>
#include <e33/ue/objects.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

// The inventory's game side: the hooks on the inventory manager's writers, the scopes and a purchase, which only read
// and hand what they read to the subsystem; a change run again through the world controller's inventory manager; a
// merchant's stock in the GameInstance. Game thread only.
namespace e33::game
{

class InventoryAdapter final : public InventoryGame
{
public:
	using AddHook = std::function<void(std::wstring_view path, ue::Pre pre, ue::Post post)>;

	explicit InventoryAdapter(GameAdapter& game);

	void attach(Inventory& inventory) noexcept
	{
		m_inventory = &inventory;
	}
	void add_hooks(const AddHook& add);

	[[nodiscard]] bool ready() override;
	bool apply(const ItemChange& change) override;
	bool write_stock(const Stock& stock) override;
	void show_gold(std::int32_t change) override;

	// Every tick, after the replicator's: the gold changes shown, and the corner's counter faded and taken down.
	void tick(std::uint64_t now_us, bool in_battle);

private:
	struct Stocks
	{
		ue::maps::Map merchants; // GI.MerchantStates: FName -> S_MerchantSaveData
		ue::maps::Map rows; // S_MerchantSaveData.RemainingItems: FName -> int32
	};

	// The writer's call as a change, read in its pre hook; nullopt when a parameter cannot be read.
	[[nodiscard]] std::optional<ItemChange> change_of(ItemChange::Kind kind, const ue::Call& call);
	// The merchant's whole remaining stock, as the purchase just saved it.
	[[nodiscard]] std::optional<Stock> stock_of(ue::UObject* merchant);
	[[nodiscard]] ue::UObject* manager();
	[[nodiscard]] ue::UObject* component_of(ue::UObject* actor, std::wstring_view klass);
	[[nodiscard]] const Stocks* stocks();
	// The merchant's level on the inventory's instance of the gear, as MergeItem gives it.
	bool upgrade(ue::FName item, std::int32_t level);
	bool call(ue::Frame* frame, ue::UObject* object);
	[[nodiscard]] std::optional<ue::FName> name(const std::string& text);
	// Every gold counter that shows the gold held (a merchant's panel, the game menu's pages, the corner's) counts to
	// `gold`; true when a merchant's panel is open, its own counter showing it.
	bool count_to(std::int32_t gold);
	// The game's gold counter in the screen's corner, counting from `from` to `gold`.
	void show_counter(std::int32_t from, std::int32_t gold, std::uint64_t now_us);
	// The pause menu, the game menu, a rest point's menu or a cinematic covers the corner.
	[[nodiscard]] bool covered();

	GameAdapter& m_game;
	Inventory* m_inventory = nullptr;
	Reflected m_reflected;
	ue::Weak m_manager;
	std::optional<Stocks> m_stocks;
	std::optional<std::int32_t> m_gold_change; // the others' gold changes run since the last tick
	ue::Weak m_counter; // the corner's WBP_GoldAmount
	std::uint64_t m_counter_until_us = 0;
};

} // namespace e33::game
