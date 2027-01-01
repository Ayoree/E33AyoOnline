#include <e33/game/battle_view.hpp>
#include <e33/game/coop.hpp>
#include <e33/game/replication_view.hpp>

#include "avatar_adapter.hpp"
#include "avatars.hpp"
#include "battle.hpp"
#include "battle_adapter.hpp"
#include "cinematics.hpp"
#include "cinematics_adapter.hpp"
#include "dialogue_adapter.hpp"
#include "dialogue_subtitles.hpp"
#include "dialogue_views.hpp"
#include "flow.hpp"
#include "game_adapter.hpp"
#include "inventory.hpp"
#include "inventory_adapter.hpp"
#include "messages.hpp"
#include "notice_toasts.hpp"
#include "progression.hpp"
#include "progression_adapter.hpp"
#include "registry.hpp"
#include "replicator.hpp"
#include "roster_adapter.hpp"
#include "roster_state.hpp"
#include "save_guard.hpp"
#include "skip_prompt.hpp"
#include "story_flags.hpp"
#include "story_state.hpp"
#include "story_state_adapter.hpp"
#include "transitions.hpp"
#include "transitions_adapter.hpp"
#include "ue_access.hpp"
#include "wait_banner.hpp"
#include "wire.hpp"
#include "world_adapter.hpp"
#include "world_enemies.hpp"
#include "world_enemies_adapter.hpp"
#include "world_hits.hpp"
#include "world_hits_adapter.hpp"
#include "world_state.hpp"
#include "world_state_adapter.hpp"

#include <e33/net/session.hpp>
#include <e33/ue/hooks.hpp>
#include <e33/ue/memory.hpp>
#include <e33/ue/runtime.hpp>
#include <e33/ue/save_games.hpp>

#include <e33/core/log.hpp>
#include <e33/core/perf.hpp>
#include <e33/core/text.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <format>
#include <fstream>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string_view>
#include <system_error>
#include <utility>

namespace e33::game
{

namespace
{

constexpr std::wstring_view map_finished_hook
	= L"/Game/Gameplay/Audio/BP_AudioControlSystem.BP_AudioControlSystem_C:OnChangeMapProcessFinished";
constexpr std::wstring_view load_failed_hook
	= L"/Game/Gameplay/Save/BP_SaveManager.BP_SaveManager_C:OnLoadOperationsFailed";
constexpr std::wstring_view request_load_hook = L"/Game/Gameplay/Save/BP_SaveManager.BP_SaveManager_C:RequestLoadGame";
// Every load's end gives or takes the items of the editions and DLC this machine owns
constexpr std::wstring_view entitlements_hook
	= L"/Game/Gameplay/Entitlement/BP_EntitlementManager.BP_EntitlementManager_C:UpdateEntitlementData";
// The title screen's controller starting: however the game got there (its menus, a game over without a save)
constexpr std::wstring_view title_hook = L"/Game/jRPGTemplate/Blueprints/Basics/"
										 L"BP_jRPG_Controller_MainMenu.BP_jRPG_Controller_MainMenu_C:ReceiveBeginPlay";
constexpr std::wstring_view game_paused_hook = L"/Script/Engine.GameplayStatics:SetGamePaused";
constexpr std::wstring_view write_flag_hook
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_GI_Custom.BP_jRPG_GI_Custom_C:WritePersistentFlag";
constexpr std::wstring_view main_menu_hook
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_GI_Custom.BP_jRPG_GI_Custom_C:GoBackToMainMenu";
constexpr std::wstring_view change_map_hook
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_GI_Custom.BP_jRPG_GI_Custom_C:ChangeMap";
constexpr std::wstring_view world_character
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_Character_World.BP_jRPG_Character_World_C:";
constexpr std::wstring_view world_controller
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_Controller_World.BP_jRPG_Controller_World_C:";
constexpr std::wstring_view npc_dialog = L"/Game/LevelTools/NPCs/BP_jRPG_NPC_Dialog.BP_jRPG_NPC_Dialog_C:";
constexpr std::wstring_view cinematic_system
	= L"/Game/Gameplay/CinematicSystem/BP_CinematicSystem.BP_CinematicSystem_C:";
constexpr std::wstring_view custom_library
	= L"/Game/jRPGTemplate/Blueprints/Basics/FL_jRPG_CustomFunctionLibrary.FL_jRPG_CustomFunctionLibrary_C:";
constexpr std::wstring_view can_spawn_companions_hook
	= L"/Game/Gameplay/CompanionAI/Components/"
	  L"BP_AICompanion_CompanionManager.BP_AICompanion_CompanionManager_"
	  L"C:CanSpawnCompanions";
constexpr std::wstring_view look_at_hook
	= L"/Game/Gameplay/CompanionAI/Actors/BP_Pawn_AICompanion.BP_Pawn_AICompanion_C:UpdateLookAtTransform";
constexpr std::wstring_view can_mount_hook
	= L"/Game/Gameplay/WorldMap/Component/BP_WorldMapControllerComponent.BP_WorldMapControllerComponent_C:CanMount";
constexpr std::wstring_view free_aim_shoot_hook = L"/Game/Gameplay/FreeAim/BP_FreeAim.BP_FreeAim_C:PerformShoot";
constexpr std::wstring_view tutorials_enabled_hook
	= L"/Game/Gameplay/TutorialSystem/BP_TutorialSystemComponent.BP_TutorialSystemComponent_C:AreTutorialsEnabled";

// E_SaveManagerLoadingStatus: what WBP's loading error popup shows as "content required"
constexpr std::uint8_t loading_status_content_missing = 3;

class SessionLink final : public Link, public Outbox
{
public:
	explicit SessionLink(net::Session& session) : m_session(session)
	{}

	bool send(net::PlayerId to, net::Channel channel, std::span<const std::byte> data) override
	{
		return m_session.send(to, channel, data);
	}

	void send(net::PlayerId to, const Message& message) override
	{
		if (!m_session.send(to, net::Channel::reliable, encode(message)))
		{
			core::log::warn("game: a message to player {} could not be sent", to);
		}
	}

	void send_snapshot(net::PlayerId to, std::span<const std::byte> blob) override
	{
		if (m_session.send_blob(to, snapshot_tag, blob) == 0)
		{
			core::log::warn("game: the snapshot to player {} could not be sent", to);
		}
	}

	void leave() override
	{
		m_session.leave();
	}

private:
	net::Session& m_session;
};

CoopView::Role role_of(net::Status status) noexcept
{
	switch (status)
	{
		case net::Status::hosting:
			return CoopView::Role::host;
		case net::Status::connected:
		case net::Status::reconnecting:
			return CoopView::Role::client;
		default:
			return CoopView::Role::none;
	}
}

std::wstring hook_path(std::wstring_view prefix, std::wstring_view function)
{
	return std::wstring(prefix) + std::wstring(function);
}

std::string_view to_string(motion::Presence presence) noexcept
{
	switch (presence)
	{
		case motion::Presence::absent:
			return "absent";
		case motion::Presence::walking:
			return "walking";
		case motion::Presence::riding:
			return "riding";
	}
	return "?";
}

// What made a driven enemy's last sample new, for the dev window
std::string last_change_text(const WorldEnemies::EnemyView& enemy)
{
	if (enemy.samples == 0)
	{
		return {};
	}
	return enemy.last_change == motion::EnemyChange::none ? "first" : std::string(motion::to_string(enemy.last_change));
}

std::uint64_t new_seed()
{
	std::random_device device;
	return (static_cast<std::uint64_t>(device()) << 32) ^ device();
}

std::string unavailable_reason()
{
	if (ue::runtime::state() != ue::runtime::State::ready)
	{
		return "the UE layer is not running";
	}
	if (!ue::memory::is_ready())
	{
		return "the engine's memory functions were not found";
	}
	if (!ue::save_games::is_ready())
	{
		return "the engine's save functions were not found";
	}
	return {};
}

// The tick's parts: a breakdown of the tick's time
struct TickParts
{
	static core::perf::Section& part(std::string_view name)
	{
		return core::perf::section(name, core::perf::Kind::part, core::perf::Thread::game);
	}

