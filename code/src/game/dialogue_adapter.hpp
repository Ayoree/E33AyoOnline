#pragma once

#include "dialogue_native.hpp"
#include "dialogue_views.hpp"
#include "reflected.hpp"

#include <e33/ue/hooks.hpp>
#include <e33/ue/memory.hpp>
#include <e33/ue/objects.hpp>

#include <array>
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
#include <tuple>
#include <utility>
#include <vector>

// The dialogue views' game side: the dialogue system's, its overlay's and a question's hooks, which hand the talker's
// lines, choices, pick and steps to the subsystem with each text's key, and the player's press on an NPC another player
// is talking to, which watches that dialogue. A watch shows the talker's camera through a camera actor of the mod's and
// holds this machine's player still until the pause input leaves it, places the dialogue's speakers where the talker's
// machine has them, and shows the talker's lines and choices in this game's own dialogue overlay, never activated, so
// it takes no input. The other players' texts are built here from this game's string tables and localization. Game
// thread only.
namespace e33::game
{

class GameAdapter;

class DialogueAdapter final
{
public:
	using AddHook = std::function<void(std::wstring_view path, ue::Pre pre, ue::Post post)>;
	// A placed actor loaded here by its ID, or a player's avatar by its player ID
	using Resolve = std::function<ue::UObject*(NetId)>;
	// This machine's player id, to mark the talker's own pawn as a speaker/shot owner
	using Local = std::function<net::PlayerId()>;

	DialogueAdapter(GameAdapter& game, Resolve resolve, Local local) noexcept
		: m_game(game), m_resolve(std::move(resolve)), m_local(std::move(local))
	{}
	DialogueAdapter(const DialogueAdapter&) = delete;
	DialogueAdapter& operator=(const DialogueAdapter&) = delete;

	void attach(DialogueViews& views) noexcept
	{
		m_views = &views;
	}
	void add_hooks(const AddHook& add);

	// The talker's scene this tick, fed to DialogueViews::scene_tick while this machine's dialogue is
	// under way: the current shot, the active camera animations and the placed speakers.
	[[nodiscard]] SceneReads read_scene();
	// Every tick, after the views' tick: a watch's camera, lock and interactions taken, let go while this machine plays
	// a cinematic or is `in_battle`, and put back once the watch ends.
	void tick(std::uint64_t now_us, bool in_battle);
	// The talker whose pawn its watched camera says is hidden, as its avatar is to be here.
	[[nodiscard]] std::optional<net::PlayerId> hidden_talker() const noexcept
	{
		return m_hidden_talker;
	}
	// This machine's watch lets go while it plays a cinematic or is in a battle.
	[[nodiscard]] bool suspended() const noexcept
	{
		return m_suspended;
	}
	// The watched dialogue shows in this game's own overlay.
	[[nodiscard]] bool native() const noexcept
	{
		return m_native.shown.has_value();
	}

	// DialogueViews::Context::build: another player's keyed text from this game's data, a line formatted with the
	// talker's gender; kept as this game's text for that talker's view.
	[[nodiscard]] std::expected<std::string, std::string> build(
		net::PlayerId talker, DialogueViews::TextAt at, const DialogueText& text, DialogueView::Gender gender);
	// The session is over: the string tables loaded for it are let go.
	void session_ended();

private:
	struct Vec
	{
		double x = 0;
		double y = 0;
		double z = 0;
	};

	// An FSF_ReferenceCounterHandle: a GUID the counter writes and a debug name the handle owns, freed here once the
	// counter has let it go
	struct Blocker
	{
		static constexpr std::size_t size = 0x20;
		std::array<std::byte, size> bytes{};
		ue::Weak owner; // the input lock component or the interaction system that counts it
		bool taken = false;
	};

	// AddInputLock / RemoveInputLock and SetInteractionsEnabled with the blockers' handles; `on` takes the blocker
	void block_input(bool on);
	// The input context component's SetIgnoreMovementInputLockForUI around the input lock
	void keep_menu_input(bool on);
	void block_interactions(bool on);
	void take_blocker(ue::UObject* owner, std::wstring_view function, std::wstring_view parameter, Blocker& blocker,
		const std::function<void(ue::Frame&)>& set);
	void release_blocker(std::wstring_view function, std::wstring_view parameter, Blocker& blocker,
		const std::function<void(ue::Frame&)>& set);
	// `set` gives the call's other parameters
	bool call_with_blocker(ue::UObject* owner, std::wstring_view function, std::wstring_view parameter,
		Blocker& blocker, const std::function<void(ue::Frame&)>& set);
	static void free_blocker(Blocker& blocker) noexcept;
	// --- The watcher's camera replay ---

