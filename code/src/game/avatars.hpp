#pragma once

#include "motion.hpp"
#include "replicator.hpp"
#include "roster.hpp"
#include "subsystem.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

// AvatarGame supplies the game state for avatar visibility, streams, party ownership, aiming and scene stand-ins.
namespace e33::game
{

// Another player as this machine should show it now.
struct ShownPlayer
{
	net::PlayerId player = 0;
	std::string character;
	bool avatar = false; // walking in this map: an avatar; false: riding Esquie
	motion::MotionSample motion;
	std::optional<motion::PoseSample> pose;
	bool extrapolating = false;
	std::uint64_t delay_us = 0;
	// Walking only; `shoot`: play the aim's last shot now
	std::optional<motion::AimSample> aim;
	bool shoot = false;
};

// What another player's Esquie shows beside its pose: the splash while it swims, and the wet look after a flight that
// comes down into the sea, as its owner's own handlers show them.
struct RiderLook
{
	bool splash = false;
	bool wet = false;
	bool landing = false; // in the boat mode since a flight, not yet down on the water
	friend bool operator==(const RiderLook&, const RiderLook&) = default;
};

// The look for a tick in `mode` with the motion's EMovementMode; `was` is the last tick's mode, none for a new Esquie.
[[nodiscard]] RiderLook next_look(
	const RiderLook& look, std::optional<motion::RiderMode> was, motion::RiderMode mode, std::uint8_t movement_mode);

// A scene that swaps the character its machine's player walks as.
enum class Scene : std::uint8_t
{
	dialogue, // an NPC's forced character
	cinematic, // a cinematic's character for after
};

// Whether another player's shot is to be played now: its aim's count moved ahead of `last`, the one it was last shown
// with, by less than half the wrap, so that an older sample, shown again when the playout delay grows, plays nothing.
// `last` follows; with none, the count is taken as it is.
[[nodiscard]] bool shot_due(std::optional<std::uint8_t>& last, std::uint8_t shots);

// A name tag's opacity at `distance_m` from this machine's pawn: full up to 30 m, fading to none at 60 m.
[[nodiscard]] float name_tag_opacity(double distance_m);

// A body's name tag in the game: what it was last given, or what a tick asks of it; nullopt is nothing.
struct NameTagState
{
	std::optional<std::string> text;
	std::optional<float> opacity;
	std::optional<bool> visible;
	friend bool operator==(const NameTagState&, const NameTagState&) = default;
};

// The calls this tick asks of a tag that was last given `applied`: visible while its body is shown, no game menu is
// open, its player has a `name` and it is closer than 60 m; the text and the opacity only for a visible tag, each only
// when it changed.
[[nodiscard]] NameTagState name_tag_calls(
	const NameTagState& applied, bool body_shown, bool menu_open, double distance_m, const std::string* name);

// What the avatars need from the game. Game thread.
class AvatarGame
{
public:
	AvatarGame() = default;
	AvatarGame(const AvatarGame&) = delete;
	AvatarGame& operator=(const AvatarGame&) = delete;
	virtual ~AvatarGame() = default;

	// The host's walkable characters; nullopt while its game cannot tell (no world loaded).
	[[nodiscard]] virtual std::optional<Characters> characters() = 0;
	// The character the local pawn walks as now (GI.CurrentCharacterWorld).
	[[nodiscard]] virtual std::optional<std::string> current_character() = 0;
	// The local pawn walks as `character` from now on, as soon as it can.
	virtual void walk_as(const std::string& character) = 0;
	// This player's own streams; motion and pose are nullopt when there is no pawn to read.
	[[nodiscard]] virtual motion::PresenceSample presence() = 0;
	[[nodiscard]] virtual std::optional<motion::MotionSample> motion() = 0;
	// Move the local pawn, respecting collision and the current game state.
	[[nodiscard]] virtual bool teleport(const motion::MotionSample& destination) = 0;
	[[nodiscard]] virtual std::optional<motion::PoseSample> pose() = 0;
	// nullopt without a local world character.
	[[nodiscard]] virtual std::optional<motion::AimSample> aim() = 0;
	// Every tick: the other players to show; the ones missing are no longer shown.
	virtual void show(std::span<const ShownPlayer> players) = 0;
	// This player watches another's character: its pawn out of play while it does, back in play before it walks as a
	// character again.
	virtual void set_watching(bool watching) = 0;
	// Every tick while it watches and another player is shown: where the followed player's avatar stands, or another's.
	virtual void watch_at(const motion::MotionSample& at) = 0;
};

class Avatars final : public Subsystem
{
public:
	static constexpr std::uint8_t subsystem_id = 3;
	static constexpr std::uint8_t presence_stream = 2;
	static constexpr std::uint8_t motion_stream = 3;
	static constexpr std::uint8_t pose_stream = 4;
	// Stream numbers are the replicator's, across subsystems: 5 is the battle's
	static constexpr std::uint8_t aim_stream = 6;
	static constexpr std::uint8_t stand_in_stream = 7;

