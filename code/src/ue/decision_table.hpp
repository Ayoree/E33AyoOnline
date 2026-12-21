#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <utility>
#include <vector>

namespace e33::ue
{

// A pointer-keyed table any thread reads under a shared lock and adds to under an exclusive one. The dispatcher keeps
// here what it decided for each UFunction* it has seen, and reads it at every Blueprint call: an insert costs the same
// at any size, and a read walks plain slots, with no allocation and no STL iterator (a Debug build's iterators take a
// process-wide lock).
template<typename Value> class DecisionTable
{
public:
	// Runs `read(const Value&)` on the key's value under the shared lock and returns what it returns; false for a key
	// not decided yet
	template<typename Read> bool read(const void* key, Read&& read) const
	{
		const std::shared_lock lock(m_lock);
		const Slot* slot = find(key);
		return slot != nullptr && read(slot->value);
	}

	// Adds the key's value, or replaces it. The key is not null.
	void insert(const void* key, Value value)
	{
		const std::scoped_lock lock(m_lock);
		// At most half full, so a probe always ends at an empty slot
		if ((m_used + 1) * 2 > m_slots.size())
		{
			grow();
		}
		Slot& slot = place(key);
		if (slot.key == nullptr)
		{
			slot.key = key;
			++m_used;
		}
		slot.value = std::move(value);
	}

	// Forgets every decision, so the next read of each key misses and decides again
	void clear()
	{
		const std::scoped_lock lock(m_lock);
		m_slots = {};
		m_used = 0;
	}

	[[nodiscard]] std::size_t size() const
	{
		const std::shared_lock lock(m_lock);
		return m_used;
	}

private:
	struct Slot
	{
		const void* key = nullptr;
		Value value{};
	};

	static constexpr std::size_t first_capacity = 1024;

	[[nodiscard]] std::size_t first_probe(const void* key) const noexcept
	{
		// Fibonacci hashing: the top bits of the product, as many as the capacity has
		return static_cast<std::size_t>((reinterpret_cast<std::uintptr_t>(key) * 0x9E37'79B9'7F4A'7C15ull) >> m_shift);
	}

	[[nodiscard]] const Slot* find(const void* key) const noexcept
	{
		if (m_used == 0)
		{
			return nullptr;
		}
		const Slot* slots = m_slots.data();
		const std::size_t mask = m_slots.size() - 1;
		for (std::size_t i = first_probe(key);; i = (i + 1) & mask)
		{
			if (slots[i].key == key)
			{
				return &slots[i];
			}
			if (slots[i].key == nullptr)
			{
				return nullptr;
			}
		}
	}

	// The key's slot, or the empty one where it goes
	[[nodiscard]] Slot& place(const void* key) noexcept
	{
		Slot* slots = m_slots.data();
		const std::size_t mask = m_slots.size() - 1;
		std::size_t i = first_probe(key);
		while (slots[i].key != nullptr && slots[i].key != key)
		{
			i = (i + 1) & mask;
		}
		return slots[i];
	}

	void grow()
	{
		const std::size_t capacity = m_slots.empty() ? first_capacity : m_slots.size() * 2;
		std::vector<Slot> old = std::exchange(m_slots, std::vector<Slot>(capacity));
		m_shift = 64 - std::countr_zero(capacity);
		for (Slot& slot : old)
		{
			if (slot.key != nullptr)
			{
				Slot& to = place(slot.key);
				to.key = slot.key;
				to.value = std::move(slot.value);
			}
		}
	}

	mutable std::shared_mutex m_lock;
	std::vector<Slot> m_slots; // a power of two, or none
	std::size_t m_used = 0;
	int m_shift = 64;
};

} // namespace e33::ue