	// The scene's shot and camera animations through the game's calls, each tick the watch is active.
	void apply_scene_camera(const WatchedScene& scene);
	// The shot shown: a cine camera actor attached to its copy of the owner, or placed at a world transform, given the
	// lens and made the view target; the talker's own view leaves the watcher its own.
	void apply_shot(const SceneShot& shot);
	// This watch's cine camera actor, made once; null when it cannot be yet.
	[[nodiscard]] ue::UObject* ensure_camera_actor();
	// A cine camera component's lens written as read_lens reads it, or a plain field of view.
	void set_lens(ue::UObject* component, const SceneLens& lens);
	// Attached to its owner with the relative transform, or detached and placed at a world transform.
	void attach_camera(ue::UObject* actor, ue::UObject* owner, const SceneTransform& transform, bool world);
	// The camera actor made player controller 0's view target with no blend.
	void take_view(ue::UObject* actor);
	// Player controller 0's camera modifier (GetCameraAnimationCameraModifierFromPlayerController); null when absent.
	[[nodiscard]] ue::UObject* camera_modifier();
	// A camera animation played through the modifier, its talker handle paired with this machine's; and an end by the
	// talker's handle.
	void start_camera_animation(const SceneAnimation& animation);
	void stop_camera_animation(std::uint32_t talker_handle);
	void stop_camera_animations();
	// The view target back on this machine's pawn, if the camera actor still holds it
	void give_view_back();
	// Everything the watch set put back, the lipsync's source destroyed; the camera actor destroyed when the watch is
	// over
	void let_go(bool destroy);
	[[nodiscard]] bool playing_cinematic();
	// The watched line's voice from the scene: a fresh voice event plays at its speaker through
	// `PlaySoundForCharacter` (the speaker talking for the sound's time, its mouth by the envelope), or a 2D
	// sound for a speaker not loaded here or without the dialogue-audio interface. The scene's first appearance only
	// syncs the line count, so a line under way at the watch's start is not voiced.
	void apply_scene_voice(const WatchedScene& scene, std::uint64_t now_us);
	void play_scene_voice(const SceneVoice& voice, std::uint64_t now_us);
	// The speaker's actor for a voice: a placed ID through the registry, or the talker's avatar for its own pawn.
	[[nodiscard]] ue::UObject* voice_speaker(NetId speaker);
	// The actor implements BPI_DialogueCharacter, so PlaySoundForCharacter would play at its audio component.
	[[nodiscard]] bool has_dialogue_audio(ue::UObject* actor);
	// The sound found by its path, else loaded; null when it is not a SoundBase or cannot be had.
	[[nodiscard]] ue::UObject* load_sound(const std::string& path);
	// The dialogue system's PlaySoundForCharacter(sound, actor).
	void play_for_character(ue::UObject* sound, ue::UObject* actor);
	// A SoundBase played in 2D (the player's voice volume applies), kept to stop at the next voice.
	void play_voice_2d(ue::UObject* sound);
	void stop_voice();
	// The speaker's BP_NPCAnimationComponent SetIsTalking, and the one talking stopped at its sound's end or a change.
	void set_talking(ue::UObject* component, bool on);
	void stop_talking();
	// The lipsync's source here: a BP_Dialogue of the game's base class, whose listener hands each envelope
	// value of a voice to this machine's dialogue system; made once a watch voices a speaker, destroyed at the release.
	// Null while the watched NPC is not loaded here.
	[[nodiscard]] ue::UObject* ensure_envelope_source();
	// The talking speaker's mouth: the dialogue system's EnvelopeValue given to its UpdateEnvelopeVolume each tick, as
	// the system's tick gives it on the talker.
	void pass_envelope();
	// The sound's Duration in microseconds, 0 when it cannot be read.
	[[nodiscard]] std::uint64_t sound_duration_us(ue::UObject* sound);
	// The watcher's speakers from the scene: the take (each new speaker set up and placed on its copy), a
	// speaker's place by hide/jump/rest, and a late speaker taken when its copy loads.
	void apply_scene_speakers(const WatchedScene& scene);
	// A speaker set up and placed for the first time in this take; the NPC also to its dialogue spot with its props.
	void take_speaker(NetId id, const SceneStateSpeaker& speaker, bool is_npc);
	// The talker's own pawn's line replayed on the talker's avatar: its body only on a fresh line.
	void apply_talker_pawn_line(const SceneStateSpeaker& speaker);
	// The talker's avatar made to animate as the talker's own pawn does in its dialogue: the world character's
	// NPC animation component, in dialogue with this machine's copy of the NPC, and the hero face's anim class; once
	// per watch, and anew for another avatar; its interacting NPC follows the NPC's copy each tick.
	void take_talker_avatar(net::PlayerId talker);
	void set_up_talker_avatar(ue::UObject* avatar);
	void set_interacting_npc(ue::UObject* component, ue::UObject* npc);
	// The avatar's NPC animation component: one an earlier watch added, else one added with the world character's own
	// settings, written before its begin play keeps them as its base.
	[[nodiscard]] ue::UObject* ensure_npc_anim_component(ue::UObject* avatar);
	void set_anim_class(ue::UObject* mesh, ue::UObject* klass);
	// Out of dialogue and its face's own anim class back, at the suspension and the end; the component stays, idle.
	void talker_avatar_back();
	// The sound given the voices' source effect chain, which feeds the lipsync envelope, as PlaySoundForCharacter does.
	void with_voice_sync(ue::UObject* sound);
	// A line's animation replayed on the speaker's BP_NPCAnimationComponent, by the calls of the game's PlayAnimation:
	// facial expression, idle, body montage, look-at and head direction. The body montage runs only on a fresh line
	// event (`with_body`): the take applies the last line without its body. `body_alone`: the body montage only (a
	// talker's avatar the component could not be given).
	void apply_line_animation(
		ue::UObject* actor, std::span<const std::byte> params, bool with_body, bool body_alone = false);
	// The body override (a soft AnimSequence) loaded and played as a DefaultSlot dynamic montage, as the game makes it.
	void play_body_montage(ue::UObject* actor, const std::string& path);
	// The dialogue system's PlayAnimation AnimationParameters parameter, to decode a line's bytes here; null when the
	// system is not up yet. Cached for the session (the class is stable).
	[[nodiscard]] const ue::reflection::Property* animation_parameters();
	// Each speaker's dialogue animation reset and put back where it stood, at the suspension and the end.
	void speakers_back();
	// The dialogue camera controller component's StartDialogueSetup / EndDialogueSetup (the speaker's dialogue lights).
	void dialogue_setup(ue::UObject* actor, bool on);
	// The NPC animation component's SetIsInDialogue.
	void set_in_dialogue(ue::UObject* actor, bool on);
	// The dialogue system's StopRunningAnimationsForActor (the montage, talking and in-dialogue state reset).
	void stop_running_animations(ue::UObject* actor);
	// The NPC to its custom dialogue location and its props shown.
	void take_npc(ue::UObject* npc);
	// SetActorsVisibilityForDialogue.
	void npc_props(ue::UObject* npc, bool visible);
	// A speaker's BP_NPCAnimationComponent (the talker's avatar's the one this watch gave it) /
	// BP_DialogueCameraControllerComponent; null when it has none.
	[[nodiscard]] ue::UObject* npc_anim_component(ue::UObject* actor);
	[[nodiscard]] ue::UObject* camera_controller(ue::UObject* actor);
	// The object a soft reference's path resolves to here (Conv_SoftObjectReferenceToObject), null for none.
	[[nodiscard]] ue::UObject* resolve_soft(const std::string& path);
	// The actor's copy stands more than a rest's distance from `target`.
	[[nodiscard]] bool copy_far(ue::UObject* actor, const SceneTransform& target);
	void place(ue::UObject* actor, const Vec& location, const Vec& rotation, bool teleport);
	void set_hidden(ue::UObject* actor, bool hidden);
	// The actor's root component's bVisible (true without one), and SetVisibility on it propagated to its children as
	// the dialogues' scripts call it
	[[nodiscard]] bool root_visible(ue::UObject* actor);
	void set_root_visible(ue::UObject* actor, bool visible);
	// A function's FVector or FRotator return value
	[[nodiscard]] std::optional<Vec> vec_of(ue::UObject* object, std::wstring_view function, std::wstring_view type);

