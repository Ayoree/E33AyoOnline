#pragma once

#include "net_id.hpp"

#include <e33/net/session.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

// Decision points: one player sets an outcome, the others take it.
namespace e33::game
{

class Replicator;

enum class Decider : std::uint8_t
{
	host,
	owner, // the owner of the call's context
	seeded, // every player computes it from a seed the host sends
	count,
};

[[nodiscard]] std::string_view to_string(Decider decider) noexcept;

struct Point
{
	std::uint32_t id = 0;
};

inline constexpr std::size_t max_outcome = 255;
inline constexpr std::size_t max_waiting = 1024; // per point

class Decisions
{
public:
	struct PointView
	{
		std::string name;
		Decider decider = Decider::host;
		std::uint16_t epoch = 0;
		std::uint64_t seed = 0;
		std::uint64_t decided = 0;
		std::uint64_t hits = 0;
		std::uint64_t misses = 0;
		std::uint64_t late = 0;
		std::uint64_t draws = 0;
		std::size_t waiting = 0;
		friend bool operator==(const PointView&, const PointView&) = default;
	};

	explicit Decisions(Replicator& replicator);

	// A point's id is the XXH32 of its name, which must be unique.
	Point declare(std::string_view name, Decider decider);

	// A host or owner point: the decider's own outcome, or the decider's outcome taken here; nullopt on a miss.
	[[nodiscard]] std::optional<std::vector<std::byte>> decide(
		Point point, NetId context, std::span<const std::byte> local);
	// The same for a value: a miss gives back `local`.
	template<typename T>
		requires std::is_trivially_copyable_v<T> && (sizeof(T) <= max_outcome)
	[[nodiscard]] T decide(Point point, NetId context, const T& local)
	{
		const auto outcome = decide(point, context, std::as_bytes(std::span(&local, 1)));
		if (!outcome || outcome->size() != sizeof(T))
		{
			return local;
		}
		T value;
		std::memcpy(&value, outcome->data(), sizeof(T));
		return value;
	}
	// A seeded point: the same value on every player for the same call.
	[[nodiscard]] std::uint64_t draw(Point point, NetId context);
	// The host: a scope begins, the counts start over on every player (a seeded point gets a new seed).
	void reset(Point point);

	[[nodiscard]] std::vector<PointView> view() const;

private:
	friend class Replicator;

	struct Outcome
	{
		std::uint32_t point = 0;
		std::uint16_t epoch = 0;
		NetId context;
		std::uint32_t ordinal = 0;
		std::vector<std::byte> bytes;
	};
	struct State
	{
		std::string name;
		Decider decider = Decider::host;
		std::uint16_t epoch = 0;
		std::uint64_t seed = 0;
		std::map<NetId, std::uint32_t> ordinals;
		std::map<NetId, std::deque<Outcome>> waiting;
		std::size_t waiting_count = 0;
		std::uint64_t decided = 0;
		std::uint64_t hits = 0;
		std::uint64_t misses = 0;
		std::uint64_t late = 0;
		std::uint64_t draws = 0;
		bool warned = false;
	};

	// Called by the replicator.
	void start(std::uint64_t seed);
	void outcomes(net::PlayerId from, std::span<const std::byte> payload);
	void reset_from_host(std::span<const std::byte> payload);
	void flush();

	[[nodiscard]] bool decides(const State& state, NetId context) const;
	void clear(State& state);

	Replicator& m_replicator;
	std::map<std::uint32_t, State> m_points;
	std::vector<Outcome> m_pending;
	std::uint64_t m_session_seed = 0;
};

} // namespace e33::game
