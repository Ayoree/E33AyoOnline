#pragma once

#include "replicator.hpp"
#include "subsystem.hpp"

#include <e33/game/story_view.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// A cinematic any player sets off plays on every machine in the game: shared from its origin, a copy started on each
// other machine once it is free, every start held at one barrier until each player is ready, the pause shared and the
// skip a vote; a shared battle's cinematics, which every machine plays already, held and paused alike. No UE: the game
// side is a CinematicGame.
namespace e33::game
{

// A TriggerCinematic call as its machine reads it.
struct CinematicPlay
{
	// What makes two cinematics one, compared without case: the level sequence's path, else the video
	// source's, and the cinematic's ID (empty for None)
	std::string sequence;
	std::string id;
	// A lighting game action's scenario at the end, as ue::values writes a soft reference (empty when unset);
	// none for a call made outside one
	std::optional<std::string> lighting;
	// S_TriggerCinematicVariables as ue::values encodes it, the media texture and the game action after it left out;
	// empty when it could not be encoded
	std::vector<std::byte> parameters;
	friend bool operator==(const CinematicPlay&, const CinematicPlay&) = default;
};

// The call where a cinematic's start was held at the barrier.
enum class CinematicStart : std::uint8_t
{
	sequence, // PlayCinematicWithLevelSequence
	video, // PlayCinematicWithMediaPlayer
};

// What the cinematics need from the game: this machine's cinematic system. Game thread.
class CinematicGame
{
public:
	CinematicGame() = default;
	CinematicGame(const CinematicGame&) = delete;
	CinematicGame& operator=(const CinematicGame&) = delete;
	virtual ~CinematicGame() = default;

	// A copy waits for battles, dialogue, game actions, menus, pauses, saves, loads and other cinematics to finish.
	[[nodiscard]] virtual bool free() = 0;
	// Starts a copy: the parameters decoded and TriggerCinematic called with them and no latent action, the world's
	// lighting scenario kept first when `lighting`. Its TriggerCinematic hook calls Cinematics::triggered inside. False
	// when nothing started: the parameters could not be decoded (an asset neither found nor loaded).
	[[nodiscard]] virtual bool start_copy(std::span<const std::byte> parameters, bool lighting) = 0;
	// This machine's own call, gone on already, became a copy: the game action after it written out of the
	// cinematic system's CurrentTriggerCinematicParameters.
	virtual void leave_out_game_action() = 0;
	// Calls the start held at the barrier; its hook calls Cinematics::hold_start inside.
	virtual void release_start(CinematicStart start) = 0;
	// A copy's step after its ExecutePostCinematicTransition: on the level's main lighting actor, the scenario
	// `scenario` resolves to in this world, else the one kept at the copy's start.
	virtual void make_lighting(std::string_view scenario) = 0;
	// The cinematic system's CinematicPaused; whether this machine is in the photo mode the cinematic opened.
	[[nodiscard]] virtual bool paused() = 0;
	[[nodiscard]] virtual bool in_photo_mode() = 0;
	// PauseCinematic(), SkipCinematic(), GI.ExitPhotoMode(); their hooks call back inside, which the subsystem knows
	// as its own.
	virtual void press_pause() = 0;
	virtual void press_skip() = 0;
	virtual void exit_photo_mode() = 0;
};

inline constexpr std::size_t max_cinematic_participants = 16;
inline constexpr std::size_t max_cinematic_parameters = 16 * 1024;
inline constexpr std::size_t max_cinematic_text = 1024; // a sequence's path, an ID, a lighting scenario
inline constexpr std::size_t cinematics_kept = 8;

class Cinematics final : public Subsystem
{
public:
	static constexpr std::uint8_t subsystem_id = 10;

