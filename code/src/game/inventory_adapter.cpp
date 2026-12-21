#include "inventory_adapter.hpp"

#include "ue_access.hpp"
#include "viewport_slot.hpp"

#include <e33/ue/fname.hpp>
#include <e33/ue/frame.hpp>
#include <e33/ue/reflection.hpp>

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <expected>
#include <span>
#include <utility>
#include <vector>

namespace e33::game
{

namespace
{

using access::is_a;
using access::warn_once;
using ue::UObject;

constexpr std::wstring_view manager_class
	= L"/Game/jRPGTemplate/Blueprints/Components/AC_jRPG_InventoryManager.AC_jRPG_InventoryManager_C";
constexpr std::wstring_view merchant_class
	= L"/Game/Gameplay/Inventory/Merchant/BP_MerchantComponent.BP_MerchantComponent_C";
constexpr std::wstring_view merchant_id_class
	= L"/Game/Gameplay/Inventory/Merchant/BP_Merchant_SerializableComponent.BP_Merchant_SerializableComponent_C";
constexpr std::wstring_view gear_class = L"BP_ItemInstance_Gear_C";
constexpr std::wstring_view gold_reason = L"Co-op";
constexpr std::wstring_view counter_class = L"/Game/UI/Widgets/InGame_Menu/Sub_Widget/WBP_GoldAmount.WBP_GoldAmount_C";
constexpr std::wstring_view counter_name = L"WBP_GoldAmount_C";
constexpr std::wstring_view merchant_panel_name = L"WBP_Merchant_Panel_C";
// The widgets whose counter shows the gold held; the victory's loot box shows the battle's gain on its own
constexpr std::array<std::wstring_view, 3> purse_hosts{
	merchant_panel_name,
	L"WBP_GM_TeamOverview3D_Page_C",
	L"WBP_Items_Panel_C",
};
constexpr std::wstring_view widget_library = L"/Script/UMG.WidgetBlueprintLibrary";

// The corner's counter: shown this long after the last change, its count taking the first second, then
// faded out over the last part; at the top right, in the viewport's DPI-scaled units
constexpr std::uint64_t counter_shown_us = 4'000'000;
constexpr std::uint64_t counter_fade_us = 400'000;
constexpr double counter_margin_x = 60.0;
constexpr double counter_margin_y = 40.0;
constexpr std::int32_t counter_z_order = 10;

struct Writer
{
	std::wstring_view function;
	ItemChange::Kind kind;
};

constexpr std::array writers{
	Writer{ L"AddItemToInventory", ItemChange::Kind::add },
	Writer{ L"AddItemInstanceToInventory", ItemChange::Kind::add_instance },
	Writer{ L"RemoveItemFromInventory", ItemChange::Kind::remove },
	Writer{ L"ReceiveGold", ItemChange::Kind::receive_gold },
	Writer{ L"TrySpendGold", ItemChange::Kind::spend_gold },
	Writer{ L"RefillConsumables", ItemChange::Kind::refill },
};

// The scopes: a writer called inside one is this machine's own. The menus' spends before a progression call are sent,
// then progression sends the call
constexpr std::array<std::wstring_view, 4> scopes{
	// The shared battle, which every machine runs
	L"/Game/jRPGTemplate/Blueprints/Components/AC_jRPG_BattleManager.AC_jRPG_BattleManager_C:ReceiveBattleRewards",
	L"/Game/jRPGTemplate/Blueprints/Components/AC_jRPG_BattleManager.AC_jRPG_BattleManager_C:"
	L"TryFlushBattleStateToGameState",
	L"/Game/jRPGTemplate/Blueprints/Components/AC_jRPG_BattleManager.AC_jRPG_BattleManager_C:"
	L"TryStealConsumableFromPlayer",
	// It spends and swaps its consumables inside itself, and progression replays it whole
	L"/Game/Gameplay/Pictos/BP_ItemUpgradeSystem.BP_ItemUpgradeSystem_C:UpgradeShardToNextLevel",
};

// S_MerchantSaveData: RemainingItems, a TMap<FName, int32>
constexpr ue::TypeSpec merchant_state{ ue::TypeKind::structure, 0x50, false, L"S_MerchantSaveData" };

std::wstring hook_path(std::wstring_view klass, std::wstring_view function)
{
	return std::wstring(klass) + L":" + std::wstring(function);
}

template<typename T> std::span<const std::byte> bytes_of(const T& value)
{
	return std::as_bytes(std::span(&value, 1));
}

std::string text_of(ue::FName name)
{
	return core::text::to_utf8(ue::names::to_string(name));
}

} // namespace

InventoryAdapter::InventoryAdapter(GameAdapter& game) : m_game(game)
{}

void InventoryAdapter::add_hooks(const AddHook& add)
{
	for (const Writer& writer : writers)
	{
		add(
			hook_path(manager_class, writer.function),
			[this, kind = writer.kind](ue::Call& call)
			{
				const std::optional<ItemChange> change = change_of(kind, call);
				const bool dispatch
					= m_reflected.read_bool(call.object(), L"ShouldDispatchModifications").value_or(false);
				// A call that cannot be read is not sent, but counts for the depth all the same
				if (m_inventory->writer_started(
						change.value_or(ItemChange{ .kind = kind, .item = {} }), change && dispatch))
				{
					call.skip();
				}
			},
			[this, kind = writer.kind](ue::Call& call)
			{
				const bool* success = kind == ItemChange::Kind::spend_gold ? call.param<bool>(L"Success") : nullptr;
				m_inventory->writer_ended(kind != ItemChange::Kind::spend_gold || (success != nullptr && *success));
			});
	}
	for (const std::wstring_view scope : scopes)
	{
		add(
			scope,
			[this](ue::Call&)
			{
				m_inventory->scope_started();
			},
			[this](ue::Call&)
			{
				m_inventory->scope_ended();
			});
	}
	add(hook_path(merchant_class, L"TryBuyItem"), {},
		[this](ue::Call& call)
		{
			const bool* bought = call.result<bool>();
			if (bought == nullptr || !*bought)
			{
				return;
			}
			if (std::optional<Stock> stock = stock_of(call.object()))
			{
				m_inventory->stock_changed(std::move(*stock));
			}
		});
}

std::optional<ItemChange> InventoryAdapter::change_of(ItemChange::Kind kind, const ue::Call& call)
{
	ItemChange change{ .kind = kind, .item = {} };
	const auto* amount = call.param<std::int32_t>(
		kind == ItemChange::Kind::receive_gold || kind == ItemChange::Kind::spend_gold ? L"GoldAmount" : L"Amount");
	// S_LootContext is one int32, EncounterLevel
	const auto* context = static_cast<const std::int32_t*>(call.param_address(L"LootContext"));
	switch (kind)
	{
		case ItemChange::Kind::add:
		{
			const auto* item = call.param<ue::FName>(L"ItemHardcodedName");
			if (item == nullptr || amount == nullptr || context == nullptr)
			{
				return std::nullopt;
			}
			change.item = text_of(*item);
			change.amount = *amount;
			change.encounter_level = *context;
			return change;
		}
		case ItemChange::Kind::add_instance:
		{
			UObject* const* instance = call.param<UObject*>(L"ItemInstance");
			if (instance == nullptr || *instance == nullptr || amount == nullptr || context == nullptr)
			{
				return std::nullopt;
			}
			const std::optional<ue::FName> item = m_reflected.read<ue::FName>(*instance, L"ItemDefinitionID");
			if (!item)
			{
				return std::nullopt;
			}
			if (is_a(*instance, gear_class))
			{
				const std::optional<std::int32_t> level = m_reflected.read<std::int32_t>(*instance, L"CurrentLevel");
				if (!level)
				{
					return std::nullopt;
				}
				change.gear_level = *level;
			}
			change.item = text_of(*item);
			change.amount = *amount;
			change.encounter_level = *context;
			return change;
		}
		case ItemChange::Kind::remove:
		{
			const auto* item = call.param<ue::FName>(L"ItemHardcodedName");
			const bool* keep = call.param<bool>(L"KeepEmptyStack");
			if (item == nullptr || amount == nullptr || keep == nullptr)
			{
				return std::nullopt;
			}
			change.item = text_of(*item);
			change.amount = *amount;
			change.keep_empty_stack = *keep;
			return change;
		}
		case ItemChange::Kind::receive_gold:
		case ItemChange::Kind::spend_gold:
			if (amount == nullptr)
			{
				return std::nullopt;
			}
			change.amount = *amount;
			return change;
		case ItemChange::Kind::refill:
			return change;
	}
	return std::nullopt;
}

std::optional<Stock> InventoryAdapter::stock_of(UObject* merchant)
{
	ue::Frame* owner_of = m_reflected.frame(merchant, L"GetOwner");
	if (!call(owner_of, merchant))
	{
		return std::nullopt;
	}
	UObject* serializable = component_of(owner_of->get<UObject*>(L"ReturnValue").value_or(nullptr), merchant_id_class);
	if (serializable == nullptr)
	{
		warn_once("inventory: a merchant's owner has no serializable component");
		return std::nullopt;
	}
	const std::optional<ue::FName> id = m_reflected.read<ue::FName>(serializable, L"GlobalObjectID");
	UObject* instance = m_game.game_instance();
	const Stocks* maps = stocks();
	if (!id || maps == nullptr)
	{
		return std::nullopt;
	}
	const void* entry = maps->merchants.find(instance, *id);
	if (entry == nullptr)
	{
		warn_once("inventory: a purchase saved no stock under its merchant's ID");
		return std::nullopt;
	}
	Stock stock{ .merchant = text_of(*id), .rows = {} };
	for (const auto& [row, remaining] : maps->rows.pairs(entry))
	{
		std::int32_t count = 0;
		std::memcpy(&count, remaining, sizeof(count));
		stock.rows.emplace_back(text_of(row), count);
	}
	return stock;
}

UObject* InventoryAdapter::manager()
{
	if (UObject* found = m_manager.get())
	{
		return found;
	}
	UObject* found = component_of(m_game.world_controller(), manager_class);
	m_manager = ue::Weak::from(found);
	return found;
}

UObject* InventoryAdapter::component_of(UObject* actor, std::wstring_view klass)
{
	ue::Frame* component = m_reflected.frame(actor, L"GetComponentByClass");
	const auto* found = ue::reflection::find_class(klass);
	if (component == nullptr || found == nullptr)
	{
		return nullptr;
	}
	component->set<UObject*>(L"ComponentClass", reinterpret_cast<UObject*>(const_cast<ue::UClass*>(found)));
	return call(component, actor) ? component->get<UObject*>(L"ReturnValue").value_or(nullptr) : nullptr;
}

const InventoryAdapter::Stocks* InventoryAdapter::stocks()
{
	if (m_stocks)
	{
		return &*m_stocks;
	}
	const UObject* instance = m_game.game_instance();
	const ue::reflection::Property states
		= instance != nullptr ? ue::reflection::find_property(access::struct_of(instance), L"MerchantStates")
							  : ue::reflection::Property{};
	if (!states)
	{
		warn_once("inventory: no MerchantStates on the GameInstance");
		return nullptr;
	}
	auto merchants = ue::maps::Map::of(states, merchant_state);
	if (!merchants)
	{
		warn_once("inventory: " + merchants.error());
		return nullptr;
	}
	auto rows = ue::maps::Map::of<std::int32_t>(
		ue::reflection::find_property_prefix(ue::reflection::struct_of(merchants->value()), L"RemainingItems"));
	if (!rows)
	{
		warn_once("inventory: a merchant's RemainingItems: " + rows.error());
		return nullptr;
	}
	m_stocks.emplace(Stocks{ std::move(*merchants), std::move(*rows) });
	return &*m_stocks;
}

bool InventoryAdapter::ready()
{
	return manager() != nullptr;
}

bool InventoryAdapter::apply(const ItemChange& change)
{
	UObject* inventory = manager();
	if (inventory == nullptr)
	{
		return false;
	}
	switch (change.kind)
	{
		case ItemChange::Kind::add:
		case ItemChange::Kind::add_instance:
		{
			const std::optional<ue::FName> item = name(change.item);
			ue::Frame* add = m_reflected.frame(inventory, L"AddItemToInventory");
			if (!item || add == nullptr)
			{
				return false;
			}
			add->set<ue::FName>(L"ItemHardcodedName", *item)
				.set<std::int32_t>(L"Amount", change.amount)
				.set_struct(L"LootContext", L"S_LootContext", bytes_of(change.encounter_level));
			return call(add, inventory) && (change.gear_level == 0 || upgrade(*item, change.gear_level));
		}
		case ItemChange::Kind::remove:
		{
			const std::optional<ue::FName> item = name(change.item);
			ue::Frame* remove = m_reflected.frame(inventory, L"RemoveItemFromInventory");
			if (!item || remove == nullptr)
			{
				return false;
			}
			remove->set<ue::FName>(L"ItemHardcodedName", *item)
				.set<std::int32_t>(L"Amount", change.amount)
				.set<bool>(L"KeepEmptyStack", change.keep_empty_stack);
			return call(remove, inventory);
		}
		case ItemChange::Kind::receive_gold:
		{
			ue::Frame* receive = m_reflected.frame(inventory, L"ReceiveGold");
			if (receive == nullptr)
			{
				return false;
			}
			receive->set<std::int32_t>(L"GoldAmount", change.amount).set_string(L"Reason", gold_reason);
			return call(receive, inventory);
		}
		case ItemChange::Kind::spend_gold:
		{
			ue::Frame* spend = m_reflected.frame(inventory, L"TrySpendGold");
			if (spend == nullptr)
			{
				return false;
			}
			spend->set<std::int32_t>(L"GoldAmount", change.amount).set_string(L"Reason", gold_reason);
			return call(spend, inventory) && spend->get<bool>(L"Success").value_or(false);
		}
		case ItemChange::Kind::refill:
			return call(m_reflected.frame(inventory, L"RefillConsumables"), inventory);
	}
	return false;
}

void InventoryAdapter::show_gold(std::int32_t change)
{
	m_gold_change = m_gold_change.value_or(0) + change;
}

void InventoryAdapter::tick(std::uint64_t now_us, bool in_battle)
{
	if (const std::optional<std::int32_t> change = std::exchange(m_gold_change, std::nullopt))
	{
		const std::optional<std::int32_t> gold = m_reflected.read<std::int32_t>(m_game.game_instance(), L"Gold");
		if (gold && count_to(*gold))
		{
			m_counter_until_us = 0;
		}
		else if (gold && !in_battle && !covered())
		{
			show_counter(*gold - *change, *gold, now_us);
		}
	}
	UObject* counter = m_counter.get();
	if (counter == nullptr)
	{
		return;
	}
	if (now_us >= m_counter_until_us || in_battle || covered())
	{
		(void)call(m_reflected.frame(counter, L"RemoveFromParent"), counter);
		m_counter = {};
		return;
	}
	if (const std::uint64_t left = m_counter_until_us - now_us; left < counter_fade_us)
	{
		if (ue::Frame* opacity = m_reflected.frame(counter, L"SetRenderOpacity"))
		{
			opacity->set<float>(L"InOpacity", static_cast<float>(left) / static_cast<float>(counter_fade_us));
			(void)call(opacity, counter);
		}
	}
}

bool InventoryAdapter::count_to(std::int32_t gold)
{
	const std::optional<ue::FName> counter = m_reflected.name(std::wstring(counter_name));
	const std::optional<ue::FName> panel = m_reflected.name(std::wstring(merchant_panel_name));
	std::array<std::optional<ue::FName>, purse_hosts.size()> hosts;
	std::ranges::transform(purse_hosts, hosts.begin(),
		[&](std::wstring_view host)
		{
			return m_reflected.name(std::wstring(host));
		});
	if (!counter || !panel)
	{
		return false;
	}
	const auto class_name = [](const UObject* object)
	{
		return ue::objects::name_of(reinterpret_cast<const UObject*>(ue::objects::class_of(object)));
	};
	UObject* corner = m_counter.get();
	std::vector<UObject*> counters;
	std::vector<UObject*> panels;
	ue::objects::for_each(
		[&](UObject* object, std::int32_t)
		{
			const ue::FName klass = class_name(object);
			std::vector<UObject*>* into = klass == *counter ? &counters : klass == *panel ? &panels : nullptr;
			if (into != nullptr && !ue::objects::is_template(object) && !ue::objects::is_garbage(object))
			{
				into->push_back(object);
			}
		});
	for (UObject* shown : counters)
	{
		// A host's counter is outered to the host's WidgetTree
		const UObject* tree = ue::objects::outer_of(shown);
		const UObject* host = tree != nullptr ? ue::objects::outer_of(tree) : nullptr;
		const bool purse
			= shown == corner || (host != nullptr && std::ranges::contains(hosts, std::optional(class_name(host))));
		// One never constructed (a widget tree's template) still holds its default -1
		if (!purse || m_reflected.read<std::int32_t>(shown, L"CurrentValue").value_or(-1) == -1)
		{
			continue;
		}
		if (ue::Frame* animate = m_reflected.frame(shown, L"AnimateValue"))
		{
			animate->set<std::int32_t>(L"NewValue", gold);
			(void)call(animate, shown);
		}
	}
	return std::ranges::any_of(panels,
		[&](UObject* shown)
		{
			return m_reflected.call_bool(shown, L"IsActivated").value_or(false);
		});
}

void InventoryAdapter::show_counter(std::int32_t from, std::int32_t gold, std::uint64_t now_us)
{
	m_counter_until_us = now_us + counter_shown_us;
	if (UObject* shown = m_counter.get())
	{
		// count_to set its new count; the fade starts over
		if (ue::Frame* opacity = m_reflected.frame(shown, L"SetRenderOpacity"))
		{
			opacity->set<float>(L"InOpacity", 1.0f);
			(void)call(opacity, shown);
		}
		return;
	}
	UObject* controller = m_game.player_controller();
	UObject* klass = reinterpret_cast<UObject*>(m_reflected.load_class(std::wstring(counter_class)));
	ue::Frame* create = m_reflected.static_frame(widget_library, L"Create");
	if (controller == nullptr || klass == nullptr || create == nullptr)
	{
		return;
	}
	create->set<UObject*>(L"WorldContextObject", controller)
		.set<UObject*>(L"WidgetType", klass)
		.set<UObject*>(L"OwningPlayer", controller);
	if (const auto created = create->invoke_static(); !created)
	{
		warn_once("inventory: the gold counter: " + created.error());
		return;
	}
	UObject* counter = create->get<UObject*>(L"ReturnValue").value_or(nullptr);
	ue::Frame* add = counter != nullptr ? m_reflected.frame(counter, L"AddToViewport") : nullptr;
	if (add == nullptr)
	{
		return;
	}
	add->set<std::int32_t>(L"ZOrder", counter_z_order);
	if (!call(add, counter))
	{
		return;
	}
	m_counter = ue::Weak::from(counter);
	const auto run = [&](std::wstring_view function, const auto& set)
	{
		if (ue::Frame* frame = m_reflected.frame(counter, function))
		{
			set(*frame);
			(void)call(frame, counter);
		}
	};
	// The top right corner, at the size the counter wants rather than the whole screen AddToViewport gives it
	const auto size = desired_size(m_reflected, counter);
	if (!size)
	{
		warn_once("inventory: the gold counter's size: " + size.error());
	}
	const ViewportPlace place{ .pivot = { 1.0, 0.0 },
		.offset = { -counter_margin_x, counter_margin_y },
		.size = size ? std::optional(*size) : std::nullopt };
	if (const auto placed = place_in_viewport(m_reflected, counter, place); !placed)
	{
		warn_once("inventory: the gold counter's place: " + placed.error());
	}
	// Its Construct read the gold already changed: the count starts from before the change
	run(L"SetCurrentValue",
		[&](ue::Frame& frame)
		{
			frame.set<std::int32_t>(L"Value", from);
		});
	run(L"AnimateValue",
		[&](ue::Frame& frame)
		{
			frame.set<std::int32_t>(L"NewValue", gold);
		});
}

bool InventoryAdapter::covered()
{
	UObject* controller = m_game.world_controller();
	UObject* cinematics = m_reflected.object_field(controller, L"BP_CinematicSystem");
	return m_reflected.call_bool(controller, L"IsAnyMenuVisible").value_or(false)
		   || m_reflected.read_bool(controller, L"IsSavePointMenuVisible").value_or(false)
		   || m_reflected.read_bool(cinematics, L"IsPlayingCinematic").value_or(false);
}

bool InventoryAdapter::upgrade(ue::FName item, std::int32_t level)
{
	UObject* system = m_reflected.object_field(m_game.game_instance(), L"InventorySystem");
	ue::Frame* find = m_reflected.frame(system, L"FindItemInstanceByID");
	if (find == nullptr)
	{
		return false;
	}
	find->set<ue::FName>(L"ItemDefinitionID", item);
	if (!call(find, system))
	{
		return false;
	}
	UObject* instance = find->get<UObject*>(L"ItemInstance").value_or(nullptr);
	if (instance == nullptr || !is_a(instance, gear_class))
	{
		core::log::warn("inventory: no gear instance of '{}' to give level {}", text_of(item), level);
		return false;
	}
	ue::Frame* raise = m_reflected.frame(instance, L"TryUpgradeLevel");
	if (raise == nullptr)
	{
		return false;
	}
	raise->set<std::int32_t>(L"NewLevel", level);
	return call(raise, instance);
}

bool InventoryAdapter::write_stock(const Stock& stock)
{
	UObject* instance = m_game.game_instance();
	const Stocks* maps = stocks();
	const std::optional<ue::FName> merchant = name(stock.merchant);
	if (maps == nullptr || !merchant)
	{
		return false;
	}
	void* entry = maps->merchants.find(instance, *merchant);
	if (entry == nullptr)
	{
		// An empty RemainingItems: the engine reads only its count when it copies the value in
		const std::vector<std::byte> empty(static_cast<std::size_t>(maps->merchants.value().element_size));
		if (!maps->merchants.add(instance, *merchant, empty.data()))
		{
			return false;
		}
		entry = maps->merchants.find(instance, *merchant);
		if (entry == nullptr)
		{
			return false;
		}
	}
	for (const auto& [row, remaining] : stock.rows)
	{
		const std::optional<ue::FName> key = name(row);
		if (!key || !maps->rows.add(entry, *key, &remaining))
		{
			return false;
		}
	}
	return true;
}

bool InventoryAdapter::call(ue::Frame* frame, UObject* object)
{
	if (frame == nullptr)
	{
		return false;
	}
	if (const auto called = frame->invoke(object); !called)
	{
		warn_once("inventory: " + called.error());
		return false;
	}
	return true;
}

std::optional<ue::FName> InventoryAdapter::name(const std::string& text)
{
	return m_reflected.name(core::text::to_wide(text));
}

} // namespace e33::game
