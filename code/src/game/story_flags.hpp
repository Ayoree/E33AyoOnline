#pragma once

#include "replicator.hpp"
#include "subsystem.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// The story flags (UNamedID): every player ends with the host's, whoever's game wrote one.
namespace e33::game
{

using Guid = std::array<std::byte, 16>;

// What the flags need from the game: the GameInstance's flag functions, found by the flag's GUID.
class FlagGame
{
public:
	FlagGame() = default;
	FlagGame(const FlagGame&) = delete;
	FlagGame& operator=(const FlagGame&) = delete;
	virtual ~FlagGame() = default;

	// Nullopt: this game has no such flag.
	[[nodiscard]] virtual std::optional<bool> value(const Guid& flag) = 0;
	// WritePersistentFlag; false when there is no such flag.
	virtual bool write(const Guid& flag, bool value) = 0;
};

inline constexpr std::size_t flag_changes_kept = 32;

class StoryFlags final : public Subsystem
{
public:
	static constexpr std::uint8_t subsystem_id = 1;

	struct Change
	{
		Guid flag{};
		bool value = false;
		net::PlayerId origin = net::host_player;
		bool applied = false; // written here, by the game or from another player; false: it had the value
		friend bool operator==(const Change&, const Change&) = default;
	};
	struct View
	{
		std::vector<Change> changes; // the newest first
		std::uint64_t sent = 0; // events from the host, requests from a client
		std::uint64_t applied = 0;
		std::uint64_t equal = 0;
		std::uint64_t unknown = 0;
		friend bool operator==(const View&, const View&) = default;
	};

	// `in_copy`: this machine plays another machine's cinematic.
	StoryFlags(Replicator& replicator, FlagGame& game, std::function<bool()> in_copy);

	[[nodiscard]] std::uint8_t id() const noexcept override
	{
		return subsystem_id;
	}
	[[nodiscard]] std::string_view name() const noexcept override
	{
		return "story flags";
	}

	// The game wrote a flag (the post hook on WritePersistentFlag): replicated, unless the write is this
	// subsystem's own or a cinematic's copy made it, whose origin sends its own. Calls nothing in the game.
	void written(const Guid& flag, bool value);

	void on_event(const wire::Event& event) override;
	void on_request(net::PlayerId from, const wire::Request& request) override;

	[[nodiscard]] View view() const;

private:
	enum class Type : std::uint8_t
	{
		write = 1,
	};

	// Writes the flag unless it already has the value: true when it wrote, nullopt for a flag this game lacks.
	std::optional<bool> apply(const Guid& flag, bool value);
	void record(const Guid& flag, bool value, net::PlayerId origin, bool applied);

	Replicator& m_replicator;
	FlagGame& m_game;
	std::function<bool()> m_in_copy;
	bool m_applying = false;
	std::deque<Change> m_changes;
	View m_counts;
};

} // namespace e33::game
