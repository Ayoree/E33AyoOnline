#pragma once

#include "motion.hpp"
#include "net_id.hpp"
#include "replicator.hpp"
#include "subsystem.hpp"

#include <e33/game/story_view.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// A dialogue runs in its talker's game and every other player sees it: its overlay's lines, choices, the pick and its
// steps, sent whenever they change. This machine's press on an NPC another player talks to watches that dialogue from
// the talker's camera; a player with no character watches the dialogues of the player it follows by itself. No UE: the
// dialogue adapter calls the hooks.
namespace e33::game
{

// A text of a view: its key in the game's data when it has one, and the talker's string, which another machine shows
// for a text it does not build.
struct DialogueText
{
	enum class Source : std::uint8_t
	{
		none = 0, // built at run time
		table = 1, // a string table entry: `id` the table's path
		localized = 2, // a localized text: `id` its namespace, often empty
	};
	Source source = Source::none;
	std::string id{};
	std::string key{};
	std::string text{};

	// The same text in the game's data, whatever the talker read of it
	[[nodiscard]] bool same_key(const DialogueText& other) const noexcept
	{
		return source == other.source && id == other.id && key == other.key;
	}
	friend bool operator==(const DialogueText&, const DialogueText&) = default;
};

// What a dialogue's overlay shows its talker.
struct DialogueView
{
	using Kind = DialoguesView::Kind;
	using Step = DialoguesView::Step;
	// ETextGender, the talker's walker's: a line's forms
	enum class Gender : std::uint8_t
	{
		masculine = 0,
		feminine = 1,
		neuter = 2,
		none = 255, // a line given no gender context (a question's)
	};

