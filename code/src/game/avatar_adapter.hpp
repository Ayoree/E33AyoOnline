#pragma once

#include "avatars.hpp"
#include "game_adapter.hpp"
#include "montages.hpp"
#include "reflected.hpp"

#include <e33/net/session.hpp>
#include <e33/ue/fname.hpp>
#include <e33/ue/frame.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>
#include <e33/ue/spawn.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The avatars on the real game: reading the local pawn, spawning and driving the other players' companion pawns, and
// their Esquie while they ride, their free aim, the character the local pawn walks as, the companions. Game thread
// only.
namespace e33::game
{

class AvatarAdapter final : public AvatarGame
{
public:
	struct AvatarRow
	{
		net::PlayerId player = 0;
		std::string character;
		std::string state; // loading the class, shown, riding and the mode, dismounting, failed: why
		std::uint64_t montage = 0;
		std::uint8_t movement_mode = 0;
		std::uint8_t custom_mode = 0;
		bool aiming = false; // its ring lit
		friend bool operator==(const AvatarRow&, const AvatarRow&) = default;
	};

	// The calls skipped on another player's Esquie: each acts on this machine's game, not on the actor.
	struct PuppetSkip
	{
		std::wstring_view path;
		std::string_view name;
	};
	static constexpr std::array<PuppetSkip, 6> puppet_skips{
		// GI.CurrentCharacterWorld, the leader's look and audio, companions, camera configs
		PuppetSkip{ L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_Character_World.BP_jRPG_Character_World_C:"
					L"LoadCharacter",
			"LoadCharacter" },
		// the mode events: a rotation limiter on this machine's camera, the GameInstance's ambience, 2D sounds
		PuppetSkip{ L"/Game/Gameplay/WorldMap/BP_WorldMapCharacter.BP_WorldMapCharacter_C:BindAnimationEvents",
			"BindAnimationEvents" },
		// a second 2D wind ambience
		PuppetSkip{ L"/Game/Gameplay/WorldMap/BP_WorldMapCharacter.BP_WorldMapCharacter_C:SpawnAudioComponents",
			"SpawnAudioComponents" },
		// a rotation limiter on this machine's camera, the fly mode widget in this viewport, LoadCharacter again
		PuppetSkip{ L"/Game/Gameplay/WorldMap/BP_WorldMapCharacter.BP_WorldMapCharacter_C:ReceivePossessed",
			"ReceivePossessed" },
		// this machine's own rotation limiter, found by class, removed
		PuppetSkip{ L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_Character_World.BP_jRPG_Character_World_C:"
					L"ReceiveUnpossessed",
			"ReceiveUnpossessed" },
		// the zone detection's mode changes, the limiter in fly mode, the landing mesh, audio, ground VFX
		PuppetSkip{ L"/Game/Gameplay/WorldMap/BP_WorldMapCharacter.BP_WorldMapCharacter_C:ReceiveTick", "ReceiveTick" },
	};

	AvatarAdapter(GameAdapter& game, Montages& montages);
	~AvatarAdapter() override;

	// The local player is in the host's game (the host: in its own); otherwise its presence is absent.
	void set_active(bool active);
	// Every tick: a waiting character change of the local pawn.
	void tick();

	[[nodiscard]] std::optional<Characters> characters() override;
	[[nodiscard]] std::optional<std::string> current_character() override;
	void walk_as(const std::string& character) override;
	[[nodiscard]] motion::PresenceSample presence() override;
	[[nodiscard]] std::optional<motion::MotionSample> motion() override;
	[[nodiscard]] bool teleport(const motion::MotionSample& destination) override;
	[[nodiscard]] std::optional<motion::PoseSample> pose() override;
	[[nodiscard]] std::optional<motion::AimSample> aim() override;
	void show(std::span<const ShownPlayer> players) override;
	void set_watching(bool watching) override;
	void watch_at(const motion::MotionSample& at) override;