	core::perf::Section& session = part("coop.session");
	core::perf::Section& flows = part("coop.flows");
	core::perf::Section& avatars = part("coop.avatars");
	core::perf::Section& enemies = part("coop.enemies");
	core::perf::Section& battle = part("coop.battle");
	core::perf::Section& inventory = part("coop.inventory");
	core::perf::Section& world = part("coop.world");
	core::perf::Section& transitions = part("coop.transitions");
	core::perf::Section& roster = part("coop.roster");
	core::perf::Section& progression = part("coop.progression");
	core::perf::Section& cinematics = part("coop.cinematics");
	core::perf::Section& dialogues = part("coop.dialogues");
	core::perf::Section& replicator = part("coop.replicator");
	core::perf::Section& publishing = part("coop.publishing");
};

} // namespace

struct Coop::Impl
{
	Impl(net::Session& session, std::filesystem::path directory)
		: session(session), mod_directory(std::move(directory)), link(session), replicator(link),
		  host(game, link, replicator,
			  [this](net::PlayerId player)
			  {
				  return avatars.watches(player);
			  }),
		  client(game, link, replicator), registry(
											  [](Registry::Ref ref)
											  {
												  return ue::Weak::unpack(ref).valid();
											  }),
		  world(game, registry), flags(replicator, world,
									 [this]
									 {
										 return in_copy();
									 }),
		  avatar_game(game, montages), avatars(replicator, avatar_game,
										   { .host_time_us =
												   [this]
											   {
												   return this->session.host_time_us();
											   },
											   .follow =
												   [this]
											   {
												   client.request_resync();
											   },
											   .owners_changed =
												   [this]
											   {
												   battle.owners_changed();
											   } }),
		  battle_game(game, avatars, replicator,
			  { .party =
					  [this]
				  {
					  const auto characters = avatar_game.characters();
					  return characters ? characters->party : std::vector<std::string>{};
				  },
				  .placed =
					  [this](NetId id)
				  {
					  return ue::Weak::unpack(registry.resolve(id)).get();
				  },
				  .in_host_game =
					  [this]
				  {
					  return role == CoopView::Role::client && client.in_host_game();
				  },
				  .game_over_texts =
					  [this]
				  {
					  return game_over_texts ? game_over_texts() : GameOverTexts{};
				  },
				  .leave =
					  [this]
				  {
					  this->session.leave();
				  } }),
		  battle(replicator, battle_game,
			  { .host_time_us =
					  [this]
				  {
					  return this->session.host_time_us();
				  },
				  .now_us = &net::steady_now_us,
				  .clients_in_game =
					  [this]
				  {
					  return host_clients_in_game();
				  },
				  .largest_one_way_us =
					  [this]
				  {
					  std::uint64_t largest = 0;
					  if (const auto view = this->session.view())
					  {
						  for (const net::PlayerView& player : view->players)
						  {
							  if (player.link != nullptr && !player.is_local)
							  {
								  largest = std::max<std::uint64_t>(largest, player.link->srtt_us.load() / 2);
							  }
						  }
					  }
					  return largest;
				  },
				  .clients_coming =
					  [this]
				  {
					  std::vector<net::PlayerId> out;
					  for (const HostFlow::Player& player : host.view().players)
					  {
						  if (!in_host_game(player.state))
						  {
							  out.push_back(player.id);
						  }
					  }
					  return out;
				  },
				  .traveling =
					  [this]
				  {
					  return host.traveling();
				  },
				  .owner_of =
					  [this](std::string_view character)
				  {
					  return avatars.owner_of(character);
				  },
				  .ended =
					  [this](std::optional<net::PlayerId> asked_by)
				  {
					  host.check(asked_by);
				  },
				  .story_over =
					  [this](net::PlayerId player)
				  {
					  host.release_check(player);
				  },
				  .out_of_step =
					  [this]
				  {
					  client.request_resync();
				  },
				  .give_game =
					  [this](net::PlayerId player)
				  {
					  host.resync(player);
				  },
				  .game_coming =
					  [this]
				  {
					  client.await_game();
				  },
				  .starting =
					  [this]
				  {
					  host.battle_starting();
				  } }),
		  inventory_game(game), inventory(replicator, inventory_game,
									[this]
									{
										return in_copy();
									}),
		  world_state_game(game), world_state(replicator, world_state_game,
									  [this]
									  {
										  return in_copy();
									  }),
		  transitions_game(game, avatar_game, host), transitions(replicator, transitions_game), story_game(game),
		  story(
			  replicator, story_game,
			  [this]
			  {
				  return battle_writes();
			  },
			  [this]
			  {
				  return in_copy();
			  }),
		  roster_game(game), roster(
								 replicator, roster_game,
								 [this]
								 {
									 return battle_writes();
								 },
								 [this]
								 {
									 return in_copy();
								 },
								 [this]
								 {
									 avatars.characters_changed();
								 }),
		  progression_game(game, avatar_game),
		  progression(replicator, progression_game,
			  { .in_battle =
					  [this]
				  {
					  return battle.active();
				  },
				  .in_copy =
					  [this]
				  {
					  return in_copy();
				  },
				  .in_inventory_writer =
					  [this]
				  {
					  return inventory.in_writer();
				  },
				  .must_wait =
					  [this]
				  {
					  return !inventory_game.ready() || inventory.holds() || roster.holds();
				  },
				  .scope_started =
					  [this]
				  {
					  inventory.scope_started();
				  },
				  .scope_ended =
					  [this]
				  {
					  inventory.scope_ended();
				  },
				  .may_change =
					  [this](net::PlayerId player, std::string_view character)
				  {
					  return may_change(player, avatars.owner_of(character));
				  } }),
		  cinematics_game(game), cinematics(replicator, cinematics_game,
									 { .battle =
											 [this]
										 {
											 return battle.active() ? std::optional(battle.number()) : std::nullopt;
										 },
										 .battle_players =
											 [this]
										 {
											 return battle.players();
										 },
										 .clients_in_game =
											 [this]
										 {
											 return host_clients_in_game();
										 },
										 .watches =
											 [this](net::PlayerId player, bool in_battle)
										 {
											 return in_battle ? !battle.has_hero(player) : avatars.watches(player);
										 } }),
		  dialogue_game(
			  game,
			  [this](NetId id) -> ue::UObject*
			  {
				  // The talker's own pawn, a speaker and a shot's owner, is its avatar here
				  if (id.kind == Kind::player)
				  {
					  return avatar_game.walker(static_cast<net::PlayerId>(id.value));
				  }
				  return ue::Weak::unpack(registry.resolve(id)).get();
			  },
			  [this]
			  {
				  return replicator.local();
			  }),
		  dialogue_views(replicator, { .clients_in_game =
											 [this]
										 {
											 return host_clients_in_game();
										 },
										 .host_time_us =
											 [this]
										 {
											 return this->session.host_time_us();
										 },
										 .loaded =
											 [this](NetId id)
										 {
											 return ue::Weak::unpack(registry.resolve(id)).get() != nullptr;
										 },
										 .build =
											 [this](net::PlayerId talker, DialogueViews::TextAt at,
												 const DialogueText& text, DialogueView::Gender gender)
										 {
											 return dialogue_game.build(talker, at, text, gender);
										 } }),
		  enemies_game(montages), enemies(replicator, enemies_game,
									  { .host_time_us =
											  [this]
										  {
											  return this->session.host_time_us();
										  },
										  .clients_in_game =
											  [this]
										  {
											  return host_clients_in_game();
										  } }),
		  hits_game(
			  [this](NetId id)
			  {
				  return ue::Weak::unpack(registry.resolve(id)).get();
			  },
			  [this]
			  {
				  return game.world_controller();
			  },
			  [this]
			  {
				  return dialogue_views.watching().has_value();
			  }),
		  hits(replicator, hits_game,
			  { .clients_in_game =
					  [this]
				  {
					  return host_clients_in_game();
				  } }),
		  notice_toasts(game), wait_banner(game), dialogue_subtitles(game), skip_prompt(game)
	{
		battle_game.attach(battle);
		inventory_game.attach(inventory);
		world_state_game.attach(world_state);
		story_game.attach(story);
		roster_game.attach(roster);
		progression_game.attach(progression);
		cinematics_game.attach(cinematics);
		cinematics_game.set_shown_fade(
			[this]
			{
				return transitions.holds_shown_fade();
			});
		dialogue_game.attach(dialogue_views);
		enemies_game.attach(enemies);
		hits_game.attach(hits);
		world_state_game.set_breaking(
			[this](ue::UObject* element)
			{
				return hits_game.breaking(element);
			});
		world_state_game.set_characters(
			[this](bool own)
			{
				return avatar_game.shown_characters(own);
			});
		auto initial = std::make_shared<CoopView>();
		initial->unavailable = "waiting for the game";
		published.store(std::move(initial));
		published_replication.store(std::make_shared<ReplicationView>());
		published_battle.store(std::make_shared<BattleView>());
		replicator.add(flags);
		replicator.add(avatars);
		replicator.add(battle);
		replicator.add(inventory);
		replicator.add(world_state);
		replicator.add(transitions);
		replicator.add(story);
		replicator.add(roster);
		replicator.add(progression);
		replicator.add(cinematics);
		replicator.add(dialogue_views);
		replicator.add(enemies);
		replicator.add(hits);
		replicator.add_stream(Avatars::presence_stream, avatars);
		replicator.add_stream(Avatars::motion_stream, avatars);
		replicator.add_stream(Avatars::pose_stream, avatars);
		replicator.add_stream(Avatars::aim_stream, avatars);
		replicator.add_stream(Avatars::stand_in_stream, avatars);
		replicator.add_stream(Battle::aim_stream, battle);
		replicator.add_stream(WorldEnemies::enemy_stream, enemies);
		replicator.add_stream(DialogueViews::watch_stream, dialogue_views);
		session.set_forward(replicator.forwarder());
	}