	std::uint32_t number = 0; // the talker's own count
	Kind kind = Kind::dialogue;
	Step step = Step::ended;
	NetId npc; // its placed ID, none for an NPC without one or a question
	DialogueText speaker{};
	DialogueText line{};
	Gender gender = Gender::none; // the line's
	std::vector<DialogueText> choices{};
	std::int32_t picked = -1; // the choice picked, -1 for none
	friend bool operator==(const DialogueView&, const DialogueView&) = default;
};

inline constexpr std::size_t max_dialogue_line = 1024;
inline constexpr std::size_t max_dialogue_choice = 256;
inline constexpr std::size_t max_dialogue_name = 64;
inline constexpr std::size_t max_dialogue_choices = 8;
inline constexpr std::size_t max_dialogue_text_id = 512;
inline constexpr std::size_t max_dialogue_text_key = 256;

// A text as the view carries it: the rich text's tags taken out and its escapes undone, cut at `limit` bytes on a
// character's boundary.
[[nodiscard]] std::string dialogue_text(std::string_view text, std::size_t limit);

// --- A watched dialogue's scene ---
//
// The talker sends what its dialogue does at the moment it does it (a shot at each cut, each camera animation's start
// and end, each line's animation and voice, a speaker's hide, jump or rest), and a scene state brings a watcher in
// midway; the watcher replays it on its own copies through the game's calls. Nothing goes every tick. These types are
// game-free: the adapter reads the game into them and makes the game's calls from them.

// Location in cm and rotation in degrees, relative to an owner actor or in the world.
struct SceneTransform
{
	motion::Vector location{};
	motion::Rotator rotation{};
	friend bool operator==(const SceneTransform&, const SceneTransform&) = default;
};

// A camera's lens: a cine camera's settings, else a plain field of view.
struct SceneLens
{
	bool cine = false;
	float fov = 0; // degrees, when not a cine camera
	float focal_length = 0; // mm
	float aperture = 0;
	float sensor_width = 0;
	float sensor_height = 0;
	float focus_distance = 0; // the rig's automatic focus: a change of it alone is no new shot
	friend bool operator==(const SceneLens&, const SceneLens&) = default;
};

// The active dialogue camera as a shot: where it sits and its lens.
struct SceneShot
{
	enum class Placement : std::uint8_t
	{
		own_view = 0, // the talker's own player view: the watcher keeps its own
		owner = 1, // relative to an owner actor (a placed speaker or the talker's pawn)
		world = 2, // a world transform (a dynamic speaker, no copy on the watcher)
	};
	Placement placement = Placement::own_view;
	NetId owner; // placement owner: the placed actor, or the talker's player for its pawn
	SceneTransform transform; // relative to the owner, or in the world
	SceneLens lens;
	std::uint8_t cuts = 0; // wrapping: the talker counts a new shot
	friend bool operator==(const SceneShot&, const SceneShot&) = default;
};

// A camera animation the dialogue plays, from the camera modifier's ActiveAnimations.
struct SceneAnimation
{
	std::uint32_t handle = 0; // the talker's, to pair a start with its end
	std::string sequence; // its object path
	// FCameraAnimationParams
	float play_rate = 1;
	float scale = 1;
	std::uint8_t ease_in_type = 0;
	float ease_in_duration = 0;
	std::uint8_t ease_out_type = 0;
	float ease_out_duration = 0;
	bool loop = false;
	std::int32_t start_offset = 0;
	bool random_start = false;
	float duration_override = 0;
	std::uint8_t play_space = 0;
	motion::Rotator user_play_space{};
	friend bool operator==(const SceneAnimation&, const SceneAnimation&) = default;
};

// A line's voice at its speaker.
struct SceneVoice
{
	NetId speaker; // the speaker's, kind none for none
	std::uint16_t line = 0; // the line count it belongs to
	std::string sound; // its object path, empty for none
	friend bool operator==(const SceneVoice&, const SceneVoice&) = default;
};

// A placed speaker moved by its dialogue's script, not by a replayed animation, or a placed actor the script
// hides or shows.
struct ScenePlace
{
	enum class How : std::uint8_t
	{
		hide = 0, // its hidden state or its root's visibility changed
		jump = 1, // it moved more than 50 cm in one tick
		rest = 2, // it came to rest away from where it was last sent
		seen = 3, // it joined the scene while watched
	};
	NetId id; // placed
	SceneTransform transform;
	bool hidden = false; // bHidden
	bool visible = true; // its root component's bVisible
	How how = How::hide;
	friend bool operator==(const ScenePlace&, const ScenePlace&) = default;
};

// A line's animation on a speaker: the speaker and encoded FS_Dialogue_AnimationParameters.
struct SceneLineAnimation
{
	NetId speaker; // placed, or the talker's player for its own pawn
	std::vector<std::byte> params;
	friend bool operator==(const SceneLineAnimation&, const SceneLineAnimation&) = default;
};

// One change of the talker's scene, sent as a `scene` message.
struct SceneEvent
{
	enum class Kind : std::uint8_t
	{
		shot = 1,
		animation_start = 2,
		animation_end = 3,
		line_animation = 4,
		voice = 5,
		place = 6,
	};
	std::uint32_t number = 0; // the talker's dialogue
	Kind kind = Kind::shot;
	SceneShot shot{}; // kind shot
	SceneAnimation animation{}; // kind animation_start; animation_end uses animation.handle
	SceneLineAnimation line{}; // kind line_animation
	SceneVoice voice{}; // kind voice
	ScenePlace place{}; // kind place
	friend bool operator==(const SceneEvent&, const SceneEvent&) = default;
};

inline constexpr std::size_t max_scene_sequence = 1024;
inline constexpr std::size_t max_scene_params = 4096;
inline constexpr std::size_t max_scene_animations = 8;
inline constexpr std::size_t max_scene_state_speakers = 16;
inline constexpr std::size_t max_scene_sound = 1024;

// What makes the talker send a change.
inline constexpr float scene_jump_cm = 50; // a move this far in one tick is a jump
inline constexpr float scene_rest_cm = 5; // a rest, or a shot by the cm it is from the last sent
inline constexpr float scene_rest_deg = 2;
inline constexpr float scene_still_cm = 0.1f; // below this in a tick a speaker is not moving
inline constexpr float scene_still_deg = 0.05f;
inline constexpr float scene_shot_cm = 1; // a shot's transform this far from the last is a new shot
inline constexpr float scene_shot_deg = 0.1f;

// A placed speaker in a scene state: where it stands, hidden or not, its root shown or not, and its last line
// animation (none when empty).
struct SceneStateSpeaker
{
	NetId id; // placed
	SceneTransform transform;
	bool hidden = false; // bHidden
	bool visible = true; // its root component's bVisible
	std::vector<std::byte> line; // its last line animation, empty for none
	friend bool operator==(const SceneStateSpeaker&, const SceneStateSpeaker&) = default;
};

// The talker's whole scene, sent as a `scene_state` message to a watcher that comes in midway.
struct SceneState
{
	net::PlayerId watcher = 0;
	std::uint32_t number = 0;
	SceneShot shot{};
	std::vector<SceneAnimation> animations{}; // the looping ones under way
	std::vector<SceneStateSpeaker> speakers{};
	std::uint16_t voiced = 0; // the line count voiced last
	friend bool operator==(const SceneState&, const SceneState&) = default;
};

// What the adapter reads of the talker's scene each tick. The subsystem diffs it and sends only the
// changes, and only while watched; the shot's cut count is the subsystem's, not the reads'.
struct SceneReads
{
	SceneShot shot{}; // the current shot; placement own_view when there is no dialogue camera
	bool shot_cut = false; // the active camera component or view target changed: a cut though the transform holds
	std::vector<SceneAnimation> animations{}; // the active set this tick
	// each placed speaker, and each placed actor the script hid or showed: id, transform, hidden, visible (its line is
	// ignored)
	std::vector<SceneStateSpeaker> speakers{};
};

// The scene the watcher replays, kept from its state and the events since. The adapter reads it and makes
// the game's calls; the newest per placed ID is kept for a speaker that loads late.
struct WatchedScene
{
	std::uint32_t number = 0;
	SceneShot shot{};
	std::vector<SceneAnimation> animations{};
	std::vector<SceneStateSpeaker> speakers{}; // by ID, placed and the talker's own pawn
	SceneVoice voice{}; // the last voice; voice.line is the line voiced last
	friend bool operator==(const WatchedScene&, const WatchedScene&) = default;
};

class DialogueViews final : public Subsystem
{
public:
	static constexpr std::uint8_t subsystem_id = 11;
	// Stream keyed by player ID
	static constexpr std::uint8_t watch_stream = 10; // the talker this player watches
	static constexpr net::PlayerId no_talker = 255;