	// For the hooks:
	// This adapter's own LoadAndActivateCharacter is running.
	[[nodiscard]] bool applying() const noexcept
	{
		return m_applying;
	}
	[[nodiscard]] bool is_avatar(const ue::UObject* actor) const;
	// The player's walking avatar here; null when it has none.
	[[nodiscard]] ue::UObject* walker(net::PlayerId player) const;
	// The hook of puppet_skips[which]: whether its call is on another player's Esquie, to be skipped; counted.
	[[nodiscard]] bool skips(std::size_t which, const ue::UObject* object);
	// Instead of the companion's look at the local player: 5 m ahead along its owner's view.
	void look_ahead(ue::UObject* avatar);
	// The character's look changed in its data: the avatars that show it take it, as at their spawn; in a
	// session, but for a load's write (`loading`), so do the level's heroes that show it.
	void look_changed(const std::string& character, bool loading);
	// This machine's own world character takes `customization` (an S_CharacterCustomization) when it walks as
	// `character`, as its LoadAndActivateCharacter gives it the look.
	void show_own_look(const std::string& character, std::span<const std::byte> customization);
	// This machine's world character updated its blood, sweat and dirt from its health: the avatars take theirs, as the
	// companion manager updates its own companions.
	void update_alterations();
	// This machine's free aim from its pawn's own feedback calls: kept only when `pawn` is the local pawn, or for a
	// shot the free aim component's owner.
	void ring_activated(ue::UObject* pawn, bool trail);
	void ring_deactivated(ue::UObject* pawn);
	void ring_coloured(ue::UObject* pawn, const motion::Color& colour, double rotation_rate, double glow);
	void shooting(ue::UObject* free_aim);
	// The other players' shots shown here since the mod started, and those not shown (each cause logged once).
	[[nodiscard]] std::uint64_t shots_shown() const noexcept
	{
		return m_shots_shown;
	}
	[[nodiscard]] std::uint64_t shots_missed() const noexcept
	{
		return m_shots_missed;
	}
	// The game's companions of the local pawn: unspawned while off.
	void set_companions(bool on);
	[[nodiscard]] bool companions_on() const noexcept
	{
		return m_companions;
	}
	// The player whose avatar and name tag are hidden: the talker this machine watches while its own pawn is hidden in
	// its dialogue. Applied at once, so the frame of a camera cut shows it.
	void hide(std::optional<net::PlayerId> player);
	// This machine's player watches: its pawn neither attacks, aims nor mounts.
	[[nodiscard]] bool watching() const noexcept
	{
		return m_watching;
	}
	// What `character` (a world character) walks as on the camp's level, its ComputeActiveCharacter's pick; none on
	// any other level; empty in the camp before its pick. Without an argument, the local pawn's.
	[[nodiscard]] std::optional<std::string> camp_lead(ue::UObject* character);
	[[nodiscard]] std::optional<std::string> camp_lead();
	// A world character that walks as a character (not Esquie).
	[[nodiscard]] bool walks(const ue::UObject* character);
	// `character`'s ComputeActiveCharacter picks `name` instead: its LoadCharacter activates that one next.
	void preload(ue::UObject* character, const std::string& name);
	// The character name as an FName.
	[[nodiscard]] std::optional<ue::FName> name(const std::wstring& text);
	// This machine's map as the presence names it, whatever the pawn is doing; nullopt with no pawn.
	[[nodiscard]] std::optional<std::uint64_t> map();