	net::Session& session;
	std::filesystem::path mod_directory;
	TickParts parts;
	GameAdapter game;
	Montages montages;
	SessionLink link;
	Replicator replicator;
	HostFlow host;
	ClientFlow client;
	Registry registry;
	WorldAdapter world;
	StoryFlags flags;
	AvatarAdapter avatar_game;
	Avatars avatars;
	BattleAdapter battle_game;
	Battle battle;
	InventoryAdapter inventory_game;
	Inventory inventory;
	WorldStateAdapter world_state_game;
	WorldState world_state;
	TransitionsAdapter transitions_game;
	Transitions transitions;
	StoryStateAdapter story_game;
	StoryState story;
	RosterAdapter roster_game;
	RosterState roster;
	ProgressionAdapter progression_game;
	Progression progression;
	CinematicsAdapter cinematics_game;
	Cinematics cinematics;
	DialogueAdapter dialogue_game;
	DialogueViews dialogue_views;
	WorldEnemiesAdapter enemies_game;
	WorldEnemies enemies;
	WorldHitsAdapter hits_game;
	WorldHits hits;
	NoticeToasts notice_toasts;
	WaitBanner wait_banner;
	DialogueSubtitles dialogue_subtitles;
	SkipPrompt skip_prompt;
	std::atomic<std::shared_ptr<const CoopView>> published;
	std::atomic<std::shared_ptr<const ReplicationView>> published_replication;
	std::atomic<bool> replication_wanted{ false }; // a reader off the game thread asked; the next tick builds it
	std::atomic<std::shared_ptr<const BattleView>> published_battle;

	// Game thread only
	bool available = false;
	std::string reason;
	CoopView::Role role = CoopView::Role::none;
	std::vector<ue::Handle> hooks;
	bool map_ready = false;
	std::optional<LoadResult> load_failed;
	bool title_started = false;
	bool resync_after_load = false;
	std::uint64_t blocked_load_us = 0;
	std::shared_ptr<const CoopView> last;
	std::shared_ptr<const ReplicationView> last_replication;
	std::uint32_t dumped_desyncs = 0;
	std::map<Guid, std::string> flag_names;
	bool to_title = false; // the game's own way to the title screen is under way
	bool link_down = false; // a client: the session reconnects
	std::optional<Scene> swapping; // within a scene's UpdateWorldCharacterIfNeeded
	std::uint64_t held_chest_us = 0;
	std::uint64_t travel_started_us = 0;
	net::PlayerId travel_leader = net::host_player;
	std::uint64_t travel_dropped_us = 0;
	TransitionDrop travel_dropped = TransitionDrop::busy;
	std::uint64_t refused_new_game_plus_us = 0;
	std::uint64_t party_removal_refused_us = 0;
	std::uint64_t character_change_refused_us = 0;
	bool character_change_unowned = false;
	std::uint64_t picto_take_refused_us = 0;
	std::uint64_t teleport_failed_us = 0;
	std::optional<net::PlayerId> teleport_requested;
	std::uint64_t cinematic_refused_us = 0;
	net::PlayerId cinematic_refused_origin = net::host_player;
	std::uint64_t npc_busy_us = 0;
	net::PlayerId npc_busy_talker = net::host_player;
	std::uint64_t healed_us = 0;
	net::PlayerId healed_by = net::host_player;
	bool healed_rest = false;
	Level level;
	std::shared_ptr<const BattleView> last_battle;
	std::function<GameOverTexts()> game_over_texts;

