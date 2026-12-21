#include "inventory.hpp"

#include <e33/core/log.hpp>
#include <e33/net/serialize.hpp>

#include <limits>

namespace e33::game
{

namespace
{

enum class Type : std::uint8_t
{
	add = 1,
	remove,
	receive_gold,
	spend_gold,
	refill,
	stock,
};

Type type_of(const std::variant<ItemChange, Stock>& change)
{
	const auto* item = std::get_if<ItemChange>(&change);
	if (item == nullptr)
	{
		return Type::stock;
	}
	switch (item->kind)
	{
		case ItemChange::Kind::add:
		case ItemChange::Kind::add_instance:
			return Type::add;
		case ItemChange::Kind::remove:
			return Type::remove;
		case ItemChange::Kind::receive_gold:
			return Type::receive_gold;
		case ItemChange::Kind::spend_gold:
			return Type::spend_gold;
		case ItemChange::Kind::refill:
			return Type::refill;
	}
	return Type::refill;
}

std::string_view kind_text(const std::variant<ItemChange, Stock>& change)
{
	const auto* item = std::get_if<ItemChange>(&change);
	return item != nullptr ? to_string(item->kind) : "stock";
}

const std::string& name_of(const std::variant<ItemChange, Stock>& change)
{
	const auto* item = std::get_if<ItemChange>(&change);
	return item != nullptr ? item->item : std::get<Stock>(change).merchant;
}

// The number, then the change. Empty when a name is over the limit.
std::vector<std::byte> encode(std::uint32_t number, const std::variant<ItemChange, Stock>& change)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	writer.varint(number);
	bool fits = true;
	if (const auto* item = std::get_if<ItemChange>(&change))
	{
		switch (item->kind)
		{
			case ItemChange::Kind::add:
			case ItemChange::Kind::add_instance:
				fits = writer.string(item->item, max_inventory_name);
				writer.svarint(item->amount);
				writer.svarint(item->encounter_level);
				writer.svarint(item->gear_level);
				writer.u8(item->kind == ItemChange::Kind::add_instance ? 1 : 0);
				break;
			case ItemChange::Kind::remove:
				fits = writer.string(item->item, max_inventory_name);
				writer.svarint(item->amount);
				writer.u8(item->keep_empty_stack ? 1 : 0);
				break;
			case ItemChange::Kind::receive_gold:
			case ItemChange::Kind::spend_gold:
				writer.svarint(item->amount);
				break;
			case ItemChange::Kind::refill:
				break;
		}
	}
	else
	{
		const Stock& stock = std::get<Stock>(change);
		fits = writer.string(stock.merchant, max_inventory_name) && stock.rows.size() <= max_stock_rows;
		writer.varint(stock.rows.size());
		for (const auto& [row, remaining] : stock.rows)
		{
			fits = writer.string(row, max_inventory_name) && fits;
			writer.svarint(remaining);
		}
	}
	if (!fits)
	{
		out.clear();
	}
	return out;
}

bool read_int(net::Reader& reader, std::int32_t& out)
{
	std::int64_t value = 0;
	if (!reader.svarint(value) || value < std::numeric_limits<std::int32_t>::min()
		|| value > std::numeric_limits<std::int32_t>::max())
	{
		return false;
	}
	out = static_cast<std::int32_t>(value);
	return true;
}

bool read_flag(net::Reader& reader, bool& out)
{
	std::uint8_t value = 0;
	if (!reader.u8(value) || value > 1)
	{
		return false;
	}
	out = value == 1;
	return true;
}

struct Decoded
{
	std::uint32_t number = 0;
	std::variant<ItemChange, Stock> change;
};

std::optional<Decoded> decode(std::uint8_t type, std::span<const std::byte> payload)
{
	net::Reader reader(payload);
	std::uint64_t number = 0;
	if (!reader.varint(number) || number == 0 || number > std::numeric_limits<std::uint32_t>::max())
	{
		return std::nullopt;
	}
	Decoded out{ static_cast<std::uint32_t>(number), ItemChange{} };
	ItemChange item;
	bool read = false;
	switch (static_cast<Type>(type))
	{
		case Type::add:
		{
			bool instance = false;
			read = reader.string(item.item, max_inventory_name) && read_int(reader, item.amount)
				   && read_int(reader, item.encounter_level) && read_int(reader, item.gear_level)
				   && read_flag(reader, instance);
			item.kind = instance ? ItemChange::Kind::add_instance : ItemChange::Kind::add;
			break;
		}
		case Type::remove:
			item.kind = ItemChange::Kind::remove;
			read = reader.string(item.item, max_inventory_name) && read_int(reader, item.amount)
				   && read_flag(reader, item.keep_empty_stack);
			break;
		case Type::receive_gold:
			item.kind = ItemChange::Kind::receive_gold;
			read = read_int(reader, item.amount);
			break;
		case Type::spend_gold:
			item.kind = ItemChange::Kind::spend_gold;
			read = read_int(reader, item.amount);
			break;
		case Type::refill:
			item.kind = ItemChange::Kind::refill;
			read = true;
			break;
		case Type::stock:
		{
			Stock stock;
			std::uint64_t rows = 0;
			read = reader.string(stock.merchant, max_inventory_name) && reader.varint(rows) && rows <= max_stock_rows;
			for (std::uint64_t i = 0; read && i < rows; ++i)
			{
				auto& [row, remaining] = stock.rows.emplace_back();
				read = reader.string(row, max_inventory_name) && read_int(reader, remaining);
			}
			out.change = std::move(stock);
			return read && reader.at_end() ? std::optional(std::move(out)) : std::nullopt;
		}
		default:
			return std::nullopt;
	}
	if (!read || !reader.at_end())
	{
		return std::nullopt;
	}
	out.change = std::move(item);
	return out;
}

} // namespace

