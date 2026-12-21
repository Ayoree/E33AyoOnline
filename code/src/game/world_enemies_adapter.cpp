#include "world_enemies_adapter.hpp"

#include "net_id.hpp"
#include "ue_access.hpp"

#include <e33/ue/fname.hpp>
#include <e33/ue/reflection.hpp>

#include <e33/core/log.hpp>

#include <cstring>
#include <set>
#include <span>
#include <utility>

namespace e33::game
{

using access::warn_once;
using ue::UObject;

namespace
{

constexpr std::wstring_view enemy_class
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_Enemy_World_Base_Seamless.BP_jRPG_Enemy_World_Base_Seamless_C";
constexpr std::wstring_view enemy = L"/Game/jRPGTemplate/Blueprints/Basics/"
									L"BP_jRPG_Enemy_World_Base_Seamless.BP_jRPG_Enemy_World_Base_Seamless_C:";
constexpr std::wstring_view roaming = L"/Game/Gameplay/WorldAI/BP_RoamingAiComponent.BP_RoamingAiComponent_C:";
constexpr std::wstring_view world_controller
	= L"/Game/jRPGTemplate/Blueprints/Basics/BP_jRPG_Controller_World.BP_jRPG_Controller_World_C:";

// The enemy's decisions, skipped on a puppet: SetAiState, UpdateCharacterDetection and EnterStunState have hooks of
// their own
constexpr std::wstring_view decisions[]{ L"StopChasing", L"OnDetectionComplete", L"OnFailedDetection",
	L"EnterDetectPlayerStateInternal" };
// Every behavior tree an enemy's controller runs starts in one of these
constexpr std::wstring_view roaming_trees[]{ L"StartRoaming", L"StartWaiting", L"StopRoaming" };

constexpr std::uint8_t detect_chase = 2; // the state an extra vision shape's aggro room enters

struct Vec
{
	double x = 0;
	double y = 0;
	double z = 0;
};

template<typename T> std::span<const std::byte> bytes_of(const T& value)
{
	return std::as_bytes(std::span(&value, 1));
}

} // namespace

WorldEnemiesAdapter::WorldEnemiesAdapter(Montages& montages) : m_montages(montages)
{}

void WorldEnemiesAdapter::attach(WorldEnemies& enemies)
{
	m_enemies = &enemies;
}

void WorldEnemiesAdapter::add_hooks(const AddHook& add)
{
	const auto path = [](std::wstring_view prefix, std::wstring_view function)
	{
		return std::wstring(prefix) + std::wstring(function);
	};
	add(path(enemy, L"SetAiState"),
		[this](ue::Call& call)
		{
			UObject* actor = call.object();
			if (!puppet(actor))
			{
				return;
			}
			const auto* state = static_cast<const std::uint8_t*>(call.param_address(L"NewAiState"));
			// No decision: its battle state's (OnEnemyBattleStateLoaded), which the battle's end reads back
			if (state != nullptr && *state == ai_state::wait_for_reset)
			{
				return;
			}
			call.skip();
			++m_counts.skipped;
			if (state != nullptr && *state == detect_chase && m_vision.get() == actor && should_react(actor))
			{
				if (const auto id = id_of(actor))
				{
					m_enemies->reacted(*id, Reaction::vision);
				}
			}
		},
		{});
	add(path(enemy, L"UpdateCharacterDetection"),
		[this](ue::Call& call)
		{
			UObject* actor = call.object();
			if (!puppet(actor))
			{
				return;
			}
			call.skip();
			++m_counts.skipped;
			if (should_react(actor))
			{
				if (const auto id = id_of(actor))
				{
					m_enemies->reacted(*id, Reaction::detection);
				}
			}
		},
		{});
	add(path(enemy, L"EnterStunState"),
		[this](ue::Call& call)
		{
			UObject* actor = call.object();
			if (!puppet(actor))
			{
				return;
			}
			call.skip();
			++m_counts.skipped;
			// A flee's stun runs on every machine of the battle: the driver's own is the one
			if (m_fleeing.get() == actor)
			{
				++m_counts.stuns_from_flee;
				return;
			}
			const double* duration = call.param<double>(L"StunDuration");
			if (const auto id = id_of(actor); id && duration != nullptr)
			{
				m_enemies->stunned(*id, static_cast<float>(*duration));
			}
		},
		{});
	add(path(enemy, L"SetCurrentBT"),
		[this](ue::Call& call)
		{
			if (puppet(call.object()))
			{
				call.skip();
				++m_counts.skipped;
				if (bool* started = call.result<bool>())
				{
					*started = false;
				}
			}
		},
		{});
	for (const std::wstring_view function : decisions)
	{
		add(path(enemy, function),
			[this](ue::Call& call)
			{
				if (puppet(call.object()))
				{
					call.skip();
					++m_counts.skipped;
				}
			},
			{});
	}
	for (const std::wstring_view function : roaming_trees)
	{
		add(path(roaming, function),
			[this](ue::Call& call)
			{
				if (puppet(ue::objects::outer_of(call.object())))
				{
					call.skip();
					++m_counts.skipped;
				}
			},
			{});
	}
	add(
		path(enemy, L"OnExtraVisionShapeBeginOverlap"),
		[this](ue::Call& call)
		{
			m_vision = ue::Weak::from(call.object());
		},
		[this](ue::Call&)
		{
			m_vision = {};
		});
	add(
		path(enemy, L"OnBattleFled"),
		[this](ue::Call& call)
		{
			m_fleeing = ue::Weak::from(call.object());
		},
		[this](ue::Call&)
		{
			m_fleeing = {};
		});
	// It turns every enemy's movement on again, a puppet's too
	add(path(world_controller, L"ResumeWorldActorsAfterBattle"), {},
		[this](ue::Call&)
		{
			for (const auto& [id, known] : m_known)
			{
				if (UObject* actor = known.actor.get(); actor != nullptr && puppet(actor))
				{
					movement_ticks(actor, false);
				}
			}
		});
}

bool WorldEnemiesAdapter::is_enemy(UObject* actor)
{
	if (!m_class.valid())
	{
		m_class = ue::Weak::from(reinterpret_cast<UObject*>(ue::reflection::find_class(enemy_class)));
	}
	const auto* klass = reinterpret_cast<const ue::UStruct*>(m_class.get());
	if (klass == nullptr)
	{
		return false;
	}
	for (const ue::UStruct* at = reinterpret_cast<const ue::UStruct*>(ue::objects::class_of(actor)); at != nullptr;
		at = ue::objects::super_struct(at))
	{
		if (at == klass)
		{
			return true;
		}
	}
	return false;
}

UObject* WorldEnemiesAdapter::actor_of(NetId enemy) const
{
	const auto found = m_known.find(enemy);
	return found != m_known.end() ? found->second.actor.get() : nullptr;
}

std::optional<NetId> WorldEnemiesAdapter::id_of(UObject* actor) const
{
	if (actor == nullptr)
	{
		return std::nullopt;
	}
	if (const auto found = m_by_actor.find(ue::Weak::from(actor).pack()); found != m_by_actor.end())
	{
		return found->second;
	}
	const UObject* level = ue::objects::outer_of(actor);
	if (level == nullptr || !ue::objects::was_loaded(actor))
	{
		return std::nullopt;
	}
	return PlacedIds(ue::objects::path_of(level)).child(ue::names::to_string(ue::objects::name_of(actor)));
}

bool WorldEnemiesAdapter::puppet(UObject* actor) const
{
	if (m_enemies == nullptr || m_own)
	{
		return false;
	}
	const auto id = id_of(actor);
	return id && !m_enemies->drives(*id);
}

bool WorldEnemiesAdapter::should_react(UObject* actor)
{
	ue::Frame* test = m_reflected.frame(actor, L"ShouldReactToCharacter");
	return test != nullptr && test->invoke(actor) && test->get<bool>(L"ReturnValue").value_or(false);
}

void WorldEnemiesAdapter::level_shown(std::uint64_t level, const std::vector<Registry::Actor>& actors)
{
	std::set<NetId> now;
	for (const Registry::Actor& placed : actors)
	{
		UObject* actor = ue::Weak::unpack(placed.ref).get();
		if (actor == nullptr || !is_enemy(actor))
		{
			continue;
		}
		const auto [found, added] = m_known.try_emplace(placed.id);
		if (!added)
		{
			// The same level walked again, or two enemies with one ID: the first one stays
			if (found->second.level == level)
			{
				now.insert(placed.id);
			}
			continue;
		}
		now.insert(placed.id);
		found->second.actor = ue::Weak::from(actor);
		found->second.level = level;
		m_by_actor[placed.ref] = placed.id;
		if (m_enemies != nullptr)
		{
			m_enemies->loaded(placed.id);
		}
	}
	std::vector<NetId>& listed = m_levels[level];
	for (const NetId id : listed)
	{
		if (!now.contains(id))
		{
			forget(id);
		}
	}
	listed.assign(now.begin(), now.end());
}

void WorldEnemiesAdapter::level_hidden(std::uint64_t level)
{
	const auto found = m_levels.find(level);
	if (found == m_levels.end())
	{
		return;
	}
	const std::vector<NetId> ids = std::move(found->second);
	m_levels.erase(found);
	for (const NetId id : ids)
	{
		forget(id);
	}
}

void WorldEnemiesAdapter::world_changed()
{
	std::vector<NetId> ids;
	for (const auto& [id, known] : m_known)
	{
		ids.push_back(id);
	}
	for (const NetId id : ids)
	{
		forget(id);
	}
	m_levels.clear();
}

void WorldEnemiesAdapter::forget(NetId enemy)
{
	const auto found = m_known.find(enemy);
	if (found == m_known.end())
	{
		return;
	}
	std::erase_if(m_by_actor,
		[&](const auto& entry)
		{
			return entry.second == enemy;
		});
	m_known.erase(found);
	if (m_enemies != nullptr)
	{
		m_enemies->unloaded(enemy);
	}
}

void WorldEnemiesAdapter::tick()
{
	std::vector<NetId> gone;
	for (const auto& [id, known] : m_known)
	{
		const UObject* actor = known.actor.get();
		if (actor == nullptr || ue::objects::is_garbage(actor))
		{
			gone.push_back(id);
		}
	}
	for (const NetId id : gone)
	{
		forget(id);
	}
}

std::optional<std::uint8_t> WorldEnemiesAdapter::encounter_index(UObject* actor)
{
	const ue::reflection::Property* possible = m_reflected.field(actor, L"PossibleEncounters");
	const ue::reflection::Property* selected = m_reflected.field(actor, L"SelectedEncounter");
	if (possible == nullptr || selected == nullptr)
	{
		return std::nullopt;
	}
	const ue::reflection::Property element = ue::reflection::array_inner(*possible);
	if (!element || element.element_size != selected->element_size)
	{
		warn_once("world enemies: PossibleEncounters and SelectedEncounter differ");
		return std::nullopt;
	}
	const auto* base = reinterpret_cast<const std::byte*>(actor);
	const auto& array = *reinterpret_cast<const ue::ArrayHeader*>(base + possible->offset);
	const auto size = static_cast<std::size_t>(element.element_size);
	for (std::int32_t i = 0; i < array.num && i < motion::no_index; ++i)
	{
		if (std::memcmp(static_cast<const std::byte*>(array.data) + static_cast<std::size_t>(i) * size,
				base + selected->offset, size)
			== 0)
		{
			return static_cast<std::uint8_t>(i);
		}
	}
	return std::nullopt;
}

void WorldEnemiesAdapter::write_encounter(UObject* actor, std::uint8_t index)
{
	const ue::reflection::Property* possible = m_reflected.field(actor, L"PossibleEncounters");
	const ue::reflection::Property* selected = m_reflected.field(actor, L"SelectedEncounter");
	if (possible == nullptr || selected == nullptr)
	{
		return;
	}
	const ue::reflection::Property element = ue::reflection::array_inner(*possible);
	auto* base = reinterpret_cast<std::byte*>(actor);
	const auto& array = *reinterpret_cast<const ue::ArrayHeader*>(base + possible->offset);
	if (!element || element.element_size != selected->element_size || index >= array.num)
	{
		return;
	}
	const auto size = static_cast<std::size_t>(element.element_size);
	std::memcpy(base + selected->offset, static_cast<const std::byte*>(array.data) + index * size, size);
}

void WorldEnemiesAdapter::call(UObject* actor, std::wstring_view function)
{
	if (ue::Frame* frame = m_reflected.frame(actor, function))
	{
		const Own own(m_own);
		if (const auto called = frame->invoke(actor); !called)
		{
			warn_once(called.error());
		}
	}
}

void WorldEnemiesAdapter::set_ai_state(UObject* actor, std::uint8_t state)
{
	if (ue::Frame* set = m_reflected.frame(actor, L"SetAiState"))
	{
		set->set_raw(L"NewAiState", bytes_of(state));
		const Own own(m_own);
		if (const auto called = set->invoke(actor); !called)
		{
			warn_once(called.error());
		}
	}
}

void WorldEnemiesAdapter::movement_ticks(UObject* actor, bool on)
{
	UObject* movement = m_reflected.object_field(actor, L"CharacterMovement");
	if (ue::Frame* tick = m_reflected.frame(movement, L"SetComponentTickEnabled"))
	{
		tick->set<bool>(L"bEnabled", on);
		(void)tick->invoke(movement);
	}
}

std::optional<motion::EnemyRead> WorldEnemiesAdapter::sample(NetId id)
{
	UObject* actor = actor_of(id);
	ue::Frame* where = m_reflected.frame(actor, L"K2_GetActorLocation");
	ue::Frame* turned = m_reflected.frame(actor, L"K2_GetActorRotation");
	if (where == nullptr || turned == nullptr || !where->invoke(actor) || !turned->invoke(actor))
	{
		return std::nullopt;
	}
	const auto location = where->get_struct(L"ReturnValue", L"Vector");
	const auto rotation = turned->get_struct(L"ReturnValue", L"Rotator");
	const auto state = m_reflected.read<std::uint8_t>(actor, L"CurrentAiState");
	if (!location || location->size() != sizeof(Vec) || !rotation || rotation->size() != sizeof(Vec) || !state
		|| *state > motion::max_ai_state)
	{
		return std::nullopt;
	}
	Vec at;
	Vec rotator;
	std::memcpy(&at, location->data(), sizeof(at));
	std::memcpy(&rotator, rotation->data(), sizeof(rotator));
	UObject* movement = m_reflected.object_field(actor, L"CharacterMovement");
	const Vec velocity = m_reflected.read<Vec>(movement, L"Velocity").value_or(Vec{});
	UObject* mesh = m_reflected.object_field(actor, L"Mesh");

	motion::EnemyRead read;
	const float scale = m_montages.time_scale();
	ue::Frame* interval = m_reflected.frame(movement, L"GetComponentTickInterval");
	const float every_s
		= interval != nullptr && interval->invoke(movement) ? interval->get<float>(L"ReturnValue").value_or(0) : 0;
	read.moves_every_us = scale > 0 ? static_cast<std::uint64_t>(every_s / scale * 1e6f) : 0;
	ue::Frame* ticks = m_reflected.frame(mesh, L"IsComponentTickEnabled");
	read.animated = ticks == nullptr || !ticks->invoke(mesh) || ticks->get<bool>(L"ReturnValue").value_or(true);

	motion::EnemySample& out = read.fields;
	out.location = { static_cast<float>(at.x), static_cast<float>(at.y), static_cast<float>(at.z) };
	out.yaw = static_cast<float>(rotator.y);
	out.velocity = { static_cast<float>(velocity.x) * scale, static_cast<float>(velocity.y) * scale,
		static_cast<float>(velocity.z) * scale };
	out.ai_state = *state;
	out.idle_state = m_reflected.read<std::uint8_t>(actor, L"CurrentIdleState").value_or(0);
	out.stunned = m_reflected.read_bool(actor, L"IsStunned").value_or(false);
	out.encounter = encounter_index(actor).value_or(motion::no_index);
	const std::int32_t index
		= m_reflected.read<std::int32_t>(m_reflected.object_field(actor, L"BP_RoamingAiComponent"), L"CurrentIndex")
			  .value_or(-1);
	out.roaming = index >= 0 && index < motion::no_index ? static_cast<std::uint8_t>(index) : motion::no_index;
	if (UObject* anim = m_reflected.object_field(mesh, L"AnimScriptInstance"))
	{
		const Montages::Playing playing = m_montages.playing(m_reflected, anim);
		out.montage = playing.id;
		out.montage_position = playing.position;
		out.montage_rate = playing.rate;
	}
	return read;
}

void WorldEnemiesAdapter::show(NetId id, const motion::EnemySample& shown)
{
	const auto found = m_known.find(id);
	UObject* actor = found != m_known.end() ? found->second.actor.get() : nullptr;
	if (actor == nullptr)
	{
		return;
	}
	Enemy& known = found->second;
	if (ue::Frame* place = m_reflected.frame(actor, L"K2_SetActorLocationAndRotation"))
	{
		const Vec location{ shown.location.x, shown.location.y, shown.location.z };
		const Vec rotation{ 0, shown.yaw, 0 };
		place->set_struct(L"NewLocation", L"Vector", bytes_of(location))
			.set_struct(L"NewRotation", L"Rotator", bytes_of(rotation))
			.set<bool>(L"bSweep", false)
			.set<bool>(L"bTeleport", true);
		(void)place->invoke(actor);
	}
	const float scale = m_montages.time_scale();
	m_reflected.write(m_reflected.object_field(actor, L"CharacterMovement"), L"Velocity",
		Vec{ motion::play_rate(shown.velocity.x, scale), motion::play_rate(shown.velocity.y, scale),
			motion::play_rate(shown.velocity.z, scale) });

	const motion::EnemySample* last = known.shown ? &*known.shown : nullptr;
	if (last == nullptr || last->ai_state != shown.ai_state)
	{
		m_reflected.write(actor, L"CurrentAiState", shown.ai_state);
	}
	if (last == nullptr || last->stunned != shown.stunned)
	{
		// The encounter capsule's gate reads it
		m_reflected.write_bool(actor, L"IsStunned", shown.stunned);
		call(actor, L"UpdateEncounterCapsuleSettings");
	}
	if ((last == nullptr || last->encounter != shown.encounter) && shown.encounter != motion::no_index)
	{
		write_encounter(actor, shown.encounter);
	}
	if (last == nullptr || last->idle_state != shown.idle_state)
	{
		if (ue::Frame* idle = m_reflected.frame(actor, L"SetCurrentIdleState"))
		{
			idle->set_raw(L"CurrentIdleState", bytes_of(shown.idle_state));
			(void)idle->invoke(actor);
		}
	}
	if (UObject* anim = m_reflected.object_field(m_reflected.object_field(actor, L"Mesh"), L"AnimScriptInstance"))
	{
		known.montage.drive(
			m_montages, m_reflected, anim, { shown.montage, shown.montage_position, shown.montage_rate });
	}
	known.shown = shown;
}

bool WorldEnemiesAdapter::draws(NetId id)
{
	UObject* actor = actor_of(id);
	return actor != nullptr && m_reflected.object_field(actor, L"LastPlayerCharacterSeen") != nullptr
		   && m_reflected.read_bool(actor, L"PlayerCharacterIsInDetectionRange").value_or(false) && should_react(actor);
}

void WorldEnemiesAdapter::to_puppet(NetId id)
{
	UObject* actor = actor_of(id);
	if (actor == nullptr)
	{
		return;
	}
	if (ue::Frame* stop = m_reflected.frame(actor, L"SetCurrentBT"))
	{
		stop->set<UObject*>(L"BTAsset", nullptr);
		const Own own(m_own);
		(void)stop->invoke(actor);
	}
	call(m_reflected.object_field(actor, L"CharacterMovement"), L"StopMovementImmediately");
	movement_ticks(actor, false);
	if (const auto found = m_known.find(id); found != m_known.end())
	{
		found->second.shown.reset();
	}
}

void WorldEnemiesAdapter::to_driver(NetId id)
{
	if (UObject* actor = actor_of(id))
	{
		movement_ticks(actor, true);
	}
}

void WorldEnemiesAdapter::restore_roaming(NetId id, std::uint8_t index)
{
	// LoadState's own steps, from the index the stream showed rather than this machine's saved one
	UObject* component = m_reflected.object_field(actor_of(id), L"BP_RoamingAiComponent");
	if (component != nullptr && m_reflected.write(component, L"CurrentIndex", static_cast<std::int32_t>(index)))
	{
		call(component, L"InitializeRoamingPoints");
	}
}

void WorldEnemiesAdapter::set_current_state(NetId id, std::uint8_t state)
{
	if (UObject* actor = actor_of(id))
	{
		m_reflected.write(actor, L"CurrentAiState", state);
	}
}

void WorldEnemiesAdapter::react(NetId id, Reaction reaction)
{
	UObject* actor = actor_of(id);
	if (actor == nullptr)
	{
		return;
	}
	switch (reaction)
	{
		case Reaction::detection:
			call(actor, L"UpdateCharacterDetection");
			return;
		case Reaction::vision:
			set_ai_state(actor, detect_chase);
			return;
	}
}

void WorldEnemiesAdapter::enter_state(NetId id, std::optional<std::uint8_t> state)
{
	UObject* actor = actor_of(id);
	if (actor == nullptr)
	{
		return;
	}
	if (!state)
	{
		state = m_reflected.read<std::uint8_t>(actor, L"MainState");
	}
	if (state)
	{
		set_ai_state(actor, *state);
	}
}

void WorldEnemiesAdapter::withdraw(NetId id, bool out)
{
	UObject* actor = actor_of(id);
	ue::Frame* load = m_reflected.frame(actor, L"OnEnemyBattleStateLoaded");
	if (load == nullptr || withdrawn(id) == out)
	{
		return;
	}
	// Not as this adapter's own call: a puppet's brain and roaming starts within stay skipped
	if (const auto called = load->set<bool>(L"BattleState", out).invoke(actor); !called)
	{
		warn_once(called.error());
		return;
	}
	core::log::debug(
		"world enemies: {} {} the world here as on its driver", to_string(id), out ? "leaves" : "is back in");
}

bool WorldEnemiesAdapter::withdrawn(NetId id)
{
	return m_reflected.read<std::uint8_t>(actor_of(id), L"CurrentAiState") == ai_state::wait_for_reset;
}

void WorldEnemiesAdapter::stun(NetId id, float duration)
{
	UObject* actor = actor_of(id);
	if (ue::Frame* enter = m_reflected.frame(actor, L"EnterStunState"))
	{
		enter->set<double>(L"StunDuration", duration);
		const Own own(m_own);
		if (const auto called = enter->invoke(actor); !called)
		{
			warn_once(called.error());
		}
	}
}

} // namespace e33::game
