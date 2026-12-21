#include "decision_table.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstddef>
#include <thread>
#include <vector>

using e33::ue::DecisionTable;

namespace
{

// The value of a decided key, or -1 for a miss
template<typename Table> int value_of(const Table& table, const void* key)
{
	int value = -1;
	const bool decided = table.read(key,
		[&](const int& found)
		{
			value = found;
			return true;
		});
	return decided ? value : -1;
}

} // namespace

TEST_CASE("A decision table tells a miss from a decided entry", "[ue][cache]")
{
	DecisionTable<int> table;
	int key = 0;
	CHECK(value_of(table, &key) == -1); // miss: not decided yet

	table.insert(&key, 7);
	CHECK(value_of(table, &key) == 7);
	CHECK(table.size() == 1);

	int other = 0;
	CHECK(value_of(table, &other) == -1);
}

TEST_CASE("A decided entry may be empty, meaning not ours", "[ue][cache]")
{
	DecisionTable<std::vector<int>> table;
	int key = 0;

	table.insert(&key, {});
	bool empty = false;
	CHECK(table.read(&key,
		[&](const std::vector<int>& decided)
		{
			empty = decided.empty();
			return true;
		})); // decided...
	CHECK(empty); // ...and the decision is "no hooks"
}

TEST_CASE("A read's answer is the reader's: a decision it rejects is a miss", "[ue][cache]")
{
	DecisionTable<int> table;
	int key = 0;
	table.insert(&key, 3);
	// The dispatcher rejects an entry whose names are another function's
	CHECK_FALSE(table.read(&key,
		[](const int&)
		{
			return false;
		}));
}

TEST_CASE("A decision table keeps every entry as it grows, and an insert replaces a key's value", "[ue][cache]")
{
	DecisionTable<int> table;
	// Neighbouring addresses, as a class's functions are, across several growths
	std::vector<std::byte> keys(20000);
	for (std::size_t i = 0; i < keys.size(); ++i)
	{
		table.insert(&keys[i], static_cast<int>(i));
	}
	CHECK(table.size() == keys.size());
	bool all = true;
	for (std::size_t i = 0; i < keys.size(); ++i)
	{
		all = all && value_of(table, &keys[i]) == static_cast<int>(i);
	}
	CHECK(all);

	table.insert(&keys[5], 42);
	CHECK(value_of(table, &keys[5]) == 42);
	CHECK(table.size() == keys.size());
}

TEST_CASE("clear forgets every decision", "[ue][cache]")
{
	DecisionTable<int> table;
	int key = 0;
	table.insert(&key, 1);
	table.clear();
	CHECK(value_of(table, &key) == -1);
	CHECK(table.size() == 0);
	table.insert(&key, 2);
	CHECK(value_of(table, &key) == 2);
}

TEST_CASE("Concurrent readers never tear while a writer inserts", "[ue][cache]")
{
	DecisionTable<int> table;
	std::vector<int> keys(4096);

	std::atomic<bool> stop = false;
	std::atomic<int> mismatches = 0;
	std::vector<std::thread> readers;
	for (int t = 0; t < 4; ++t)
	{
		readers.emplace_back(
			[&]
			{
				while (!stop.load())
				{
					for (std::size_t i = 0; i < keys.size(); ++i)
					{
						if (const int value = value_of(table, &keys[i]); value != -1 && value != static_cast<int>(i))
						{
							++mismatches;
						}
					}
				}
			});
	}

	// Past several growths while the readers read
	for (std::size_t i = 0; i < keys.size(); ++i)
	{
		table.insert(&keys[i], static_cast<int>(i));
	}
	stop = true;
	for (auto& reader : readers)
	{
		reader.join();
	}

	CHECK(mismatches == 0);
	CHECK(table.size() == keys.size());
}