	// What a TriggerCinematic call is.
	enum class Call : std::uint8_t
	{
		own, // it plays here alone: outside a session's game, with no other player in it, or refused
		shared, // set off here: sent to every player in the game, its start held at the barrier
		copy, // the subsystem's own start of another machine's cinematic
		matched, // This machine's part of an equal shared cinematic; the game action after it is left out of
				 // the call
		battle, // the shared battle's k-th: every machine plays its own
	};
	using Part = CinematicsView::Part;
	using End = CinematicsView::End;
	using Participant = CinematicsView::Participant;
	using Taking = CinematicsView::Taking;
	using Last = CinematicsView::Last;
	using View = CinematicsView;
	// What the corner notices say once; the shared pause is the view's (Taking::paused_by).
	struct Notice
	{
		enum class Kind : std::uint8_t
		{
			refused, // `player`'s cutscene plays for them alone: another one waits for its start
		};
		Kind kind = Kind::refused;
		net::PlayerId player = 0;
		friend bool operator==(const Notice&, const Notice&) = default;
	};
	// What the subsystem learns from Coop.
	struct Context
	{
		std::function<std::optional<std::uint32_t>()> battle; // the shared battle's number here, nullopt outside one
		std::function<std::vector<net::PlayerId>()> battle_players; // the host: the shared battle's, itself first
		std::function<std::vector<net::PlayerId>()> clients_in_game; // the host: the clients in its game
		// The host: a client whose ready and vote nothing waits for: a watcher, in a shared battle's cinematic
		// (`in_battle`) one that controls no hero
		std::function<bool(net::PlayerId, bool in_battle)> watches;
	};

	Cinematics(Replicator& replicator, CinematicGame& game, Context context);

	[[nodiscard]] std::uint8_t id() const noexcept override
	{
		return subsystem_id;
	}
	[[nodiscard]] std::string_view name() const noexcept override
	{
		return "cinematics";
	}

	// --- The hooks ---

	// TriggerCinematic's pre hook: what the call is. A cinematic already playing here is over: the game takes the new
	// one in its place.
	[[nodiscard]] Call triggered(const CinematicPlay& play);
	// PlayCinematicWithLevelSequence's or PlayCinematicWithMediaPlayer's pre hook: true skips the call, held at the
	// barrier until every player is ready; release_start calls it again then.
	[[nodiscard]] bool hold_start(CinematicStart start);
	// ExecutePostCinematicTransition's pre hook: a copy with lighting makes its step at the next tick, though its
	// cleanup may come within the call.
	void post_transition();
	// CleanUpAfterCinematic's pre hook: this machine's cinematic is over. Before the call's end, where the latent
	// action it finishes can set the next cinematic of a chain off.
	void ending();
	// This machine's map changed: a cinematic playing here is over with its world.
	void world_changed();
	// PauseCinematic's post hook, CinematicPaused changed by a call made outside the photo mode's request.
	void pause_changed(bool paused);
	// OnExitPhotoMode's post hook: the cinematic goes on.
	void photo_mode_left();
	// SkipCinematic's pre hook: true skips the call, which goes as this machine's vote.
	[[nodiscard]] bool skip_pressed();

	// This machine plays another machine's cinematic: from its TriggerCinematic call to the start of its
	// CleanUpAfterCinematic, its writes are not sent.
	[[nodiscard]] bool in_copy() const noexcept;

	// Every tick: the host's participants still in the game, a copy's lighting step, the shared pause and skip
	// applied here, and the next copy started once this machine is free.
	void tick();
	// The notices since the last call.
	[[nodiscard]] std::vector<Notice> take_notices();

	void on_event(const wire::Event& event) override;
	void on_request(net::PlayerId from, const wire::Request& request) override;
	void reset() override;
	void player_left(net::PlayerId player) override;

	[[nodiscard]] View view() const;

	// The messages' types, public for the tests.
	enum class Type : std::uint8_t
	{
		play = 1, // request, event
		refused, // event
		ready, // request
		go, // event
		pause, // request, event
		vote, // request
		votes, // event
		skip, // event
		ended, // request
		waiting, // event
	};

private:
	// This machine's part in a shared cinematic
	struct Taken
	{
		net::PlayerId origin = net::host_player;
		CinematicPlay play; // its parameters dropped once the copy started
		std::vector<net::PlayerId> participants;
		std::vector<net::PlayerId> waiting;
		std::vector<net::PlayerId> voters;
		Part part = Part::pending;
		bool copy = false;
		bool matched = false;
		std::optional<CinematicStart> held;
		bool go = false;
		bool paused = false;
		net::PlayerId paused_by = net::host_player;
		std::optional<bool> want_paused; // the shared pause, pressed here until it holds
		std::uint32_t pauses_in_flight = 0; // a client's own pauses the host has yet to relay
		bool skip_due = false;
		bool skipped = false;
	};
	// A client's own play the host has yet to answer
	struct Asked
	{
		CinematicPlay play; // its identity alone
		Part part = Part::starting;
		std::optional<CinematicStart> held;
		bool ended = false;
	};
	// The host's account of a shared cinematic
	struct Shared
	{
		CinematicPlay play; // its identity alone
		std::vector<net::PlayerId> participants; // still in it
		std::set<net::PlayerId> ready;
		std::set<net::PlayerId> ended;
		std::set<net::PlayerId> voters;
		std::vector<net::PlayerId> waiting; // as last told
		bool go = false;
		bool skip = false;
	};
	// The cinematic playing on this machine
	struct Current
	{
		enum class Kind : std::uint8_t
		{
			own, // not shared
			taken, // m_taken[key]
			asked, // m_asked[number]
		};
		Kind kind = Kind::own;
		CinematicKey key;
		std::uint32_t number = 0;
	};