	void start();
	void add_hook(std::wstring_view path, ue::Pre pre, ue::Post post, ue::Options options = {});
	void add_avatar_hooks();
	void add_pause_hooks();
	void add_tutorial_hooks();
	void tick();
	void tick_avatars(const std::shared_ptr<const net::SessionView>& session_view);
	[[nodiscard]] bool can_teleport();
	[[nodiscard]] bool client_in_game() const;
	[[nodiscard]] bool client_follows_host() const;
	// This machine's menus may not change the character: another player controls it.
	[[nodiscard]] bool menu_refuses(const std::string& character) const;
	// This machine plays another machine's cinematic: the write subsystems leave its writes out.
	[[nodiscard]] bool in_copy() const;
	// What the game writes now is a shared battle's, which every machine in it makes itself: this machine is in one,
	// and not in its own dialogue but at that dialogue's battle step.
	[[nodiscard]] bool battle_writes() const;
	// The host: the clients in its game, their hashes matching or not.
	[[nodiscard]] std::vector<net::PlayerId> host_clients_in_game() const;
	void publish_battle();
	void poll_session(std::uint64_t now_us);
	void role_changed(CoopView::Role now_role, net::PlayerId local);
	void link_lost();
	void link_back(net::PlayerId local);
	void back_up_saves();
	void publish();
	void publish_replication();
	void title_reached();
	void save_last_snapshot();
	void dump_desync();
	bool write_debug_file(const std::wstring& name, std::span<const std::byte> bytes);
};

void Coop::Impl::add_hook(std::wstring_view path, ue::Pre pre, ue::Post post, ue::Options options)
{
	auto handle = ue::hooks::add(path, std::move(pre), std::move(post), options);
	if (handle)
	{
		hooks.push_back(std::move(*handle));
	}
	else
	{
		core::log::warn("game: hook {}: {}", core::text::to_utf8(path), handle.error());
	}
}

void Coop::Impl::start()
{
	reason = unavailable_reason();
	available = reason.empty();
	if (!available)
	{
		core::log::warn("game: game sync unavailable: {}", reason);
	}
	else
	{
		GameAdapter::install_filter();
		add_hook(map_finished_hook, {},
			[this](ue::Call&)
			{
				map_ready = true;
			});
		add_hook(load_failed_hook,
			[this](ue::Call& call)
			{
				const std::uint8_t* status = call.param<std::uint8_t>(L"Status");
				load_failed = status != nullptr && *status == loading_status_content_missing
								  ? LoadResult::content_missing
								  : LoadResult::failed;
			},
			{});
		add_hook(request_load_hook,
			[this](ue::Call& call)
			{
				const auto* request = static_cast<const ue::ArrayHeader*>(call.param_address(L"LoadGameRequest"));
				const bool from_slot = request != nullptr && request->num > 1; // SlotName, the struct's first field
				if (!from_slot)
				{
					return;
				}
				if (client.in_host_game())
				{
					call.skip();
					blocked_load_us = net::steady_now_us();
					core::log::info("game: a load of this game's own save was refused while in the host's game");
				}
				else if (role == CoopView::Role::host)
				{
					resync_after_load = true;
				}
			},
			{});
		// The host's game keeps the host's editions and their items: this machine's own would make its inventory
		// differ from the host's at every load
		add_hook(entitlements_hook,
			[this](ue::Call& call)
			{
				if (client.in_host_game())
				{
					call.skip();
					core::log::info("game: the host's game keeps the host's editions and DLC items, not this game's");
				}
			},
			{});
		add_hook(title_hook, {},
			[this](ue::Call&)
			{
				title_started = true;
			});
		add_hook(game_paused_hook, {},
			[this](ue::Call&)
			{
				if (!game.pausing_itself())
				{
					game.game_paused_or_resumed();
				}
			});
		add_hook(write_flag_hook, {},
			[this](ue::Call& call)
			{
				// A save's flags load through the same function with the dispatch off
				if (!world.dispatching().value_or(false))
				{
					return;
				}
				ue::UObject* const* id = call.param<ue::UObject*>(L"NamedID");
				const bool* value = call.param<bool>(L"Value");
				const auto guid = id != nullptr ? WorldAdapter::guid_of(*id) : std::nullopt;
				if (guid && value != nullptr)
				{
					flags.written(*guid, *value);
				}
			});
		add_avatar_hooks();
		add_pause_hooks();
		add_tutorial_hooks();
		battle_game.add_hooks(
			[this](std::wstring_view path, ue::Pre pre, ue::Post post)
			{
				add_hook(path, std::move(pre), std::move(post));
			},
			[this](std::wstring_view path, std::vector<std::wstring> suffixes, std::vector<std::wstring> prefixes,
				ue::Pre pre, ue::Post post)
			{
				add_hook(path, std::move(pre), std::move(post),
					{ .whole_class = true,
						.name_suffixes = std::move(suffixes),
						.name_prefixes = std::move(prefixes) });
			});
		inventory_game.add_hooks(
			[this](std::wstring_view path, ue::Pre pre, ue::Post post)
			{
				add_hook(path, std::move(pre), std::move(post));
			});
		world_state_game.add_hooks(
			[this](std::wstring_view path, ue::Pre pre, ue::Post post)
			{
				add_hook(path, std::move(pre), std::move(post));
			},
			[this]
			{
				held_chest_us = net::steady_now_us();
			});
		story_game.add_hooks(
			[this](std::wstring_view path, ue::Pre pre, ue::Post post)
			{
				add_hook(path, std::move(pre), std::move(post));
			});
		roster_game.add_hooks(
			[this](std::wstring_view path, ue::Pre pre, ue::Post post)
			{
				add_hook(path, std::move(pre), std::move(post));
			});
		add_hook(RosterAdapter::team_toggle_hook,
			[this](ue::Call& call)
			{
				if (!client_follows_host())
				{
					return;
				}
				if (const auto character = roster_game.toggle_takes_out(call))
				{
					call.skip();
					party_removal_refused_us = net::steady_now_us();
					core::log::info(
						"game: the team page's removal of {} was refused on this client: only the host takes "
						"a character out of the party",
						*character);
				}
			},
			{});
		progression_game.add_hooks(
			[this](std::wstring_view path, ue::Pre pre, ue::Post post)
			{
				add_hook(path, std::move(pre), std::move(post));
			});
		const auto add_progression_hook = [this](std::wstring_view path, ue::Pre pre, ue::Post post)
		{
			add_hook(path, std::move(pre), std::move(post));
		};
		const auto refuse_change = [this](const std::string& character)
		{
			if (!menu_refuses(character))
			{
				return false;
			}
			character_change_refused_us = net::steady_now_us();
			character_change_unowned = !avatars.owner_of(character);
			core::log::info("game: a menu's change of {} was refused here: this player does not control it", character);
			return true;
		};
		progression_game.add_press_hooks(add_progression_hook, refuse_change,
			[this](const std::string& wearer)
			{
				if (!menu_refuses(wearer))
				{
					return false;
				}
				picto_take_refused_us = net::steady_now_us();
				core::log::info(
					"game: taking a picto {} wears was refused here: this player does not control it", wearer);
				return true;
			});
		progression_game.add_view_hooks(
			add_progression_hook,
			[this](const std::string& character)
			{
				return menu_refuses(character);
			},
			refuse_change);
		progression_game.add_level_hooks(add_progression_hook,
			[this]
			{
				return role != CoopView::Role::none;
			});
		cinematics_game.add_hooks(
			[this](std::wstring_view path, ue::Pre pre, ue::Post post)
			{
				add_hook(path, std::move(pre), std::move(post));
			});
		dialogue_game.add_hooks(
			[this](std::wstring_view path, ue::Pre pre, ue::Post post)
			{
				add_hook(path, std::move(pre), std::move(post));
			});
		enemies_game.add_hooks(
			[this](std::wstring_view path, ue::Pre pre, ue::Post post)
			{
				add_hook(path, std::move(pre), std::move(post));
			});
		hits_game.add_hooks(
			[this](std::wstring_view path, ue::Pre pre, ue::Post post)
			{
				add_hook(path, std::move(pre), std::move(post));
			});
		world.set_placed_listener({ .shown =
										[this](std::uint64_t level, const std::vector<Registry::Actor>& actors)
									{
										enemies_game.level_shown(level, actors);
									},
			.hidden =
				[this](std::uint64_t level)
			{
				enemies_game.level_hidden(level);
			},
			.world_changed =
				[this]
			{
				enemies_game.world_changed();
			} });
		world.start();
		core::log::info("game: ready");
	}
	ue::runtime::add_tick(
		[this]
		{
			tick();
		});
}

bool Coop::Impl::client_in_game() const
{
	return role == CoopView::Role::client && client.view().state == ClientState::in_game;
}

bool Coop::Impl::client_follows_host() const
{
	return role == CoopView::Role::client && client.follows_host();
}

bool Coop::Impl::menu_refuses(const std::string& character) const
{
	return (role == CoopView::Role::host || client_follows_host())
		   && !may_change(replicator.local(), avatars.owner_of(character));
}

bool Coop::Impl::in_copy() const
{
	return cinematics.in_copy();
}

bool Coop::Impl::battle_writes() const
{
	return battle.active() && !dialogue_views.talking_outside_battle();
}

std::vector<net::PlayerId> Coop::Impl::host_clients_in_game() const
{
	std::vector<net::PlayerId> out;
	for (const HostFlow::Player& player : host.view().players)
	{
		if (in_host_game(player.state))
		{
			out.push_back(player.id);
		}
	}
	return out;
}

// The game's gameplay pause, reference counted by the world controller: its first request turns the ticks of every ALS
// character off, the avatars' too, and its last release turns them back on. Logged only.
void Coop::Impl::add_pause_hooks()
{
	add_hook(hook_path(world_controller, L"SetGameplayPaused"),
		[](ue::Call& call)
		{
			const ue::reflection::Property parameters
				= ue::reflection::find_property(reinterpret_cast<const ue::UStruct*>(call.function()), L"Parameters");
			const ue::reflection::Property want
				= ue::reflection::find_property_prefix(ue::reflection::struct_of(parameters), L"WantToPause");
			const auto* at = static_cast<const std::byte*>(call.param_address(L"Parameters"));
			const auto* reason = static_cast<const ue::ArrayHeader*>(call.param_address(L"DebugName"));
			const char* asks = "to pause or resume";
			if (want && at != nullptr)
			{
				asks
					= (std::to_integer<std::uint8_t>(at[want.offset]) & want.bool_mask) != 0 ? "to pause" : "to resume";
			}
			core::log::debug("game: the game asks {} gameplay: {}", asks,
				reason != nullptr ? core::text::to_utf8(ue::read_string(*reason)) : "no reason given");
		},
		{});
	add_hook(hook_path(world_controller, L"PauseGameplay"), {},
		[](ue::Call&)
		{
			core::log::debug("game: the game paused gameplay");
		});
	add_hook(hook_path(world_controller, L"UnpauseGameplay"), {},
		[](ue::Call&)
		{
			core::log::debug("game: the game resumed gameplay");
		});
}

// The game's tutorials are off on every machine while it is in a session: their cards pause one machine's game alone
void Coop::Impl::add_tutorial_hooks()
{
	add_hook(tutorials_enabled_hook, {},
		[this](ue::Call& call)
		{
			if (bool* enabled = call.result<bool>(); enabled != nullptr && role != CoopView::Role::none)
			{
				*enabled = false;
			}
		});
}

void Coop::Impl::add_avatar_hooks()
{
	// The switch key: the character comes from the host, among the free ones; none while watching a dialogue but one a
	// watcher follows its player into, which it moves on from
	add_hook(hook_path(world_character, L"CharacterSwitch"),
		[this](ue::Call& call)
		{
			if (role == CoopView::Role::none)
			{
				return;
			}
			call.skip();
			if ((!dialogue_views.watching() || dialogue_views.watch_followed())
				&& access::call_bool(call.object(), L"CanSwitchCharacter", L"CharacterSwitchFromButtonPress")
					.value_or(false))
			{
				avatars.switch_pressed();
			}
		},
		{});
	// A scene's swap of the walker goes through on every machine, as a stand-in until the scene ends
	for (const auto& [prefix, scene] :
		{ std::pair{ npc_dialog, Scene::dialogue }, std::pair{ cinematic_system, Scene::cinematic } })
	{
		add_hook(
			hook_path(prefix, L"UpdateWorldCharacterIfNeeded"),
			[this, scene](ue::Call&)
			{
				swapping = scene;
			},
			[this](ue::Call&)
			{
				swapping.reset();
			});
	}
	add_hook(hook_path(npc_dialog, L"PrepareInteractingCharacterAfterDialogue"), {},
		[this](ue::Call&)
		{
			avatars.scene_ended(Scene::dialogue);
		});
	// Behind the end's fade, before the exit point
	add_hook(hook_path(cinematic_system, L"ExecutePostCinematicTransition"),
		[this](ue::Call&)
		{
			avatars.scene_ended(Scene::cinematic);
		},
		{});
	// The game's own pick of the walker in the camp, before its activation: every player stands in as it there; the
	// first pick elsewhere activates its own at once
	add_hook(hook_path(world_character, L"ComputeActiveCharacter"), {},
		[this](ue::Call& call)
		{
			if (!avatar_game.walks(call.object()))
			{
				return;
			}
			if (const auto lead = avatar_game.camp_lead(call.object()))
			{
				avatars.camp(*lead);
			}
			else if (const auto own = avatars.camp_left())
			{
				avatar_game.preload(call.object(), *own);
			}
		});
	add_hook(
		hook_path(world_character, L"LoadAndActivateCharacter"),
		[this](ue::Call& call)
		{
			ue::FName* name = call.param<ue::FName>(L"CharacterName");
			if (swapping)
			{
				if (name != nullptr)
				{
					avatars.scene_swapped(*swapping, core::text::to_utf8(ue::names::to_string(*name)));
				}
				return;
			}
			// A client's pawn walks as its own character (a scene's stand-in while one stands), whatever its game
			// activates: after a snapshot the GameInstance's leader is the host's. The mod's own walk too: one queued
			// before a scene's swap lands within it
			if (role != CoopView::Role::client || !client.in_host_game())
			{
				return;
			}
			const auto walker = avatars.walker();
			const auto wanted = walker ? avatar_game.name(core::text::to_wide(*walker)) : std::nullopt;
			if (name != nullptr && wanted && !(*name == *wanted))
			{
				*name = *wanted;
			}
		},
		[this](ue::Call& call)
		{
			if (role != CoopView::Role::host || avatar_game.applying())
			{
				return;
			}
			if (const ue::FName* name = call.param<ue::FName>(L"CharacterName"))
			{
				avatars.host_activated(core::text::to_utf8(ue::names::to_string(*name)));
			}
		});
	add_hook(can_spawn_companions_hook, {},
		[this](ue::Call& call)
		{
			if (bool* can = call.param<bool>(L"CanSpawn"); can != nullptr && !avatar_game.companions_on())
			{
				*can = false;
			}
		});
	// A watcher's pawn out of play, or a player watching a dialogue, neither attacks, aims nor mounts: the game's own
	// checks say no
	for (const std::wstring_view function : { L"CanPerformExplorationAttack", L"CanEnterFreeAimCheck" })
	{
		add_hook(hook_path(world_character, function), {},
			[this](ue::Call& call)
			{
				if (bool* can = call.result<bool>();
					can != nullptr && (avatar_game.watching() || dialogue_views.watching()))
				{
					*can = false;
				}
			});
	}
	add_hook(can_mount_hook, {},
		[this](ue::Call& call)
		{
			if (bool* can = call.param<bool>(L"Result");
				can != nullptr && (avatar_game.watching() || dialogue_views.watching()))
			{
				*can = false;
			}
		});
	// Bound to every HP write here and called at a battle's end
	add_hook(hook_path(world_character, L"UpdateCharacterVisualAlterations"), {},
		[this](ue::Call&)
		{
			avatar_game.update_alterations();
		});
	add_hook(look_at_hook,
		[this](ue::Call& call)
		{
			if (avatar_game.is_avatar(call.object()))
			{
				call.skip();
				avatar_game.look_ahead(call.object());
			}
		},
		{});
	for (std::size_t which = 0; which < AvatarAdapter::puppet_skips.size(); ++which)
	{
		add_hook(AvatarAdapter::puppet_skips[which].path,
			[this, which](ue::Call& call)
			{
				if (avatar_game.skips(which, call.object()))
				{
					call.skip();
				}
			},
			{});
	}
	// This player's free aim, from its pawn's own feedback calls, for its avatar on the other machines
	add_hook(hook_path(world_character, L"FXArmRingActivate"),
		[this](ue::Call& call)
		{
			if (const bool* trail = call.param<bool>(L"AddTrail"))
			{
				avatar_game.ring_activated(call.object(), *trail);
			}
		},
		{});
	add_hook(hook_path(world_character, L"FXArmRingDeactivate"),
		[this](ue::Call& call)
		{
			avatar_game.ring_deactivated(call.object());
		},
		{});
	add_hook(hook_path(world_character, L"FXArmRingChangeColor"),
		[this](ue::Call& call)
		{
			const void* colour = call.param_address(L"CurrentColor");
			const double* rate = call.param<double>(L"RotationRate");
			const double* glow = call.param<double>(L"Glow");
			if (colour != nullptr && rate != nullptr && glow != nullptr)
			{
				motion::Color linear;
				std::memcpy(&linear, colour, sizeof(linear));
				avatar_game.ring_coloured(call.object(), linear, *rate, *glow);
			}
		},
		{});
	add_hook(free_aim_shoot_hook,
		[this](ue::Call& call)
		{
			avatar_game.shooting(call.object());
		},
		{});
	// Only the host changes area; a client follows it
	add_hook(main_menu_hook,
		[this](ue::Call&)
		{
			to_title = true;
		},
		{});
	// The host's clients get the game as it is at its map change, with the destination, and load it while the host
	// loads. Not a tick later: the game's pending autosave would run in between
	add_hook(change_map_hook,
		[this](ue::Call&)
		{
			if (role != CoopView::Role::host || to_title)
			{
				return;
			}
			host.map_changing();
			// A client's return points and who led go before the travel's snapshot, which carries them
			const bool travellers = host.has_travellers();
			transitions.map_changing(travellers);
			if (!travellers)
			{
				return;
			}
			if (const auto to = game.destination())
			{
				host.travel(*to, net::steady_now_us());
			}
		},
		{});
	// A client's own map change goes to the host, which carries it out for everyone
	for (const auto& [function, kind] : { std::pair{ L"ChangeMapByName", MapCall::by_name },
			 std::pair{ L"ChangeMapByAssetName", MapCall::by_asset_name } })
	{
		add_hook(hook_path(custom_library, function),
			[this, kind](ue::Call& call)
			{
				if (!client_follows_host() || to_title)
				{
					return;
				}
				call.skip();
				if (!client_in_game())
				{
					// A snapshot or the host's verdict on one awaited: the host would drop a request
					core::log::info("game: a map change of this client was skipped: it is not in the host's game yet");
					transitions.skipped();
					return;
				}
				if (const auto asked = TransitionsAdapter::asked(call, kind))
				{
					transitions.requested(kind, asked->level, asked->tag);
				}
				else
				{
					transitions.skipped();
				}
			},
			{});
	}
	// A sleep at the campfire is shown on every other machine before its travel
	add_hook(TransitionsAdapter::sleep_sound_hook,
		[this](ue::Call& call)
		{
			if ((role == CoopView::Role::host || (client_follows_host() && client_in_game()))
				&& TransitionsAdapter::is_sleep(call))
			{
				transitions.slept();
			}
		},
		{});
	add_hook(TransitionsAdapter::new_game_plus_hook,
		[this](ue::Call& call)
		{
			if (client_follows_host())
			{
				call.skip();
				refused_new_game_plus_us = net::steady_now_us();
				core::log::info("game: New Game Plus was refused on this client: only the host starts it");
			}
		},
		{});
}

void Coop::Impl::title_reached()
{
	to_title = false;
	if (client.in_host_game())
	{
		client.quit_to_title();
	}
	else if (role == CoopView::Role::host)
	{
		core::log::info("game: the host is at the title screen; closing the session");
		session.leave();
	}
}

void Coop::Impl::back_up_saves()
{
	const std::filesystem::path folder = ue::save_games::folder();
	const auto started = std::chrono::steady_clock::now();
	const auto backup = save_guard::back_up(folder, mod_directory / L"SaveBackups", std::chrono::system_clock::now());
	if (!backup)
	{
		core::log::warn("game: no backup of this game's saves: {}", backup.error());
		return;
	}
	const auto elapsed
		= std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
	core::log::info("game: saves backed up to {} in {} ms", core::text::to_utf8(backup->wstring()), elapsed.count());
}

void Coop::Impl::role_changed(CoopView::Role now_role, net::PlayerId local)
{
	if (role == CoopView::Role::host)
	{
		host.stop();
	}
	if (role == CoopView::Role::client)
	{
		client.session_ended();
	}
	replicator.stop();
	const bool was_in_session = role != CoopView::Role::none;
	if (was_in_session)
	{
		dialogue_game.session_ended();
	}
	role = now_role;
	link_down = false;
	teleport_requested.reset();
	teleport_failed_us = 0;
	if ((role != CoopView::Role::none) != was_in_session)
	{
		game.tutorials_changed();
	}
	if (role == CoopView::Role::host)
	{
		back_up_saves();
		// A level raised before the session left a Lumina unworn that every client's load of this game wears
		progression_game.wear_unlocked();
		replicator.start_host(new_seed());
		avatars.hosting();
	}
	if (role == CoopView::Role::client)
	{
		replicator.start_client(local);
		client.start();
	}
}

// The client's link timed out and the session reconnects: the replication stops, its subsystems reset (the others'
// avatars go, a battle is left), and the game stays in the host's world.
void Coop::Impl::link_lost()
{
	teleport_requested.reset();
	core::log::info("game: the link to the host is lost; this game stays in the host's world until it is back");
	transitions.link_lost();
	replicator.stop();
	client.link_lost();
}

void Coop::Impl::link_back(net::PlayerId local)
{
	replicator.start_client(local);
	client.link_back();
}

void Coop::Impl::poll_session(std::uint64_t now_us)
{
	session.poll(
		[&](const net::Event& event)
		{
			if (!available)
			{
				return;
			}
			if (const auto* message = std::get_if<net::MessageEvent>(&event))
			{
				if (wire::is_replication(message->data))
				{
					replicator.message(message->from, message->data);
					return;
				}
				const auto decoded = decode(message->data);
				if (!decoded)
				{
					core::log::warn("game: a malformed message from player {} was dropped", message->from);
				}
				else if (role == CoopView::Role::host)
				{
					host.message(message->from, *decoded);
				}
				else if (message->from == net::host_player)
				{
					client.message(*decoded);
				}
			}
			else if (const auto* blob = std::get_if<net::BlobEvent>(&event))
			{
				if (blob->tag == snapshot_tag && role == CoopView::Role::client && blob->from == net::host_player)
				{
					client.snapshot(blob->data, now_us);
				}
			}
			else if (const auto* joined = std::get_if<net::PlayerJoined>(&event))
			{
				if (role == CoopView::Role::host)
				{
					host.player_joined(joined->id);
					avatars.player_joined(joined->id, joined->rejoined);
				}
			}
			else if (const auto* left = std::get_if<net::PlayerLeft>(&event))
			{
				if (role == CoopView::Role::host)
				{
					// A timed-out player's place is kept: its party members wait for its return
					if (left->reason == net::EndReason::timeout)
					{
						avatars.player_away(left->id);
					}
					host.player_left(left->id);
					replicator.player_left(left->id);
				}
				// Only the host's replicator tells its subsystems: a client's avatars forget the player's streams here,
				// its dialogue views the player's last view
				else if (role == CoopView::Role::client && left->id != net::host_player)
				{
					avatars.player_left(left->id);
					dialogue_views.player_left(left->id);
				}
			}
		});
}

void Coop::Impl::tick()
{
	const std::uint64_t now_us = net::steady_now_us();
	if (!available)
	{
		// Nothing consumes them, but the queue must not grow
		session.poll([](const net::Event&) {});
		publish();
		if (replication_wanted.exchange(false, std::memory_order_relaxed))
		{
			publish_replication();
		}
		return;
	}

	const auto session_view = session.view();
	{
		const core::perf::Span span(parts.session);
		const CoopView::Role now_role = session_view ? role_of(session_view->status) : CoopView::Role::none;
		const net::PlayerId local = session_view ? session_view->local_id : net::host_player;
		if (now_role != role)
		{
			role_changed(now_role, local);
		}
		if (const bool down = session_view && session_view->status == net::Status::reconnecting;
			role == CoopView::Role::client && down != link_down)
		{
			link_down = down;
			down ? link_lost() : link_back(local);
		}
		poll_session(now_us);
	}

	core::perf::Span flows_span(parts.flows);
	if (std::exchange(title_started, false))
	{
		level = {};
		title_reached();
	}
	if (const auto result = std::exchange(load_failed, std::nullopt))
	{
		client.load_failed(*result);
	}
	if (std::exchange(map_ready, false))
	{
		level = game.level(game.player_controller()).value_or(Level{});
		battle_game.world_changed();
		cinematics.world_changed();
		dialogue_views.world_changed();
		world.map_ready();
		world_state_game.map_changed();
		client.map_ready();
		avatars.arrived(avatar_game.camp_lead());
		if (role == CoopView::Role::host && host.traveling())
		{
			// A load of another save went through the same map change: the travel snapshot carried it
			resync_after_load = false;
			host.arrived();
		}
		else if (role == CoopView::Role::host && std::exchange(resync_after_load, false))
		{
			core::log::info("game: the host loaded another save; every player gets it");
			host.resync_all();
		}
		else if (role == CoopView::Role::host)
		{
			// A map change the travel did not see (a level that opens another with OpenLevel): the clients follow
			avatars.map_changed();
		}
	}

	if (role == CoopView::Role::host)
	{
		host.tick(now_us);
	}
	client.tick(now_us);
	if (const std::uint32_t desyncs = client.view().desyncs; desyncs != dumped_desyncs)
	{
		dumped_desyncs = desyncs;
		dump_desync();
	}
	flows_span.stop();
	montages.set_time_scale(game.game_paused() ? 0.0f : game.time_dilation());
	{
		const core::perf::Span span(parts.avatars);
		tick_avatars(session_view);
	}
	{
		// Before the replicator's tick, as the avatars: a driver's sample read and a puppet placed this frame
		const core::perf::Span span(parts.enemies);
		enemies.set_in_game(role == CoopView::Role::host || client_in_game());
		enemies_game.tick();
		enemies.update();
		hits.set_in_game(role == CoopView::Role::host || client_in_game());
	}
	{
		const core::perf::Span span(parts.battle);
		battle.update();
		battle_game.game_over().tick();
	}
	{
		const core::perf::Span span(parts.inventory);
		inventory.tick();
	}
	{
		const core::perf::Span span(parts.world);
		world_state.tick();
	}
	{
		const core::perf::Span span(parts.transitions);
		transitions.tick();
	}
	{
		const core::perf::Span span(parts.roster);
		roster.tick();
	}
	{
		// After the inventory's and the roster's: a call waiting behind their changes applies in the same tick they do
		const core::perf::Span span(parts.progression);
		progression.tick();
	}
	{
		const core::perf::Span span(parts.cinematics);
		cinematics.tick();
	}
	{
		const core::perf::Span span(parts.dialogues);
		dialogue_views.follow(client_in_game() ? avatars.followed(replicator.local()) : std::nullopt);
		// The talker keeps its scene while its dialogue is under way, sent only while watched
		if (dialogue_views.talking(replicator.local()))
		{
			dialogue_views.scene_tick(dialogue_game.read_scene());
		}
		dialogue_views.tick();
		dialogue_game.tick(now_us, battle.active());
		avatar_game.hide(dialogue_game.hidden_talker());
	}
	for (const Cinematics::Notice& notice : cinematics.take_notices())
	{
		cinematic_refused_us = now_us;
		cinematic_refused_origin = notice.player;
	}
	for (const DialogueViews::Notice& notice : dialogue_views.take_notices())
	{
		npc_busy_us = now_us;
		npc_busy_talker = notice.player;
	}
	for (const WorldState::Notice& notice : world_state.take_notices())
	{
		healed_us = now_us;
		healed_by = notice.player;
		healed_rest = notice.kind == WorldState::Notice::Kind::rest;
	}
	for (const Transitions::Notice& notice : transitions.take_notices())
	{
		if (notice.kind == Transitions::Notice::Kind::started)
		{
			travel_started_us = now_us;
			travel_leader = notice.player;
		}
		else
		{
			travel_dropped_us = now_us;
			travel_dropped = notice.reason;
		}
	}
	{
		const core::perf::Span span(parts.replicator);
		replicator.tick(session.host_time_us(), now_us);
	}
	{
		// After the replicator's: the others' gold changes it applied are shown in the same frame
		const core::perf::Span span(parts.inventory);
		inventory_game.tick(now_us, battle.active());
	}
	notice_toasts.tick();
	wait_banner.tick(battle.active());
	dialogue_subtitles.tick();
	skip_prompt.tick();
	if (replicator.take_resync_request())
	{
		client.request_resync();
	}
	if (inventory.take_resync_request())
	{
		client.request_resync();
	}
	if (progression.take_resync_request())
	{
		client.request_resync();
	}
	const core::perf::Span span(parts.publishing);
	publish();
	if (replication_wanted.exchange(false, std::memory_order_relaxed))
	{
		publish_replication();
	}
	publish_battle();
}

// Before the replicator's tick: its streams are read from the local pawn, and the avatars placed, before the world
// ticks this frame.
void Coop::Impl::tick_avatars(const std::shared_ptr<const net::SessionView>& session_view)
{
	const bool hosting = role == CoopView::Role::host;
	const bool in_game = hosting || client_in_game();
	avatar_game.set_active(in_game);
	avatars.set_in_game(in_game);

	// The game's companions are off while another player is in this game or joins it, a resync's load included
	bool shared = role == CoopView::Role::client && client.in_host_game();
	if (hosting)
	{
		shared = !host.view().players.empty();
	}
	avatar_game.set_companions(!shared);

	avatar_game.set_names(
		session_view ? std::span<const net::PlayerView>(session_view->players) : std::span<const net::PlayerView>());
	avatar_game.tick();
	if (!battle.active())
	{
		avatars.restore_after_abandon();
	}
	avatars.update();
	if (const auto target = std::exchange(teleport_requested, std::nullopt))
	{
		const bool connected
			= session_view
			  && (session_view->status == net::Status::hosting || session_view->status == net::Status::connected);
		const bool present = connected
							 && std::ranges::any_of(session_view->players,
								 [target](const net::PlayerView& peer)
								 {
									 return peer.id == *target && !peer.away;
								 });
		if (!present || !can_teleport() || !avatars.teleport_to(*target))
		{
			teleport_failed_us = net::steady_now_us();
		}
	}
}

bool Coop::Impl::can_teleport()
{
	return replicator.live() && !link_down && !battle.active() && !map_ready && !title_started && !to_title
		   && !host.traveling() && !battle_game.game_over().wait().waiting()
		   && !dialogue_views.talking(replicator.local()) && !dialogue_views.watching();
}

void Coop::Impl::publish_battle()
{
	auto view = std::make_shared<const BattleView>(battle.view());
	if (last_battle == nullptr || *last_battle != *view)
	{
		last_battle = view;
		published_battle.store(std::move(view), std::memory_order_release);
	}
}

void Coop::Impl::publish()
{
	auto view = std::make_shared<CoopView>();
	view->available = available;
	view->unavailable = reason;
	view->role = role;
	const ClientFlow::View client_view = client.view();
	view->state = client_view.state;
	view->host_state = client_view.host_state;
	view->busy = client_view.busy;
	view->failure = client_view.failure;
	view->differing = client_view.differing;
	view->out_of_sync = client_view.out_of_sync;
	view->blocked_load_us = blocked_load_us;
	view->isolated = client_view.isolated;
	view->kept_out = GameAdapter::kept_out();
	view->save_folder = ue::save_games::folder().wstring();
	if (role == CoopView::Role::host)
	{
		const HostFlow::View host_view = host.view();
		for (const HostFlow::Player& player : host_view.players)
		{
			view->players.push_back({ player.id, player.state, player.differing, player.failure });
		}
		view->paused = host_view.paused;
		view->busy = host_view.busy;
		view->error = host_view.error;
		view->snapshot = host_view.snapshot;
		view->snapshot_size = host_view.snapshot_size;
		view->local = host_view.hashes;
	}
	else
	{
		view->paused = client_view.paused;
		view->snapshot = client_view.snapshot;
		view->snapshot_size = client_view.snapshot_size;
		view->local = client_view.local;
		view->remote = client_view.remote;
	}
	const Avatars::View avatar_view = avatars.view();
	for (const auto& [player, character] : avatar_view.roster)
	{
		view->characters.emplace_back(player, character);
	}
	for (const auto& [player, own] : avatar_view.owned)
	{
		view->owned_characters.emplace_back(player, own);
	}
	view->watching.assign(avatar_view.watching.begin(), avatar_view.watching.end());
	if (role == CoopView::Role::host)
	{
		view->party_characters = avatars.party();
	}
	view->held_chest_us = held_chest_us;
	const Transitions::View travel_view = transitions.view();
	view->travel_requested = travel_view.requested;
	if (const auto& pending = travel_view.pending)
	{
		view->travel_pending = TravelPending{ pending->requester, pending->request.level, pending->request.tag,
			std::string(to_string(pending->request.call)), wait_text(pending->wait, transitions_game.last_busy()) };
	}
	view->travel_counts = { travel_view.requests, travel_view.carried_out, travel_view.dropped, travel_view.taken_along,
		travel_view.sleeps, travel_view.malformed };
	view->travel_sleeping = travel_view.sleeping;
	view->travel_faded = travel_view.faded;
	view->travel_started_us = travel_started_us;
	view->travel_leader = travel_leader;
	view->travel_dropped_us = travel_dropped_us;
	view->travel_dropped = travel_dropped;
	view->refused_new_game_plus_us = refused_new_game_plus_us;
	view->party_removal_refused_us = party_removal_refused_us;
	view->character_change_refused_us = character_change_refused_us;
	view->character_change_unowned = character_change_unowned;
	view->picto_take_refused_us = picto_take_refused_us;
	view->teleport_failed_us = teleport_failed_us;
	view->cinematics = cinematics.view();
	const DialogueViews::View dialogue_view = dialogue_views.view();
	for (const DialogueViews::Shown& shown : dialogue_view.views)
	{
		const DialogueView& dialogue = shown.view;
		std::vector<std::string> choices;
		for (const DialogueText& choice : dialogue.choices)
		{
			choices.push_back(choice.text);
		}
		view->dialogues.views.push_back({ shown.talker, dialogue.number, dialogue.kind, dialogue.step,
			dialogue.speaker.text, dialogue.line.text, std::move(choices), dialogue.picked });
	}
	view->dialogues.watching = dialogue_view.watching;
	view->dialogues.suspended = dialogue_view.watching && dialogue_game.suspended();
	view->dialogues.native = dialogue_game.native();
	for (const DialogueViews::Watcher& watcher : dialogue_view.watchers)
	{
		view->dialogues.watchers.push_back({ watcher.player, watcher.talker });
	}
	view->dialogues.watched_by = dialogue_views.watched_by();
	view->dialogues.sent = dialogue_view.sent;
	view->dialogues.received = dialogue_view.received;
	view->dialogues.refused = dialogue_view.refused;
	view->dialogues.watches = dialogue_view.watches;
	view->dialogues.unbuilt = dialogue_view.unbuilt;
	view->dialogues.malformed = dialogue_view.malformed;
	view->cinematic_refused_us = cinematic_refused_us;
	view->cinematic_refused_origin = cinematic_refused_origin;
	view->npc_busy_us = npc_busy_us;
	view->npc_busy_talker = npc_busy_talker;
	view->healed_us = healed_us;
	view->healed_by = healed_by;
	view->healed_rest = healed_rest;
	view->level = level;
	const GameOverWait& game_over = battle_game.game_over().wait();
	view->game_over_waiting = game_over.waiting();
	view->game_over_line = game_over.line();
	if (available)
	{
		view->menu_open = game.menu_open();
		view->ui_input = game.ui_input();
		if (can_teleport() && !view->paused && !view->menu_open && !view->ui_input && !view->cinematics.here
			&& !view->travel_requested && !view->travel_pending && !view->travel_faded)
		{
			view->teleport_targets = avatars.teleport_targets();
		}
	}
	if (last == nullptr || *last != *view)
	{
		last = view;
		published.store(view, std::memory_order_release);
	}
}

void Coop::Impl::publish_replication()
{
	auto view = std::make_shared<ReplicationView>();
	view->available = available;
	view->role = role;
	const Replicator::View rep = replicator.view();
	view->mode = std::string(to_string(rep.mode));
	view->seq = rep.seq;
	view->cut = rep.cut;
	view->held = rep.held;
	view->cut_dropped = rep.cut_dropped;
	view->overflows = rep.overflows;
	view->malformed = rep.malformed;
	view->refused = rep.refused;
	view->state_bytes = rep.state_bytes;
	for (const Owner& owner : rep.owners)
	{
		view->owners.push_back({ to_string(owner.id), owner.player });
	}
	for (const Replicator::SubsystemView& row : rep.subsystems)
	{
		view->subsystems.push_back({ row.name, row.events_in, row.events_out, row.requests_in, row.requests_out,
			row.forwarded_in, row.dropped });
	}
	for (const Replicator::StreamView& row : rep.streams)
	{
		view->streams.push_back({ to_string(row.id), row.stream, row.own, row.bytes, row.entries, row.host_time_us });
	}
	for (const Decisions::PointView& row : rep.points)
	{
		view->points.push_back({ row.name, std::string(to_string(row.decider)), row.epoch, row.seed, row.decided,
			row.hits, row.misses, row.late, row.draws, row.waiting });
	}
	for (const Replicator::TrafficView& row : rep.traffic)
	{
		view->traffic.push_back({ row.subsystem, row.stream, { row.traffic.total.out, row.traffic.total.in },
			{ row.traffic.rate.out, row.traffic.rate.in } });
	}
	view->state_total = { rep.state.total.out, rep.state.total.in };
	view->state_rate = { rep.state.rate.out, rep.state.rate.in };

	const Registry::View ids = registry.view();
	view->placed = ids.placed;
	view->bound = ids.bound;
	view->ambiguous = ids.ambiguous;
	view->ids_off = ids.off;
	for (const Registry::LevelView& level : ids.levels)
	{
		view->levels.push_back({ level.name, level.entries, level.ambiguous, level.walk_us });
	}

	const StoryFlags::View flag_view = flags.view();
	for (const StoryFlags::Change& change : flag_view.changes)
	{
		auto name = flag_names.find(change.flag);
		if (name == flag_names.end())
		{
			name = flag_names.emplace(change.flag, world.name(change.flag)).first;
		}
		view->flags.push_back({ name->second, change.value, change.origin, change.applied });
	}
	view->flags_sent = flag_view.sent;
	view->flags_applied = flag_view.applied;
	view->flags_equal = flag_view.equal;
	view->flags_unknown = flag_view.unknown;

	const Inventory::View inventory_view = inventory.view();
	for (const Inventory::Record& record : inventory_view.changes)
	{
		view->inventory.push_back({ std::string(change_text(record)), record.name, amount_text(record), record.origin,
			record.number, std::string(to_string(record.state)),
			record.state == Inventory::State::failed || record.state == Inventory::State::dropped });
	}
	view->inventory_sent = inventory_view.sent;
	view->inventory_applied = inventory_view.applied;
	view->inventory_echoes = inventory_view.echoes;
	view->inventory_failed = inventory_view.failed;
	view->inventory_waiting = inventory_view.waiting;
	view->inventory_dropped = inventory_view.dropped;
	view->inventory_malformed = inventory_view.malformed;
	view->inventory_skipped = inventory_view.skipped;

	const WorldState::View world_view = world_state.view();
	for (const WorldState::Record& record : world_view.changes)
	{
		view->world.push_back({ describe(record.change), record.origin, std::string(to_string(record.state)),
			record.state == WorldState::State::failed || record.state == WorldState::State::dropped });
	}
	for (const WorldState::Claim& claim : world_view.claims)
	{
		view->claims.push_back({ claim.chest, claim.player });
	}
	for (const WorldState::Zone& zone : world_view.zones)
	{
		view->zones.push_back({ zone.zone, zone.player });
	}
	view->zones_held = world_view.zones_held;
	view->world_sent = world_view.sent;
	view->world_applied = world_view.applied;
	view->world_stored = world_view.stored;
	view->world_equal = world_view.equal;
	view->world_failed = world_view.failed;
	view->world_echoes = world_view.echoes;
	view->world_unloads = world_view.unloads;
	view->world_waiting = world_view.waiting;
	view->world_malformed = world_view.malformed;
	view->claims_granted = world_view.granted;
	view->claims_refused = world_view.refused;
	view->world_indexed = world_state_game.indexed();

	const StoryState::View story_view = story.view();
	for (const StoryState::Record& record : story_view.changes)
	{
		view->story.push_back({ describe(record.change), record.origin, std::string(to_string(record.state)),
			record.state == StoryState::State::failed });
	}
	view->story_sent = story_view.sent;
	view->story_applied = story_view.applied;
	view->story_equal = story_view.equal;
	view->story_failed = story_view.failed;
	view->story_malformed = story_view.malformed;
	view->story_skipped = story_view.skipped;

	const RosterState::View roster_view = roster.view();
	for (const RosterState::Record& record : roster_view.changes)
	{
		view->roster.push_back({ describe(record.change), record.origin, std::string(to_string(record.state)),
			record.state == RosterState::State::failed || record.state == RosterState::State::held
				|| record.state == RosterState::State::dropped || record.state == RosterState::State::refused });
	}
	view->roster_sent = roster_view.sent;
	view->roster_applied = roster_view.applied;
	view->roster_equal = roster_view.equal;
	view->roster_failed = roster_view.failed;
	view->roster_held = roster_view.held;
	view->roster_dropped = roster_view.dropped;
	view->roster_refused = roster_view.refused;
	view->roster_malformed = roster_view.malformed;

	const Progression::View progression_view = progression.view();
	for (const Progression::Record& record : progression_view.calls)
	{
		view->progression.push_back({ describe(record.call), record.origin, std::string(to_string(record.state)),
			record.state == Progression::State::failed || record.state == Progression::State::dropped
				|| record.state == Progression::State::refused });
	}
	view->progression_sent = progression_view.sent;
	view->progression_applied = progression_view.applied;
	view->progression_echoes_run = progression_view.echoes_run;
	view->progression_echoes_skipped = progression_view.echoes_skipped;
	view->progression_waiting = progression_view.waiting;
	view->progression_failed = progression_view.failed;
	view->progression_dropped = progression_view.dropped;
	view->progression_refused = progression_view.refused;
	view->progression_malformed = progression_view.malformed;
	const WorldEnemies::View enemy_view = enemies.view();
	view->enemies_loaded = enemy_view.loaded;
	view->enemies_driven = enemy_view.driven;
	view->enemies_puppets = enemy_view.puppets;
	for (const WorldEnemies::EnemyView& enemy : enemy_view.enemies)
	{
		view->enemies.push_back({ to_string(enemy.id), enemy.driver, enemy.driven,
			enemy.state ? std::string(ai_state_name(*enemy.state)) : std::string(), enemy.extrapolating, enemy.asking,
			enemy.samples, last_change_text(enemy) });
	}
	view->takes_sent = enemy_view.counts.takes_sent;
	view->takes_granted = enemy_view.counts.takes_granted;
	view->takes_refused = enemy_view.counts.takes_refused;
	view->stuns_sent = enemy_view.counts.stuns_sent;
	view->stuns_run = enemy_view.counts.stuns_run;
	view->enemy_samples = enemy_view.counts.samples_written;
	view->enemy_samples_by_change = enemy_view.counts.samples_by_change;
	view->enemies_malformed = enemy_view.counts.malformed;
	view->puppet_calls_skipped = enemies_game.counts().skipped;
	view->flee_stuns_left = enemies_game.counts().stuns_from_flee;
	view->hostless_engages = last_battle != nullptr ? last_battle->counts.hostless_engages : 0;
	const WorldHits::View hit_view = hits.view();
	for (std::size_t kind = 0; kind < WorldHit::kinds; ++kind)
	{
		const WorldHits::KindCounts& counts = hit_view.kinds[kind];
		view->hits[kind] = { std::string(to_string(static_cast<WorldHit::Kind>(kind + 1))), counts.sent,
			counts.replayed, counts.not_loaded + counts.broken + counts.failed + counts.busy };
	}
	view->hits_malformed = hit_view.malformed;

	for (const Replicator::LinkView& link : rep.links)
	{
		view->links.push_back({ link.player, link.sent, link.received, link.acknowledged, link.left_out, link.empty });
	}
	const Avatars::View avatar_view = avatars.view();
	view->presence = std::string(to_string(avatar_view.presence.state));
	view->character = avatars.own().value_or(std::string());
	view->stand_in = avatar_view.stand_in;
	view->switches = avatar_view.switches;
	view->watchers = avatar_view.watching.size();
	view->companions = avatar_game.companions_on();
	for (std::size_t which = 0; which < AvatarAdapter::puppet_skips.size(); ++which)
	{
		view->puppet_skips.emplace_back(AvatarAdapter::puppet_skips[which].name, avatar_game.skipped()[which]);
	}
	view->shots_shown = avatar_game.shots_shown();
	view->shots_missed = avatar_game.shots_missed();
	const std::vector<AvatarAdapter::AvatarRow> shown = avatar_game.view();
	for (const Avatars::RemoteView& remote : avatar_view.remotes)
	{
		ReplicationView::AvatarRow row{ remote.player, remote.character, std::string(to_string(remote.presence.state)),
			remote.has_presence && remote.presence.map == avatar_view.presence.map, remote.samples, remote.delay_us,
			remote.newest_age_us, remote.extrapolating, "not shown", 0, 0, 0, false, remote.stand_in };
		if (const auto avatar = std::ranges::find(shown, remote.player, &AvatarAdapter::AvatarRow::player);
			avatar != shown.end())
		{
			row.state = avatar->state;
			row.montage = avatar->montage;
			row.movement_mode = avatar->movement_mode;
			row.custom_mode = avatar->custom_mode;
			row.aiming = avatar->aiming;
		}
		view->avatars.push_back(std::move(row));
	}

	if (last_replication == nullptr || *last_replication != *view)
	{
		last_replication = view;
		published_replication.store(view, std::memory_order_release);
	}
}

bool Coop::Impl::write_debug_file(const std::wstring& name, std::span<const std::byte> bytes)
{
	const std::filesystem::path directory = mod_directory / L"debug";
	std::error_code error;
	std::filesystem::create_directories(directory, error);
	const std::filesystem::path file = directory / name;
	std::ofstream out(file, std::ios::binary | std::ios::trunc);
	out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	if (!out)
	{
		core::log::warn("game: cannot write {}", core::text::to_utf8(file.wstring()));
		return false;
	}
	core::log::info("game: wrote {}", core::text::to_utf8(file.wstring()));
	return true;
}

void Coop::Impl::save_last_snapshot()
{
	const bool hosting = role == CoopView::Role::host;
	const std::vector<std::byte>& bytes = hosting ? host.last_gvas() : client.last_gvas();
	const std::uint32_t id = hosting ? host.view().snapshot : client.view().snapshot;
	if (bytes.empty())
	{
		core::log::info("game: there is no snapshot to save yet");
		return;
	}
	write_debug_file(std::format(L"snapshot-{}.sav", id), bytes);
}

// Both sides of a mismatch, for a byte diff: the host's snapshot and this game's right after loading it.
void Coop::Impl::dump_desync()
{
	const std::wstring stem = std::format(
		L"desync-{}-snapshot{}", save_guard::stamp(std::chrono::system_clock::now()), client.view().snapshot);
	if (!client.desync_host().empty())
	{
		write_debug_file(stem + L"-host.sav", client.desync_host());
	}
	if (!client.desync_here().empty())
	{
		write_debug_file(stem + L"-here.sav", client.desync_here());
	}
}

std::unique_ptr<Coop> Coop::create(net::Session& session, std::filesystem::path mod_directory)
{
	auto coop = std::unique_ptr<Coop>(new Coop(std::make_unique<Impl>(session, std::move(mod_directory))));
	ue::runtime::post_to_game_thread(
		[impl = coop->m_impl.get()]
		{
			impl->start();
		});
	return coop;
}

Coop::Coop(std::unique_ptr<Impl> impl) : m_impl(std::move(impl))
{}

Coop::~Coop() = default;

std::shared_ptr<const CoopView> Coop::view() const
{
	return m_impl->published.load(std::memory_order_acquire);
}

void Coop::request_resync()
{
	ue::runtime::post_to_game_thread(
		[impl = m_impl.get()]
		{
			if (impl->role == CoopView::Role::host)
			{
				impl->host.resync_all();
			}
			else
			{
				impl->client.request_resync();
			}
		});
}

std::shared_ptr<const ReplicationView> Coop::replication_view() const
{
	if (ue::runtime::is_game_thread())
	{
		m_impl->publish_replication();
	}
	else
	{
		m_impl->replication_wanted.store(true, std::memory_order_relaxed);
	}
	return m_impl->published_replication.load(std::memory_order_acquire);
}

std::shared_ptr<const BattleView> Coop::battle_view() const
{
	return m_impl->published_battle.load(std::memory_order_acquire);
}

void Coop::assign_character(std::uint8_t player, std::string character)
{
	ue::runtime::post_to_game_thread(
		[impl = m_impl.get(), player, character = std::move(character)]
		{
			impl->avatars.reassign(player, character);
		});
}

void Coop::teleport_to(std::uint8_t player)
{
	ue::runtime::post_to_game_thread(
		[impl = m_impl.get(), player]
		{
			impl->teleport_requested = player;
		});
}

void Coop::take_hp_here()
{
	ue::runtime::post_to_game_thread(
		[impl = m_impl.get()]
		{
			if (impl->role == CoopView::Role::client && impl->battle.active())
			{
				impl->battle_game.take_hp_here();
			}
		});
}

void Coop::toggle_game_over_popup()
{
	ue::runtime::post_to_game_thread(
		[impl = m_impl.get()]
		{
			impl->battle_game.game_over().toggle();
		});
}

void Coop::set_game_over_texts(std::function<GameOverTexts()> texts)
{
	ue::runtime::post_to_game_thread(
		[impl = m_impl.get(), texts = std::move(texts)]() mutable
		{
			impl->game_over_texts = std::move(texts);
		});
}

void Coop::show_toast(ToastKind kind, std::string text)
{
	ue::runtime::post_to_game_thread(
		[impl = m_impl.get(), kind, text = std::move(text)]
		{
			impl->notice_toasts.show(kind, text);
		});
}

void Coop::show_wait_banner(std::string text)
{
	ue::runtime::post_to_game_thread(
		[impl = m_impl.get(), text = std::move(text)]() mutable
		{
			impl->wait_banner.set(std::move(text));
		});
}

void Coop::show_dialogue_subtitles(std::vector<DialogueSubtitle> subtitles)
{
	ue::runtime::post_to_game_thread(
		[impl = m_impl.get(), subtitles = std::move(subtitles)]() mutable
		{
			impl->dialogue_subtitles.set(std::move(subtitles));
		});
}

void Coop::show_skip_votes(std::string text)
{
	ue::runtime::post_to_game_thread(
		[impl = m_impl.get(), text = std::move(text)]() mutable
		{
			impl->skip_prompt.set(std::move(text));
		});
}

void Coop::save_last_snapshot()
{
	ue::runtime::post_to_game_thread(
		[impl = m_impl.get()]
		{
			impl->save_last_snapshot();
		});
}

} // namespace e33::game