	struct Callbacks
	{
		std::function<std::uint64_t()> host_time_us;
		// A client: the host changed map; the client follows through a resync.
		std::function<void()> follow;
		// The host: the party's members changed hands.
		std::function<void()> owners_changed;
	};

	struct RemoteView
	{
		net::PlayerId player = 0;
		std::string character;
		motion::PresenceSample presence;
		bool has_presence = false;
		std::size_t samples = 0;
		std::uint64_t delay_us = 0;
		std::optional<std::uint64_t> newest_age_us;
		bool extrapolating = false;
		std::string stand_in; // empty: none
		friend bool operator==(const RemoteView&, const RemoteView&) = default;
	};
	struct View
	{
		std::map<net::PlayerId, std::string> roster;
		Owned owned;
		std::map<net::PlayerId, net::PlayerId> watching; // a watcher to the player it follows
		motion::PresenceSample presence; // this player's
		std::string stand_in; // this player's, empty: none
		std::vector<RemoteView> remotes;
		std::uint64_t switches = 0;
		friend bool operator==(const View&, const View&) = default;
	};

	Avatars(Replicator& replicator, AvatarGame& game, Callbacks callbacks);

	[[nodiscard]] std::uint8_t id() const noexcept override
	{
		return subsystem_id;
	}
	[[nodiscard]] std::string_view name() const noexcept override
	{
		return "avatars";
	}

	// This machine is in the host's game (the host: in its own): avatars may be shown and its character applied.
	void set_in_game(bool in_game);
	// The host started hosting: it walks as its current character.
	void hosting();
	// The host: a player is in the session. The party is shared again; with none of it, the player walks as a free
	// character of the collection, or watches the host's when none is.
	// `rejoined`: back in its kept place after a timeout, it gets the party members it had again, but those the host
	// gave to another player meanwhile.
	void player_joined(net::PlayerId player, bool rejoined = false);
	// The host: a player's link timed out: its party members are kept for its return. Before player_left, which shares
	// them out.
	void player_away(net::PlayerId player);
	// The host: the session window gives `player` this party member; outside the party, a free character to walk as
	// for a player with none of the party.
	void reassign(net::PlayerId player, const std::string& character);
	// The switch key on this machine; a watcher's follows the next player with a character on its map.
	void switch_pressed();
	// The host's own game activated a character on the host's pawn.
	void host_activated(const std::string& character);
	// The host: the collection or the party changed.
	void characters_changed();
	// The host: its map change finished; its clients follow.
	void map_changed();
	// A guest keeps its own position through retries and returns there only after an abandon.
	void remember_battle_entry(bool retried);
	void abandoned();
	void restore_after_abandon();
	[[nodiscard]] std::vector<net::PlayerId> teleport_targets() const;
	[[nodiscard]] bool teleport_to(net::PlayerId player);
	// This machine's game swapped the character its player walks as for a scene: `character` stands in for the
	// player's own until every such scene ended, the roster unchanged.
	void scene_swapped(Scene scene, const std::string& character);
	// Once no scene stands any more, this player walks as its own character again.
	void scene_ended(Scene scene);
	// This machine's game picked the camp's character for its player: it stands in beneath any scene's until its pick
	// or an arrival elsewhere, in or out of the game.
	void camp(const std::string& character);
	// This machine's game picks its player's character on another level, before activating it: the camp's stand-in
	// ends, and the character to activate instead is returned (its own; none while a scene stands or for a watcher).
	[[nodiscard]] std::optional<std::string> camp_left();
	// This machine's map change arrived: every scene ended with its level, the camp's stand-in is `camp_character` (the
	// camp's pick here, empty for one not made yet, which keeps it; none elsewhere), and this player walks as its
	// walker again (the host's new pawn activated the stand-in its GameInstance kept).
	void arrived(std::optional<std::string> camp_character);
	// The character this machine's player is to walk as now: a scene's stand-in, else the camp's, else its own.
	[[nodiscard]] std::optional<std::string> walker() const;
	[[nodiscard]] bool standing_in() const noexcept;
	// The character this machine's player walks as.
	[[nodiscard]] std::optional<std::string> own() const;
	// The player that has this party member.
	[[nodiscard]] std::optional<net::PlayerId> owner_of(std::string_view character) const;
	// The player has no character and watches another.
	[[nodiscard]] bool watches(net::PlayerId player) const;
	// The player whose character `watcher` watches; none for a player with a character.
	[[nodiscard]] std::optional<net::PlayerId> followed(net::PlayerId watcher) const;
	// The host: the party's walkable members, in party order.
	[[nodiscard]] std::vector<std::string> party();