	// --- The talker's scene reads ---

	// The active dialogue camera component as a shot: its owner, the transform relative to the owner (or in the world
	// for a dynamic owner) and its lens.
	[[nodiscard]] SceneShot read_shot(ue::UObject* component);
	[[nodiscard]] SceneLens read_lens(ue::UObject* component);
	// A scene component's transform relative to its owner actor (its RelativeLocation/RelativeRotation).
	[[nodiscard]] SceneTransform component_relative(ue::UObject* component);
	// The entries of player controller 0's camera modifier's ActiveAnimations.
	[[nodiscard]] std::vector<SceneAnimation> read_camera_animations();
	// Each placed speaker of this machine's dialogue, and each placed actor its script hid or showed: its transform,
	// hidden state and root's visibility.
	[[nodiscard]] std::vector<SceneStateSpeaker> read_scene_speakers(ue::UObject* system);
	// The dialogue system's PlayAnimation pre hook: a line's animation parameters sent at their speaker.
	void scene_animation(const ue::Call& call);
	// GetSpeaker(Character) / GetCurrentSpeakerActor, and the speaker's net id (placed, or this machine's player for
	// its own pawn, else none).
	[[nodiscard]] ue::UObject* speaker_actor(ue::UObject* system, ue::UObject* character);
	[[nodiscard]] ue::UObject* current_speaker_actor(ue::UObject* system);
	[[nodiscard]] NetId speaker_id(ue::UObject* actor);