	[[nodiscard]] bool is_host() const noexcept;
	[[nodiscard]] Taken* taken(const CinematicKey& key);
	[[nodiscard]] Taken* current_taken();
	[[nodiscard]] Call battle_call(std::uint32_t battle);
	[[nodiscard]] Call own_call(const CinematicPlay& play);
	// The host: a play from `origin` (its local number, 0 for its own) that no shared cinematic matches
	void host_play(net::PlayerId origin, std::uint32_t number, const CinematicPlay& play);
	void emit_refused(net::PlayerId origin, std::uint32_t number);
	void on_play(net::PlayerId origin, std::uint32_t number, const CinematicKey& key,
		std::vector<net::PlayerId> participants, CinematicPlay play);
	void on_refused(net::PlayerId origin, std::uint32_t number);
	void start_copy(CinematicKey key); // a copy of the key: its entry can go
	// The go came: the start held here is called now
	void release(Taken& part);
	void end_current(End end);
	// This machine's part tells the host: directly on the host, as a request on a client
	void send_ready(const CinematicKey& key);
	void send_ended(const CinematicKey& key, bool started);
	void send_pause(const CinematicKey& key, bool paused);
	void send_vote(const CinematicKey& key);
	// The host's account
	Shared* shared_for(const CinematicKey& key, net::PlayerId asking);
	void mark_ready(const CinematicKey& key, net::PlayerId player);
	void mark_ended(const CinematicKey& key, net::PlayerId player);
	void mark_vote(const CinematicKey& key, net::PlayerId player);
	void relay_pause(const CinematicKey& key, net::PlayerId from, bool paused);
	void drop_participant(const CinematicKey& key, net::PlayerId player);
	// The host: the go and the skip wait for that participant; a watcher's late ready gets the go alone
	[[nodiscard]] bool waited(const CinematicKey& key, net::PlayerId player) const;
	void settle(const CinematicKey& key);
	void emit_go(const CinematicKey& key, Shared& shared);
	void emit_votes(const CinematicKey& key, const Shared& shared);
	// The pause, the photo mode and the skip, pressed here until they hold
	void apply_controls(Taken& part);
	void apply_pause(Taken& part, bool paused, net::PlayerId from);
	void press(void (CinematicGame::*call)());
	void record(const CinematicKey& key, const Taken& part, End end);

	Replicator& m_replicator;
	CinematicGame& m_game;
	Context m_context;
	std::map<CinematicKey, Taken> m_taken;
	std::map<std::uint32_t, Asked> m_asked;
	std::map<CinematicKey, Shared> m_shared; // the host's
	std::optional<Current> m_current;
	std::uint32_t m_next = 0; // the host's last number, a client's last local one; never reset, so a late answer
							  // to a play made before a start over matches nothing
	std::optional<std::uint32_t> m_battle; // the battle whose cinematics are counted
	std::uint32_t m_battle_count = 0;
	std::optional<CinematicKey> m_starting; // a copy's own TriggerCinematic call
	bool m_started = false; // that call reached the hook
	bool m_pressing = false; // a call the subsystem makes
	bool m_holding = false; // inside hold_start: a go now lets the start go on rather than calling it again
	std::optional<std::string> m_lighting_due;
	std::vector<Notice> m_notices;
	std::deque<Last> m_last;
	View m_counts;
};

[[nodiscard]] std::string_view to_string(Cinematics::Call call) noexcept;
// Two cinematics are one: the same sequence or video and the same ID, without case.
[[nodiscard]] bool same_cinematic(const CinematicPlay& a, const CinematicPlay& b) noexcept;

} // namespace e33::game