	// Every tick, before the replicator's: which players to show, given to the game.
	void update();

	void on_event(const wire::Event& event) override;
	void on_request(net::PlayerId from, const wire::Request& request) override;
	void on_state(NetId id, std::uint8_t stream, std::span<const std::byte> bytes, std::uint64_t host_time_us) override;
	void write_state(std::vector<wire::StateEntry>& out) override;
	void reset() override;
	void player_left(net::PlayerId player) override;
	void write_cut(std::vector<std::byte>& out) const override;
	void read_cut(std::span<const std::byte> bytes) override;

	[[nodiscard]] View view();

private:
	enum class Type : std::uint8_t
	{
		assign = 1, // event: player u8, character
		switch_next = 2, // request
		follow = 3, // event
		owned = 4, // event: player u8, count u8, characters
		watch = 5, // event: player u8, followed u8
	};

	struct Remote
	{
		motion::PresenceSample presence;
		bool has_presence = false;
		motion::Buffer buffer;
		bool extrapolating = false;
		std::optional<std::uint8_t> shots; // the aim's count it was last shown with, while it is shown
		std::string stand_in; // empty: none
	};

	// The host: records and announces an assignment; the host's own is applied at once.
	void assign(net::PlayerId player, const std::string& character);
	// The host: shares the party among the players from `current`, announces what changed, and moves each player
	// onto its own; later, when its game cannot tell the party yet.
	void distribute();
	void distribute(const Owned& current);
	// The host: `player` walks as one of its own, else as a free character of the collection, else watches.
	void place(net::PlayerId player, const Characters& characters);
	// The host: records and announces whom a watcher follows.
	void watch(net::PlayerId player, net::PlayerId followed);
	// The host: the watchers following `player`, which no longer walks here, follow the host.
	void unfollow(net::PlayerId player);
	// The host: the player after `current` in player order with a character on the watcher's map, around the end.
	[[nodiscard]] std::optional<net::PlayerId> next_followed(net::PlayerId watcher, net::PlayerId current) const;
	[[nodiscard]] std::optional<std::uint64_t> map_of(net::PlayerId player) const;
	[[nodiscard]] const motion::MotionSample* destination(net::PlayerId player) const;
	void switch_player(net::PlayerId player);
	// This machine: its game told whether its player watches, before any walk_as.
	void sync_watching();
	void apply_own();
	// Every scene ends; with `walk`, this player walks as its base again unless its stand-in was that one.
	void end_scenes(bool walk);
	// What this player walks as with no scene: the camp's stand-in, else its own; a watcher none.
	[[nodiscard]] std::optional<std::string> base() const;
	// The stand-in shown for this player: a scene's, else the camp's.
	[[nodiscard]] std::optional<std::string> stand_in() const;
	// This player walks as its base unless that is `stood_in`, which it walked as.
	void walk_back(const std::string& stood_in);
	[[nodiscard]] bool is_host() const noexcept;

	Replicator& m_replicator;
	AvatarGame& m_game;
	Callbacks m_callbacks;
	Roster m_roster;
	std::map<net::PlayerId, Remote> m_remotes;
	std::set<net::PlayerId> m_players; // the host: the players the party is shared among
	std::vector<std::pair<std::string, net::PlayerId>> m_given; // the host's choices in the session window
	std::map<net::PlayerId, std::vector<std::string>> m_away; // the host: a timed-out player's party members
	std::map<net::PlayerId, net::PlayerId> m_watching; // a player with no character to the player it follows
	bool m_distribution_pending = false; // the host: its game could not tell the party yet
	motion::PresenceSample m_presence;
	struct BattleEntry
	{
		std::uint64_t map;
		motion::MotionSample at;
		std::uint64_t return_until_us = 0;
	};
	std::optional<BattleEntry> m_battle_entry;
	bool m_absent = false; // as last written
	std::uint8_t m_returns = 0; // from an absence, counted as jumps in this player's motion
	bool m_motion_missing = false; // as last logged
	bool m_in_game = false;
	bool m_out_of_play = false; // this machine's game was told its player watches
	std::optional<std::string> m_applied;
	std::set<Scene> m_scenes; // those standing that swapped this player's walker
	std::optional<std::string> m_stand_in; // the last one's character, while any stands
	std::optional<std::string> m_camp; // the camp's stand-in, beneath a scene's, while this player is in the camp
	std::uint64_t m_switches = 0;
};

} // namespace e33::game