Inventory::Inventory(Replicator& replicator, InventoryGame& game, std::function<bool()> in_copy)
	: m_replicator(replicator), m_game(game), m_in_copy(std::move(in_copy))
{}

bool Inventory::writer_started(ItemChange change, bool dispatch)
{
	if (m_depth++ != 0)
	{
		return false;
	}
	m_outermost.reset();
	if (m_applying || !dispatch || m_scopes != 0)
	{
		return false;
	}
	if (m_in_copy())
	{
		++m_counts.skipped;
		core::log::info(
			"inventory: {} {} skipped: another machine's cinematic plays here", to_string(change.kind), change.item);
		return true;
	}
	m_outermost = std::move(change);
	return false;
}

void Inventory::writer_ended(bool success)
{
	if (m_depth == 0 || --m_depth != 0)
	{
		return;
	}
	const std::optional<ItemChange> change = std::exchange(m_outermost, std::nullopt);
	if (!change || (change->kind == ItemChange::Kind::spend_gold && !success))
	{
		return;
	}
	send(*change);
}

void Inventory::scope_started()
{
	++m_scopes;
}

void Inventory::scope_ended()
{
	if (m_scopes != 0)
	{
		--m_scopes;
	}
}

void Inventory::stock_changed(Stock stock)
{
	send(stock);
}

void Inventory::send(const Change& change)
{
	const std::vector<std::byte> payload = encode(m_next, change);
	if (payload.empty())
	{
		core::log::warn("inventory: a {} of a name over {} bytes was not sent", kind_text(change), max_inventory_name);
		return;
	}
	const auto type = static_cast<std::uint8_t>(type_of(change));
	if (m_replicator.role() == Replicator::Role::host)
	{
		m_replicator.emit(*this, type, payload);
	}
	else if (!m_replicator.request(*this, type, payload))
	{
		return;
	}
	core::log::trace("inventory: sent {} {} of '{}'", kind_text(change), m_next, name_of(change));
	record({ m_replicator.local(), m_next, change }, State::sent);
	++m_next;
	++m_counts.sent;
}

void Inventory::on_event(const wire::Event& event)
{
	std::optional<Decoded> decoded = decode(event.type, event.payload);
	if (!decoded)
	{
		++m_counts.malformed;
		core::log::warn("inventory: a malformed event of type {} from the host was dropped", event.type);
		return;
	}
	Pending pending{ event.origin, decoded->number, std::move(decoded->change) };
	// Its origin made the change before sending it, unless a snapshot loaded since wiped it there. A stock is
	// applied whoever bought: the last in host order wins
	if (event.origin == m_replicator.local() && pending.number >= m_mark
		&& std::holds_alternative<ItemChange>(pending.change))
	{
		++m_counts.echoes;
		record(pending, State::echo);
		return;
	}
	receive(std::move(pending));
}

void Inventory::on_request(net::PlayerId from, const wire::Request& request)
{
	std::optional<Decoded> decoded = decode(request.type, request.payload);
	if (!decoded)
	{
		++m_counts.malformed;
		core::log::warn("inventory: a malformed request of type {} from player {} was dropped", request.type, from);
		return;
	}
	receive({ from, decoded->number, std::move(decoded->change) });
}

void Inventory::receive(Pending pending)
{
	if (m_overflowed)
	{
		++m_counts.dropped;
		record(pending, State::dropped);
		return;
	}
	if (m_waiting.empty() && m_game.ready())
	{
		settle(pending);
		return;
	}
	if (m_waiting.size() >= max_waiting_changes)
	{
		core::log::warn(
			"inventory: over {} changes waited for an inventory manager and were dropped", m_waiting.size());
		drop_waiting();
		++m_counts.dropped;
		record(pending, State::dropped);
		// A host's dropped changes reached no one; a client's later ones would apply out of order
		if (m_replicator.role() == Replicator::Role::client)
		{
			m_overflowed = true;
			m_resync = true;
		}
		return;
	}
	record(pending, State::waiting);
	m_waiting.push_back(std::move(pending));
}