	// What the corner notices say once.
	struct Notice
	{
		enum class Kind : std::uint8_t
		{
			busy, // this machine's press on an NPC `player` is talking to was refused: it watches already
		};
		Kind kind = Kind::busy;
		net::PlayerId player = 0;
		friend bool operator==(const Notice&, const Notice&) = default;
	};
	// Which texts of another player's view show built from this machine's game at their last arrival
	struct Built
	{
		bool speaker = false;
		bool line = false;
		std::vector<bool> choices{};
		friend bool operator==(const Built&, const Built&) = default;
	};
	struct Shown
	{
		net::PlayerId talker = 0;
		DialogueView view;
		Built built{};
		friend bool operator==(const Shown&, const Shown&) = default;
	};
	struct Watcher
	{
		net::PlayerId player = 0;
		net::PlayerId talker = 0;
		friend bool operator==(const Watcher&, const Watcher&) = default;
	};
	// Which text of a view another machine builds
	struct TextAt
	{
		enum class Part : std::uint8_t
		{
			speaker,
			line,
			choice,
		};
		Part part = Part::speaker;
		std::uint8_t choice = 0;
		friend bool operator==(const TextAt&, const TextAt&) = default;
	};
	struct View
	{
		// By talker, this machine's own among them; an ended one kept until the next. Each text as shown here: the
		// other players' built from this machine's game where it could be.
		std::vector<Shown> views;
		std::optional<net::PlayerId> watching; // the talker this machine watches
		std::vector<Watcher> watchers; // every player's watch as this machine knows it, its own among them
		std::uint64_t sent = 0; // this machine's views
		std::uint64_t received = 0; // the others'
		std::uint64_t refused = 0; // presses on an NPC another player talks to, while watching
		std::uint64_t watches = 0; // begun here
		std::uint64_t unbuilt = 0; // the others' keyed texts this machine could not build, shown as sent
		std::uint64_t scene_sent = 0; // scene changes and states this machine's dialogue sent
		std::uint64_t scene_received = 0; // scene changes and states this machine's watch applied
		std::uint64_t malformed = 0;
		friend bool operator==(const View&, const View&) = default;
	};
	// What the subsystem learns from Coop and the adapter.
	struct Context
	{
		std::function<std::vector<net::PlayerId>()> clients_in_game; // the host: the clients in its game
		std::function<std::uint64_t()> host_time_us;
		// The NPC with this placed ID is loaded here: only then is a followed player's dialogue joined
		std::function<bool(NetId)> loaded{};
		// A keyed text of `talker`'s view built from this machine's game, a line with its gender: its string as the
		// game gives it, or why not. Called at an arrival for each text whose key or gender changed; none shows every
		// text as sent.
		std::function<std::expected<std::string, std::string>(
			net::PlayerId talker, TextAt at, const DialogueText& text, DialogueView::Gender gender)>
			build{};
	};