	// The players' names in the session, for their name tags.
	void set_names(std::span<const net::PlayerView> players);
	// The characters the players are seen as here, hidden ones left out: each other player's avatar (its Esquie while
	// it rides) and, with `own`, this machine's pawn.
	[[nodiscard]] std::vector<ue::UObject*> shown_characters(bool own);
	[[nodiscard]] std::vector<AvatarRow> view() const;
	// The calls skipped on puppets since the mod started, in puppet_skips' order.
	[[nodiscard]] const std::array<std::uint64_t, puppet_skips.size()>& skipped() const noexcept
	{
		return m_skipped;
	}

private:
	struct Vec
	{
		double x = 0;
		double y = 0;
		double z = 0;
	};
	// What can stop an avatar animating: the game's gameplay pause turns its ticks off, a companion pauses its own
	// meshes while it is not rendered.
	struct Liveness
	{
		bool ticks = false;
		bool mesh_ticks = false;
		bool anims_paused = false;
		bool skeleton_frozen = false;
		friend bool operator==(const Liveness&, const Liveness&) = default;
	};
	// An actor driven from a player's streams, with its ghost controller and what it was last given.
	struct Body
	{
		ue::Weak actor;
		ue::Weak controller;
		MontagePlayer montage;
		std::optional<std::pair<std::uint8_t, std::uint8_t>> mode;
		std::array<std::uint8_t, 6> als{};
		bool als_set = false;
		std::optional<Liveness> liveness; // as last logged
		ue::Weak hidden; // the actor while this adapter hides it
		// Its name tag: a widget component of the actor holding the game's text widget, and what they were last given
		ue::Weak tag;
		ue::Weak tag_text;
		NameTagState tag_shown;
		bool tag_failed = false;
	};
	// What an avatar's arm ring was last given: its ring and colour fields, on the components of that material
	struct RingShown
	{
		ue::Weak material;
		motion::AimSample aim;
	};
	struct Avatar
	{
		std::string character;
		ue::Rooted request; // the game's class loader, while it loads
		ue::Rooted klass;
		Body walker; // the companion pawn, while the player walks
		std::optional<RingShown> ring;
		ue::Weak rope;
		// The game's own Esquie class as a puppet, while the player rides and then through its dismount
		Body esquie;
		std::optional<motion::RiderMode> rider_mode; // as last written on it
		RiderLook look;
		bool dismounting = false;
		bool riding = false;
		std::string state;
		ShownPlayer shown;
	};
	// The character tables: which characters have a world row and a companion class.
	struct Tables
	{
		std::vector<std::wstring> world_rows;
		std::map<std::wstring, std::wstring> companion_class; // row name to the class path
	};

	// Cached UFunction calls and properties, by the object's class.
	[[nodiscard]] ue::Frame* frame(const ue::UObject* object, std::wstring_view function);
	[[nodiscard]] ue::Frame* static_frame(std::wstring_view klass, std::wstring_view function);
	[[nodiscard]] const ue::reflection::Property* field(const ue::UObject* object, std::wstring_view name);
	template<typename T> [[nodiscard]] std::optional<T> read(const ue::UObject* object, std::wstring_view name);
	template<typename T> bool write(ue::UObject* object, std::wstring_view name, const T& value);
	[[nodiscard]] std::optional<bool> read_bool(const ue::UObject* object, std::wstring_view name);
	bool write_bool(ue::UObject* object, std::wstring_view name, bool value);
	[[nodiscard]] ue::UObject* object_field(const ue::UObject* object, std::wstring_view name);

	[[nodiscard]] ue::UObject* local_pawn();
	[[nodiscard]] std::optional<Vec> location(ue::UObject* actor);
	[[nodiscard]] const Tables* tables();
	[[nodiscard]] std::optional<std::uint64_t> map_of(const ue::UObject* pawn);
	[[nodiscard]] ue::UObject* linked(ue::UObject* mesh, std::wstring_view graph);