	// The overlay taken from what it shows to `wanted`, through its container's calls
	void show_native(const std::optional<NativeDialogue>& wanted);
	// Before this machine's own dialogue or question uses the overlay
	void hide_native();
	// One step; false when it could not be made
	bool native_step(NativeStep step, const NativeDialogue& wanted);
	bool native_line(const NativeDialogue& wanted);
	bool native_choices(const NativeDialogue& wanted);
	void native_pick(std::int32_t picked);
	// The options the container made, cleared through its DisableChoices
	void clear_options();
	bool set_visibility(ue::UObject* widget, std::uint8_t visibility);
	// The text the overlay is given: the build kept for that place when the views say it shows built, else one made
	// from the string shown here
	[[nodiscard]] std::optional<ue::Text> native_text(
		net::PlayerId talker, DialogueViews::TextAt at, const NativeText& text);
	[[nodiscard]] const ue::Text& empty_text();

	// An FText's display string, through KismetTextLibrary::Conv_TextToString; nullopt when the call fails.
	[[nodiscard]] std::optional<std::string> text_of(const void* text);
	// An FText's display string and its key: a string table entry's, else a localized text's, else none.
	[[nodiscard]] DialogueText keyed_text(const ue::TextHeader* text);
	void read_key(const ue::TextHeader& text, DialogueText& out);
	// Each element of a TArray<FText>.
	[[nodiscard]] std::vector<DialogueText> texts_of(const ue::ArrayHeader& texts);
	// The dialogue system's GetActivePlayerCharacterGender.
	[[nodiscard]] DialogueView::Gender gender_of(ue::UObject* system);

	// Text sources: the entry of a table registered here (loaded first when it is not), a localized text, a
	// line formatted with a gender
	[[nodiscard]] std::expected<ue::Text, std::string> from_table(const DialogueText& text);
	[[nodiscard]] std::expected<ue::Text, std::string> from_localization(const DialogueText& text);
	[[nodiscard]] std::expected<ue::Text, std::string> with_gender(const ue::Text& line, DialogueView::Gender gender);
	[[nodiscard]] std::optional<bool> table_registered(ue::FName table);
	// The table loaded blocking and kept rooted for the session; once per table
	void load_table(const std::string& id);
	// The NPC's placed ID, none for one made at run time or none at all.
	[[nodiscard]] static NetId npc_of(const ue::UObject* npc);