	DialogueViews(Replicator& replicator, Context context);

	[[nodiscard]] std::uint8_t id() const noexcept override
	{
		return subsystem_id;
	}
	[[nodiscard]] std::string_view name() const noexcept override
	{
		return "dialogue views";
	}

	// --- The hooks, on the talker's machine ---

	// BP_DialogueSystemComponent_C.ActivateDialogue: a dialogue with its NPC begins.
	void dialogue_started(NetId npc);
	// EndDialogue.
	void dialogue_ended();
	// WBP_DialogueOverlay_C.SetDialogueLines, SetChoices: the texts as the game gives them, each with its key, a line
	// with the gender its format took. With no dialogue under way they begin a question.
	void lines(DialogueText speaker, DialogueText line, DialogueView::Gender gender);
	void choices(std::span<const DialogueText> choices);
	// Either OnChoiceMade: the pick, shown with the choices until the next line; a question ends with it.
	void choice_made(std::int32_t index);
	// The character selector, the merchant window or the battle opened by the dialogue (characters, trading or
	// battle), and their end.
	void step_started(DialogueView::Step step);
	void step_ended();
	// This machine's map changed: a dialogue under way here is over with its world.
	void world_changed();

	// This machine's player pressed `npc`. The other player talking to it, when one is: the press is skipped, and this
	// machine watches that dialogue unless it watches one already.
	[[nodiscard]] std::optional<net::PlayerId> press(NetId npc);
	// A player's dialogue or question is under way, as this machine knows it.
	[[nodiscard]] bool talking(net::PlayerId player) const;
	// This machine's own dialogue or question is under way and not at its battle step: what the game writes now is
	// that dialogue's, whether or not a shared battle started over it.
	[[nodiscard]] bool talking_outside_battle() const;

	// --- A watch ---

	// Every tick, before tick(): the player whose character this machine's player watches, none while it has a
	// character. That player's dialogue is watched by itself once its NPC is loaded here, and its next one again after
	// a leave.
	void follow(std::optional<net::PlayerId> player);
	// The pause input: this machine stops watching.
	void stop_watching();
	// The talker this machine watches.
	[[nodiscard]] std::optional<net::PlayerId> watching() const;
	// This machine's watch was begun by following its talker, not by a press: the switch key may move on.
	[[nodiscard]] bool watch_followed() const;
	// The view this machine watches, each text as shown here; none while it watches none.
	[[nodiscard]] std::optional<Shown> watched() const;
	// The players watching this machine's dialogue under way.
	[[nodiscard]] std::vector<net::PlayerId> watched_by() const;

	// --- The talker's scene, on the talker's machine ---

	// Every tick while this machine's dialogue is under way: the current shot, camera animations and placed speakers.
	// The subsystem keeps the scene, watched or not, and sends each change as a `scene` message while a watcher has it.
	void scene_tick(const SceneReads& reads);
	// The dialogue system's PlayAnimation pre hook: a line's animation on its speaker (a placed speaker or this
	// machine's own pawn), encoded parameters.
	void scene_line_animation(NetId speaker, std::vector<std::byte> params);
	// PlayAudioForCurrentSpeaker: the line's voice, its speaker and the line count.
	void scene_voice(NetId speaker, std::uint16_t line, std::string sound);

	// The scene this machine watches, kept since its scene state arrived; none before it (the watcher keeps its own
	// view until then).
	[[nodiscard]] std::optional<WatchedScene> watched_scene() const;

	// Every tick: this machine's view sent once it can be, and on the host the views of clients out of its game ended.
	void tick();
	// The notices since the last call.
	[[nodiscard]] std::vector<Notice> take_notices();

	void on_event(const wire::Event& event) override;
	void on_request(net::PlayerId from, const wire::Request& request) override;
	void on_state(NetId id, std::uint8_t stream, std::span<const std::byte> bytes, std::uint64_t host_time_us) override;
	void write_state(std::vector<wire::StateEntry>& out) override;
	void reset() override;
	void player_left(net::PlayerId player) override;

	[[nodiscard]] View view() const;