	// The avatar of one player: its class, its actor, then driving it; or its Esquie.
	void step(net::PlayerId player, Avatar& avatar);
	// A class by its path, loaded through the game's class loader when it is not loaded yet. Nothing else may hold
	// it, so it and its loader stay rooted while the mod holds them.
	[[nodiscard]] ue::UObject* load_class(
		const std::wstring& path, ue::Rooted& klass, ue::Rooted& request, std::string& state);
	[[nodiscard]] ue::UObject* avatar_class(Avatar& avatar);
	[[nodiscard]] bool spawn(Avatar& avatar, ue::UObject* klass);
	// The ghost controller: ALS takes the aiming rotation from a controller.
	void possess(Body& body, ue::UObject* pawn, const ue::spawn::Placement& placement);
	void no_collision(ue::UObject* component);
	void no_root_motion(ue::UObject* actor);
	// The live hero skins that show `character` but the avatars' (the camp's heroes, a cinematic's, a dialogue's
	// speaker), which the game gives a look only at their begin play, a save's load and this machine's menu close.
	void level_skins(const std::string& character, std::vector<ue::UObject*>& out);
	// The body, the ALS state and the montage, as every driven actor takes them.
	void drive_body(Body& body, const ShownPlayer& shown, ue::UObject* actor);
	void drive(Avatar& avatar, ue::UObject* actor);
	void drive_rope(Avatar& avatar, ue::UObject* actor, const motion::PoseSample& pose);
	// The shown aim: the ring as the shooter's calls left theirs, the shot as its SpawnProjectile and sound.
	void drive_aim(Avatar& avatar, ue::UObject* actor);
	void light_ring(const std::vector<ue::UObject*>& rings, motion::Ring ring);
	void colour_ring(const std::vector<ue::UObject*>& rings, ue::UObject* material, const motion::AimSample& aim);
	void shoot(ue::UObject* actor, const motion::AimSample& aim);
	void shot_missed(std::string_view cause);
	// This machine's aim for `pawn` when it is the local pawn; aim_of: `pawn` is, and a world character but Esquie. A
	// new pawn starts with its ring off.
	[[nodiscard]] motion::AimSample* own_aim(ue::UObject* pawn);
	[[nodiscard]] motion::AimSample* aim_of(ue::UObject* pawn);
	[[nodiscard]] ue::UObject* ring_material(const ue::UObject* actor, std::wstring_view skin);
	// Riding: the Esquie spawned and driven, its mode, splash, wet look and fly input.
	void ride(net::PlayerId player, Avatar& avatar);
	[[nodiscard]] bool spawn_esquie(Avatar& avatar, ue::UObject* klass);
	void drive_esquie(Avatar& avatar, ue::UObject* actor);
	void set_rider_mode(ue::UObject* actor, motion::RiderMode mode);
	// Walking again: the Esquie plays its dismount where it stands, then goes.
	void dismount(Avatar& avatar);
	// Logs a driven actor's liveness when it changes.
	void watch(net::PlayerId player, std::string_view what, Body& body, ue::UObject* actor);
	void set_hidden(Body& body, bool hidden);
	// The body's name tag, made once for its actor, then shown, faded and named as the tick asks; `driven`: the body
	// shows its player now (not an Esquie playing its dismount). By the menu and the pawn's place show() last read.
	void drive_tags(net::PlayerId player, Avatar& avatar);
	void drive_tag(net::PlayerId player, Body& body, bool driven, const motion::Vector& at);
	[[nodiscard]] bool make_tag(Body& body, ue::UObject* actor);
	[[nodiscard]] bool tag_call(ue::Frame* frame, ue::UObject* object);
	// While this player watches, its pawn out of play: put there again once the game shows it or gives it a movement
	// mode (a battle's end, a cinematic's) or spawns another (a load); back in play once it does not watch and the game
	// has handed the pawn back.
	void keep_out_of_play();
	[[nodiscard]] bool out_of_play(ue::UObject* pawn);
	void set_in_play(ue::UObject* pawn, bool in_play);
	[[nodiscard]] bool playing_cinematic();
	void destroy(Body& body);
	void destroy_esquie(Avatar& avatar);
	void destroy(Avatar& avatar);

	GameAdapter& m_game;
	Montages& m_montages;
	bool m_active = false;
	bool m_applying = false;
	bool m_companions = true; // wanted: CanSpawnCompanions follows it
	bool m_companions_applied = true; // what the companion manager was last told
	bool m_watching = false;
	std::optional<net::PlayerId> m_hidden;
	ue::Weak m_out_of_play; // the local pawn this adapter put out of play
	std::optional<std::string> m_pending;
	Reflected m_reflected;
	std::optional<Tables> m_tables;
	std::map<net::PlayerId, Avatar> m_avatars;
	std::map<net::PlayerId, std::string> m_names;
	bool m_menu_open = false; // as show() last read it, for the name tags
	std::optional<Vec> m_here;
	ue::Rooted m_esquie_class;
	ue::Rooted m_esquie_request;
	std::array<std::uint64_t, puppet_skips.size()> m_skipped{};
	std::optional<Vec> m_last_location;
	std::uint8_t m_teleports = 0;
	// This machine's aim, for the local pawn it came from and that pawn's ring material
	motion::AimSample m_aim;
	ue::Weak m_aim_pawn;
	ue::Weak m_aim_ring;
	std::uint64_t m_shots_shown = 0;
	std::uint64_t m_shots_missed = 0;
};

} // namespace e33::game
