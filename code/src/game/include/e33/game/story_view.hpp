#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What the dialogue panel, the corner notices and the dev "Game" window show of the shared cinematics and the other
// players' dialogues.
namespace e33::game
{

// A shared cinematic on the wire: a shared battle's number (0 outside one) and the host's number, or the battle's
// k-th, counted on each machine from its start of the battle.
struct CinematicKey
{
	std::uint32_t battle = 0;
	std::uint32_t index = 0;
	friend auto operator<=>(const CinematicKey&, const CinematicKey&) = default;
};

struct CinematicsView
{
	// This machine's part in a shared cinematic.
	enum class Part : std::uint8_t
	{
		pending, // a copy to start once this machine is free
		starting, // its call made, its start not reached
		held, // its start skipped at the barrier, ready sent
		playing, // started
	};
	// How a shared cinematic ended on this machine.
	enum class End : std::uint8_t
	{
		played,
		skipped, // the vote's skip made here
		failed, // a copy that did not start
		dropped, // its world changed, or another cinematic took its place
	};
	struct Participant
	{
		std::uint8_t player = 0;
		bool ready = false;
		bool ended = false; // as far as this machine knows
		bool voted = false;
		friend bool operator==(const Participant&, const Participant&) = default;
	};
	// A shared cinematic this machine takes part in.
	struct Taking
	{
		CinematicKey key;
		std::uint8_t origin = 0;
		std::string sequence;
		std::string id;
		Part part = Part::pending;
		bool copy = false; // another machine's, or matched: its writes are not sent
		bool matched = false;
		bool paused = false; // as last shared
		std::uint8_t paused_by = 0; // the player whose pause or unpause was shared last
		std::vector<Participant> participants;
		std::vector<std::uint8_t> waiting; // the go waits for them
		friend bool operator==(const Taking&, const Taking&) = default;
	};
	struct Last
	{
		CinematicKey key;
		std::uint8_t origin = 0;
		std::string sequence;
		End end = End::played;
		friend bool operator==(const Last&, const Last&) = default;
	};

	std::vector<Taking> taking; // in key order
	std::size_t asked = 0; // a client's own plays the host has yet to answer
	std::vector<Last> last; // the newest first
	bool here = false; // a cinematic plays on this machine, shared or not
	std::uint64_t shared = 0; // set off here and shared
	std::uint64_t copies = 0; // started here
	std::uint64_t matched = 0;
	std::uint64_t refused = 0; // set off here and played alone
	std::uint64_t failed = 0;
	std::uint64_t skipped = 0;
	std::uint64_t pauses = 0; // shared from here
	std::uint64_t malformed = 0;
	friend bool operator==(const CinematicsView&, const CinematicsView&) = default;
};

struct DialoguesView
{
	enum class Kind : std::uint8_t
	{
		dialogue = 1,
		question = 2, // a question game action (AskQuestion) on the same overlay
	};
	enum class Step : std::uint8_t
	{
		ended = 0,
		line = 1,
		choice = 2,
		characters = 3, // choosing characters
		trading = 4,
		battle = 5,
	};
	// A player's dialogue as its overlay shows it.
	struct Shown
	{
		std::uint8_t talker = 0;
		std::uint32_t number = 0; // the talker's own count
		Kind kind = Kind::dialogue;
		Step step = Step::ended;
		std::string speaker;
		std::string line;
		std::vector<std::string> choices;
		std::int32_t picked = -1; // -1 for none
		friend bool operator==(const Shown&, const Shown&) = default;
	};
	// A player watching another player's dialogue.
	struct Watcher
	{
		std::uint8_t player = 0;
		std::uint8_t talker = 0;
		friend bool operator==(const Watcher&, const Watcher&) = default;
	};

	std::vector<Shown> views; // by talker, this machine's own among them; an ended one kept until the next
	std::optional<std::uint8_t> watching; // the talker this machine watches
	bool suspended = false; // that watch, while this machine plays a cinematic or is in a battle
	bool native = false; // that watch shown in the game's own dialogue overlay
	std::vector<Watcher> watchers; // every player's watch as this machine knows it, its own among them
	std::vector<std::uint8_t> watched_by; // the players watching this machine's dialogue under way
	std::uint64_t sent = 0; // this machine's views
	std::uint64_t received = 0; // the others'
	std::uint64_t refused = 0; // presses on an NPC another player talks to, while watching
	std::uint64_t watches = 0; // begun here
	std::uint64_t unbuilt = 0; // the others' keyed texts this machine could not build, shown as sent
	std::uint64_t malformed = 0;
	friend bool operator==(const DialoguesView&, const DialoguesView&) = default;
};

// "cinematic 3", "battle 2's cinematic 1"
[[nodiscard]] std::string describe(const CinematicKey& key);
[[nodiscard]] std::string_view to_string(CinematicsView::Part part) noexcept;
[[nodiscard]] std::string_view to_string(CinematicsView::End end) noexcept;
[[nodiscard]] std::string_view to_string(DialoguesView::Kind kind) noexcept;
[[nodiscard]] std::string_view to_string(DialoguesView::Step step) noexcept;

} // namespace e33::game