	// The messages' types, public for the tests.
	enum class Type : std::uint8_t
	{
		view = 1, // request, event
		scene = 2, // request, event: one change of the talker's scene
		scene_state = 3, // request, event: the talker's whole scene to a new watcher
	};

private:
	struct Watch
	{
		net::PlayerId talker = 0;
		std::uint32_t number = 0; // the talker's dialogue watched
		bool followed = false; // begun by following its talker
	};
	struct ShownText
	{
		std::string text{};
		bool built = false;
	};
	// Another player's view: what came, which the views compare, and each text as shown here
	struct Other
	{
		DialogueView view{};
		ShownText speaker{};
		ShownText line{};
		std::vector<ShownText> choices{};
	};

	// This machine's view under way, else a question begun for an overlay call
	DialogueView& own_or_question();
	// This machine's view out when it changed and the replication can carry it
	void publish();
	// The host: a talker's view to every player
	void emit(net::PlayerId talker, const DialogueView& view);
	void apply(net::PlayerId talker, DialogueView view);
	// A text that came as shown here: as shown for `before` while its key and gender stay, else built
	ShownText shown(net::PlayerId talker, TextAt at, const DialogueText& text, DialogueView::Gender gender,
		const DialogueText* before, bool same_gender, const ShownText& shown_before);
	[[nodiscard]] static Shown shown_of(net::PlayerId talker, const Other& other);
	void end_view(net::PlayerId talker);
	void begin_watch(net::PlayerId talker, const DialogueView& view, bool followed);
	// The followed player's dialogue watched, when it can be
	void join_followed();
	// This machine's watch over, when it watches `talker` (any talker for none)
	void end_watch(std::string_view why, std::optional<net::PlayerId> talker = std::nullopt);

	// --- The scene ---

	// The talker's per-speaker tracking, to tell a jump and a rest from a walk
	struct SpeakerTrack
	{
		SceneTransform read; // last tick's transform
		SceneTransform sent; // the transform last placed to the watcher
		bool hidden = false; // the hidden state last placed
		bool visible = true; // the root's visibility last placed
		bool moving = false; // it was moving: a rest is the first still tick after
		bool seen = false; // present in this tick's reads
		bool placed_known = false; // its transform has been read at least once
		std::vector<std::byte> line; // its last line animation
	};

	// A player has this machine's dialogue under way as a watcher
	[[nodiscard]] bool scene_watched() const;
	// The talker's whole scene for a new watcher
	[[nodiscard]] SceneState current_scene_state(net::PlayerId watcher) const;
	// The talker: a scene change out, or a state to a new watcher
	void send_scene(const SceneEvent& event);
	void send_scene_state(net::PlayerId watcher);
	// The host's relay of a client talker's scene, as its own
	void emit_scene(std::uint8_t type, net::PlayerId talker, std::span<const std::byte> scene);
	// A watcher takes its talker's scene
	void apply_scene(net::PlayerId talker, const SceneEvent& event);
	void apply_scene_state(net::PlayerId talker, const SceneState& state);
	// The watcher's speaker of this ID, made if new
	[[nodiscard]] SceneStateSpeaker& scene_speaker(NetId id);

	Replicator& m_replicator;
	Context m_context;
	std::optional<DialogueView> m_own;
	std::optional<DialogueView> m_sent; // what the others last got of m_own
	std::map<net::PlayerId, Other> m_others;
	std::uint32_t m_number = 0; // never reset, so a view after a start over is told from the one before
	std::optional<Watch> m_watch;
	std::optional<net::PlayerId> m_followed;
	std::optional<std::uint32_t> m_declined; // the followed player's dialogue this machine left, while under way
	std::map<net::PlayerId, net::PlayerId> m_watches; // the other players' streams 10 that name a talker
	std::vector<Notice> m_notices;
	View m_counts;

	// The talker's scene, kept while its dialogue is under way
	std::optional<SceneShot> m_scene_shot; // last sent, with its cut count
	std::vector<SceneAnimation> m_scene_animations; // last sent active set
	std::map<NetId, SpeakerTrack> m_scene_speakers;
	std::uint8_t m_scene_cuts = 0; // the talker's shot cut counter, wrapping
	std::uint16_t m_scene_voiced = 0; // the line count voiced last
	std::set<net::PlayerId> m_scene_stated; // the watchers that have this dialogue's state
	// The watcher's scene, kept since its state came
	std::optional<WatchedScene> m_scene;
	bool m_scene_stated_here = false; // a state for this watch has arrived
};

} // namespace e33::game
