#pragma once

#include "replicator.hpp"
#include "subsystem.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The party's roster, changed by every player: the collection's members, the party, the exclusions, the members'
// health outside battle and the external companions, sent by entry at the end of each roster writer's outermost call
// and applied on every machine through the matching writer. No UE: the game side is a RosterGame.
namespace e33::game
{

// The kind of an entry; the number the messages carry.
enum class RosterKind : std::uint8_t
{
	member = 1, // GI.CharactersCollection: AddNewCharacterToCollection, RemoveCharacterFromCollection
	party, // GI.CurrentParty: GI.SetBattleParty
	exclusion, // a member's IsExcluded: SetCharacterExclusions
	health, // a member's CurrentHP: SetCharacterHP
	companions, // GI.ExternalCompanions, written in place
};

// An entry's new value.
struct RosterWrite
{
	RosterKind kind = RosterKind::member;
	std::string name; // a member's, an exclusion's or a health's character
	bool in = false; // a member joined; a character excluded
	std::vector<std::byte> state; // a joined member's S_jRPG_CharacterSaveState, as ue::values encodes it
	std::vector<std::string> names; // the party's or the external companions', in order
	double hp = 0;
	friend bool operator==(const RosterWrite&, const RosterWrite&) = default;
};

[[nodiscard]] inline RosterWrite member_joined(std::string name, std::vector<std::byte> state)
{
	return { RosterKind::member, std::move(name), true, std::move(state), {}, 0 };
}
[[nodiscard]] inline RosterWrite member_left(std::string name)
{
	return { RosterKind::member, std::move(name), false, {}, {}, 0 };
}
[[nodiscard]] inline RosterWrite party_write(std::vector<std::string> names)
{
	return { RosterKind::party, {}, false, {}, std::move(names), 0 };
}
[[nodiscard]] inline RosterWrite exclusion_write(std::string name, bool excluded)
{
	return { RosterKind::exclusion, std::move(name), excluded, {}, {}, 0 };
}
[[nodiscard]] inline RosterWrite health_write(std::string name, double hp)
{
	return { RosterKind::health, std::move(name), false, {}, {}, hp };
}
[[nodiscard]] inline RosterWrite companions_write(std::vector<std::string> names)
{
	return { RosterKind::companions, {}, false, {}, std::move(names), 0 };
}

// The roster as the game holds it. Names as the game's FName texts, compared without case.
struct CharacterRoster
{
	struct Member
	{
		std::string name;
		bool excluded = false;
		double hp = 0;
		friend bool operator==(const Member&, const Member&) = default;
	};
	std::vector<Member> members; // GI.CharactersCollection, in its order
	std::vector<std::string> party; // GI.CurrentParty
	std::vector<std::string> companions; // GI.ExternalCompanions
	friend bool operator==(const CharacterRoster&, const CharacterRoster&) = default;
};

// What the roster needs from the game. Game thread.
class RosterGame
{
public:
	RosterGame() = default;
	RosterGame(const RosterGame&) = delete;
	RosterGame& operator=(const RosterGame&) = delete;
	virtual ~RosterGame() = default;

	// The roster; nullopt when there is no GameInstance to read. A read of memory only.
	[[nodiscard]] virtual std::optional<CharacterRoster> read() = 0;
	// The characters manager exists: a member's, an exclusion's or a health's writer can be called now.
	[[nodiscard]] virtual bool ready() = 0;
	// Calls the kind's writer; false when it could not be called: its owner is missing, or a joined member's state does
	// not decode on this build.
	virtual bool write(const RosterWrite& write) = 0;
};

inline constexpr std::size_t roster_changes_kept = 32;
inline constexpr std::size_t max_roster_names = 16; // a party's or the external companions'
inline constexpr std::size_t max_roster_state = 48 * 1024; // a joined member's state, under wire::max_payload

class RosterState final : public Subsystem
{
public:
	static constexpr std::uint8_t subsystem_id = 9;

	enum class State : std::uint8_t
	{
		sent, // made here
		applied,
		equal, // this machine had it
		failed, // the writer left the entry otherwise
		held, // for a characters manager
		dropped, // held when this machine started over from a snapshot, or replication stopped
		refused, // the host: a client's team page took a member out of the party
	};
	// The writer a span starts with, as far as the host's rule needs it.
	enum class Writer : std::uint8_t
	{
		other,
		party_removal, // RemoveCharacterFromParty, outermost only on the team page
	};
	struct Record
	{
		net::PlayerId origin = net::host_player;
		RosterWrite change; // a joined member's state left out
		State state = State::sent;
		friend bool operator==(const Record&, const Record&) = default;
	};
	struct View
	{
		std::vector<Record> changes; // the newest first
		std::uint64_t sent = 0; // this machine's own: events from the host, requests from a client
		std::uint64_t applied = 0;
		std::uint64_t equal = 0;
		std::uint64_t failed = 0;
		std::size_t held = 0; // now
		std::uint64_t dropped = 0;
		std::uint64_t refused = 0;
		std::uint64_t malformed = 0;
		friend bool operator==(const View&, const View&) = default;
	};