void Inventory::settle(const Pending& pending)
{
	m_applying = true;
	const auto* item = std::get_if<ItemChange>(&pending.change);
	const bool applied = item != nullptr ? m_game.apply(*item) : m_game.write_stock(std::get<Stock>(pending.change));
	m_applying = false;
	if (!applied)
	{
		++m_counts.failed;
		core::log::warn("inventory: {} {} of '{}' from player {} failed here", kind_text(pending.change),
			pending.number, name_of(pending.change), pending.origin);
		record(pending, State::failed);
		return;
	}
	core::log::trace("inventory: applied {} {} of '{}' from player {}", kind_text(pending.change), pending.number,
		name_of(pending.change), pending.origin);
	++m_counts.applied;
	record(pending, State::applied);
	if (item != nullptr && pending.origin != m_replicator.local())
	{
		if (item->kind == ItemChange::Kind::receive_gold)
		{
			m_game.show_gold(item->amount);
		}
		else if (item->kind == ItemChange::Kind::spend_gold)
		{
			m_game.show_gold(-item->amount);
		}
	}
	if (m_replicator.role() == Replicator::Role::host)
	{
		m_replicator.emit(*this, static_cast<std::uint8_t>(type_of(pending.change)),
			encode(pending.number, pending.change), net::to_all, pending.origin);
	}
}

void Inventory::tick()
{
	while (!m_waiting.empty() && m_game.ready())
	{
		const Pending next = std::move(m_waiting.front());
		m_waiting.pop_front();
		settle(next);
	}
}

bool Inventory::take_resync_request() noexcept
{
	return std::exchange(m_resync, false);
}

void Inventory::drop_waiting()
{
	for (const Pending& pending : m_waiting)
	{
		record(pending, State::dropped);
	}
	m_counts.dropped += m_waiting.size();
	m_waiting.clear();
}

void Inventory::reset()
{
	// The snapshot this machine starts over from holds the waiting changes: the host applied each before sending it
	drop_waiting();
	m_overflowed = false;
	m_resync = false;
	// Replication stopped: the next session counts from 1. A client starting over keeps counting, so that the echo of
	// a change it made before can be told from a later one's
	if (m_replicator.role() == Replicator::Role::none)
	{
		m_next = 1;
	}
	m_mark = m_next;
}

void Inventory::record(const Pending& pending, State state)
{
	// A line still open, waiting or this machine's own sent one, takes what became of its change. Another origin's sent
	// line is from an earlier session, in which this machine was that player
	if (state != State::waiting && state != State::sent)
	{
		const bool own = pending.origin == m_replicator.local();
		for (Record& line : m_records)
		{
			if ((line.state == State::waiting || (own && line.state == State::sent)) && line.origin == pending.origin
				&& line.number == pending.number)
			{
				line.state = state;
				return;
			}
		}
	}
	Record line{ .origin = pending.origin,
		.number = pending.number,
		.kind = std::nullopt,
		.name = {},
		.amount = 0,
		.state = state };
	if (const auto* item = std::get_if<ItemChange>(&pending.change))
	{
		line.kind = item->kind;
		line.name = item->item;
		line.amount = item->amount;
	}
	else
	{
		const Stock& stock = std::get<Stock>(pending.change);
		line.name = stock.merchant;
		line.amount = static_cast<std::int32_t>(stock.rows.size());
	}
	m_records.push_front(std::move(line));
	if (m_records.size() > inventory_changes_kept)
	{
		m_records.pop_back();
	}
}

Inventory::View Inventory::view() const
{
	View view = m_counts;
	view.changes.assign(m_records.begin(), m_records.end());
	view.waiting = m_waiting.size();
	return view;
}

std::string_view to_string(ItemChange::Kind kind) noexcept
{
	switch (kind)
	{
		case ItemChange::Kind::add:
			return "add";
		case ItemChange::Kind::add_instance:
			return "add instance";
		case ItemChange::Kind::remove:
			return "remove";
		case ItemChange::Kind::receive_gold:
			return "receive gold";
		case ItemChange::Kind::spend_gold:
			return "spend gold";
		case ItemChange::Kind::refill:
			return "refill";
	}
	return "unknown";
}

std::string_view to_string(Inventory::State state) noexcept
{
	switch (state)
	{
		case Inventory::State::sent:
			return "sent";
		case Inventory::State::applied:
			return "applied";
		case Inventory::State::echo:
			return "echo";
		case Inventory::State::failed:
			return "failed";
		case Inventory::State::waiting:
			return "waiting";
		case Inventory::State::dropped:
			return "dropped";
	}
	return "unknown";
}

std::string_view change_text(const Inventory::Record& record) noexcept
{
	return record.kind ? to_string(*record.kind) : "stock";
}

std::string amount_text(const Inventory::Record& record)
{
	if (!record.kind)
	{
		return std::to_string(record.amount) + (record.amount == 1 ? " row" : " rows");
	}
	switch (*record.kind)
	{
		case ItemChange::Kind::receive_gold:
		case ItemChange::Kind::spend_gold:
			return std::to_string(record.amount) + " gold";
		case ItemChange::Kind::refill:
			return {};
		case ItemChange::Kind::add:
		case ItemChange::Kind::add_instance:
		case ItemChange::Kind::remove:
			break;
	}
	return std::to_string(record.amount);
}

} // namespace e33::game