	GameAdapter& m_game;
	Resolve m_resolve;
	Local m_local;
	DialogueViews* m_views = nullptr;
	Reflected m_reflected;
	std::uint64_t m_activations = 0;
	std::vector<std::uint64_t> m_ending; // EndDialogue calls in progress: the activations when each began
	ue::Weak m_npc; // this machine's dialogue's NPC
	ue::Weak m_dialogue; // its BP_Dialogue, whose script's hides the scene takes
	std::vector<ue::Weak> m_scene_actors; // the placed actors that script hid or showed
	// The talker's scene reads: the line count for the voice, and the last active camera component and
	// view target, packed, to tell a cut though the transform holds
	std::uint16_t m_scene_line = 0;
	std::uint64_t m_scene_component = 0;
	std::uint64_t m_scene_target = 0;

	ue::Weak m_camera_actor; // the watch's
	bool m_view_taken = false;
	// The watcher's camera replay: the shot last applied, and the camera animations started (the talker's
	// handle -> this machine's handle bytes, to stop it)
	std::optional<SceneShot> m_shot;
	std::optional<SceneShot> m_shot_missing; // the last shot whose owner was not here, logged once
	std::map<std::uint32_t, std::vector<std::byte>> m_camera_animations;
	bool m_suspended = false; // a watch while this machine plays a cinematic or is in a battle
	Blocker m_input;
	ue::Weak m_menu_input; // the input context component this watch told to keep the menu's mapping
	Blocker m_interactions;
	ue::Weak m_voice; // the audio component of a 2D voice playing
	// The watcher's voice from the scene: the line count voiced last, whether the scene has appeared this
	// watch (its first appearance only syncs the count), and the speaker's component talking until its sound's end
	std::uint16_t m_voice_line = 0;
	bool m_voiced_scene = false;
	ue::Weak m_talking;
	std::uint64_t m_talking_until = 0;
	ue::Weak m_envelope_source;
	// A speaker the watch set up and placed, by its placed ID
	struct Speaker
	{
		ue::Weak actor;
		Vec location; // where it stood before the take, to put back
		Vec rotation;
		bool hidden = false; // its bHidden before the take
		SceneTransform placed{}; // the transform last applied from the scene
		bool watch_hidden = false; // the hidden state last applied
		bool watch_visible = true; // the root's visibility last applied, never put back
		bool is_npc = false; // the dialogue's NPC: a custom dialogue location and props
		std::vector<std::byte> line; // the line animation last applied, to tell a fresh line from the one in progress
	};
	std::map<NetId, Speaker> m_speakers;
	std::vector<std::byte> m_talker_line; // the talker's own pawn's line last applied to its avatar
	// The talker's avatar as take_talker_avatar set it up
	struct TalkerAvatar
	{
		ue::Weak actor;
		ue::Weak component; // the NPC animation component given to it, kept for its life
		bool taken = false; // set up for this watch
		ue::Weak npc; // the NPC copy the component was last given to look at
		ue::Weak face; // its face mesh, while it runs the hero face's anim class
		ue::Weak face_class; // that face's own anim class, to put back
	};
	TalkerAvatar m_talker_avatar;
	std::optional<ue::reflection::Property> m_animation_params; // PlayAnimation's AnimationParameters, resolved once
	std::optional<net::PlayerId> m_hidden_talker;

	// The overlay showing a watched dialogue
	struct Native
	{
		std::optional<NativeDialogue> shown;
		ue::Weak overlay; // the dialogue system's DialogueUI
		ue::Weak container;
		ue::Weak buttons; // the container's prompts, hidden while shown
		std::uint8_t buttons_visibility = 0; // theirs before
		bool options = false; // the container made options for the choices
	};
	Native m_native;

	// The line AddGenderContextToText formatted last, until the overlay's SetDialogueLines takes it: the line before
	// the format, which holds the key, its result, matched by its text data, and the gender
	struct Formatted
	{
		ue::Text before;
		ue::Text result;
		DialogueView::Gender gender = DialogueView::Gender::none;
	};
	std::optional<Formatted> m_formatted;
	std::map<std::string, ue::Rooted> m_tables; // loaded for the session, by id
	std::set<std::string> m_missing_tables; // whose load failed, not tried again in the session
	ue::Text m_empty_text; // the gender argument's value, as the game's own format passes it, and an empty overlay text
	// The other players' current views' texts as this game built them, by talker, part and choice
	std::map<std::tuple<net::PlayerId, DialogueViews::TextAt::Part, std::uint8_t>, ue::Text> m_built;
};

} // namespace e33::game