	// `in_battle`: what the game writes now is a shared battle's (Battle::active(), outside this machine's own dialogue
	// but at its battle step). `in_copy`: it plays another machine's cinematic. `distribute`: the host shares the party
	// out again (Avatars::characters_changed).
	RosterState(Replicator& replicator, RosterGame& game, std::function<bool()> in_battle,
		std::function<bool()> in_copy, std::function<void()> distribute);

	[[nodiscard]] std::uint8_t id() const noexcept override
	{
		return subsystem_id;
	}
	[[nodiscard]] std::string_view name() const noexcept override
	{
		return "roster";
	}

	// The hooks. They read the roster through RosterGame and call nothing else in the game.
	// A roster writer's call starts or ends: the outermost one reads the roster at its start and end, and sends each
	// entry that changed, unless this subsystem's own apply, a heal or a shared battle made it. A client sends a party
	// removal's span as a removal, which the host refuses.
	void writer_started(Writer writer = Writer::other);
	void writer_ended();
	// AddNewCharacterToCollection starts, at any depth: the state the member joins from.
	void member_joining(std::string name, std::vector<std::byte> state);
	// World heals (FullHealAllCharacters, HealParty) start or end: they run on every machine already.
	void heal_started();
	void heal_ended();

	// Every tick, before the game's own: the changes held for a characters manager, applied in order once there is one.
	void tick();
	// Changes are held for a characters manager.
	[[nodiscard]] bool holds() const noexcept
	{
		return !m_held.empty();
	}

	void on_event(const wire::Event& event) override;
	void on_request(net::PlayerId from, const wire::Request& request) override;
	void reset() override;

	[[nodiscard]] View view() const;

private:
	struct Span
	{
		std::optional<CharacterRoster> before; // nullopt: it could not be read
		bool own = false; // not sent
		Writer writer = Writer::other; // the outermost one's
		std::vector<std::pair<std::string, std::vector<std::byte>>> joining;
	};
	struct Pending
	{
		net::PlayerId origin = net::host_player;
		RosterWrite write;
	};

	void send(const RosterWrite& write, Writer writer);
	void receive(Pending pending);
	// The host: a client's party removal, refused when it takes out a member of the host's party; its party then goes
	// back to that client alone.
	void removal(Pending pending);
	// Applies the change; the host then sends it on with its origin.
	void settle(const Pending& pending, bool was_held);
	[[nodiscard]] State apply(const RosterWrite& write);
	void count(State state);
	void record(net::PlayerId origin, const RosterWrite& write, State state, bool was_held = false);

	Replicator& m_replicator;
	RosterGame& m_game;
	std::function<bool()> m_in_battle;
	std::function<bool()> m_in_copy;
	std::function<void()> m_distribute;
	bool m_applying = false;
	std::uint32_t m_depth = 0; // writers' calls in progress
	std::uint32_t m_heals = 0;
	Span m_span; // the outermost call's
	std::deque<Pending> m_held;
	std::deque<Record> m_records;
	View m_counts;
};

// The entries a writer's outermost call changed, in the order they are sent: the members that left, those that joined
// (with the state each joined from; one with none is left out and logged), the exclusions (those brought back first),
// the party, the health of the members there before and after, the external companions.
[[nodiscard]] std::vector<RosterWrite> roster_changes(const CharacterRoster& before, const CharacterRoster& after,
	std::span<const std::pair<std::string, std::vector<std::byte>>> joining);
// The roster holds the entry: a member in the collection or not, the same party or companions, a member excluded or
// not, a member's HP.
[[nodiscard]] bool roster_holds(const CharacterRoster& roster, const RosterWrite& write);
// The team page's toggle on `character` takes it out of the party, as its page does: a member of a party of two or more
// with another member alive. Otherwise it adds the character to a free slot, or the game refuses the press itself.
[[nodiscard]] bool toggle_takes_out(const CharacterRoster& roster, std::string_view character) noexcept;

[[nodiscard]] std::string_view to_string(RosterKind kind) noexcept;
[[nodiscard]] std::string_view to_string(RosterState::State state) noexcept;
// A value as the dev window shows it: "joined" or "left", the names ("none" for an empty list), "excluded" or "back",
// the HP.
[[nodiscard]] std::string value_text(const RosterWrite& write);
// A change as the logs and the dev window show it: "Maelle joined", "party = Gustave, Maelle", "Monoco excluded",
// "Gustave HP 1234.5", "external companions = none".
[[nodiscard]] std::string describe(const RosterWrite& write);

} // namespace e33::game
