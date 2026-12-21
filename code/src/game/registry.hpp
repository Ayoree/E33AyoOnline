#pragma once

#include "net_id.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// The live objects behind network IDs on this machine. It holds the world adapter's references and never looks into
// them: the adapter says whether one still lives. Game thread only.
namespace e33::game
{

class Registry
{
public:
	using Ref = std::uint64_t; // an object as the world adapter names it; 0 is none
	using Alive = std::function<bool(Ref)>;

	struct Actor
	{
		NetId id;
		Ref ref = 0;
	};
	struct LevelView
	{
		std::uint64_t id = 0;
		std::string name;
		std::size_t entries = 0;
		std::size_t ambiguous = 0;
		std::uint64_t walk_us = 0;
		friend bool operator==(const LevelView&, const LevelView&) = default;
	};
	struct View
	{
		std::vector<LevelView> levels;
		std::size_t placed = 0;
		std::size_t bound = 0;
		std::size_t ambiguous = 0;
		std::string off; // why placed IDs do not resolve
		friend bool operator==(const View&, const View&) = default;
	};
	// One visible level for the placed-ID comparison: its count and an order-free hash of its IDs.
	struct LevelDigest
	{
		std::uint64_t level = 0;
		std::uint32_t count = 0;
		std::uint64_t hash = 0;
		friend bool operator==(const LevelDigest&, const LevelDigest&) = default;
	};

	explicit Registry(Alive alive);

	// A level became visible with its placed actors. A level already known has its entries replaced.
	void level_shown(std::uint64_t level, std::string name, const std::vector<Actor>& actors, std::uint64_t walk_us);
	void level_hidden(std::uint64_t level);
	// Another world: every level goes.
	void world_changed();
	// Placed IDs cannot be had on this machine.
	void set_off(std::string reason);

	// For dynamic and character IDs.
	void bind(NetId id, Ref ref);
	void unbind(NetId id);

	// The live object, or 0: not here, gone, or two live objects with this ID.
	[[nodiscard]] Ref resolve(NetId id) const;

	[[nodiscard]] std::vector<LevelDigest> digests() const;
	[[nodiscard]] View view() const;

private:
	struct Entry
	{
		std::uint64_t level = 0;
		Ref ref = 0;
	};
	struct Level
	{
		std::string name;
		std::vector<NetId> ids;
		std::size_t ambiguous = 0;
		std::uint64_t walk_us = 0;
	};

	void remove_level(std::map<std::uint64_t, Level>::iterator level);

	Alive m_alive;
	std::unordered_map<NetId, std::vector<Entry>, NetIdHash> m_placed;
	std::unordered_map<NetId, Ref, NetIdHash> m_bound;
	std::map<std::uint64_t, Level> m_levels;
	std::size_t m_ambiguous = 0; // IDs with more than one entry
	std::string m_off;
};

} // namespace e33::game
