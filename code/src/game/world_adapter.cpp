#include "world_adapter.hpp"

#include "net_id.hpp"
#include "ue_access.hpp"

#include <e33/ue/fname.hpp>
#include <e33/ue/frame.hpp>
#include <e33/ue/levels.hpp>
#include <e33/ue/reflection.hpp>

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <chrono>
#include <cstring>
#include <format>

namespace e33::game
{

namespace
{

using namespace access;
using ue::UObject;

std::uint64_t level_id(std::wstring_view path)
{
	return name_hash(path);
}

// "Level_X" for a map's own level; "Level_X 00W8JCC..." for a World Partition cell, whose package is the cell's
std::string level_name(const UObject* level)
{
	const UObject* world = ue::objects::outer_of(level);
	const UObject* package = world;
	while (package != nullptr && ue::objects::outer_of(package) != nullptr)
	{
		package = ue::objects::outer_of(package);
	}
	const std::wstring world_name = world != nullptr ? ue::names::to_string(ue::objects::name_of(world)) : L"?";
	std::wstring package_name = package != nullptr ? ue::names::to_string(ue::objects::name_of(package)) : L"";
	if (const auto slash = package_name.find_last_of(L'/'); slash != std::wstring::npos)
	{
		package_name = package_name.substr(slash + 1);
	}
	std::string name = core::text::to_utf8(world_name);
	if (!package_name.empty() && package_name != world_name)
	{
		name += " " + core::text::to_utf8(package_name);
	}
	return name;
}

} // namespace

WorldAdapter::WorldAdapter(GameAdapter& game, Registry& registry) : m_game(game), m_registry(registry)
{}

void WorldAdapter::start()
{
	if (!ue::levels::is_ready())
	{
		m_off = true;
		m_registry.set_off("the engine's level functions were not found");
		return;
	}
	ue::levels::set_listener({ [this](UObject* level)
		{
			shown(level);
		},
		[this](UObject* level)
		{
			hidden(level);
		} });
	map_ready();
}

void WorldAdapter::map_ready()
{
	if (m_off)
	{
		return;
	}
	// A controller's outer is its world's persistent level
	UObject* controller = m_game.player_controller();
	if (UObject* level = controller != nullptr ? ue::objects::outer_of(controller) : nullptr)
	{
		enter_world_of(level);
	}
}

void WorldAdapter::set_placed_listener(PlacedListener listener)
{
	m_listener = std::move(listener);
}

void WorldAdapter::enter_world_of(UObject* level)
{
	UObject* world = object_property(level, L"OwningWorld");
	if (world == nullptr || world == m_world.get())
	{
		return;
	}
	m_registry.world_changed();
	if (m_listener.world_changed)
	{
		m_listener.world_changed();
	}
	m_world = ue::Weak::from(world);
	if (UObject* persistent = object_property(world, L"PersistentLevel"))
	{
		walk(persistent);
	}
}

void WorldAdapter::shown(UObject* level)
{
	if (m_off)
	{
		return;
	}
	enter_world_of(level);
	walk(level);
}

void WorldAdapter::hidden(UObject* level)
{
	if (m_off)
	{
		return;
	}
	const std::uint64_t id = level_id(ue::objects::path_of(level));
	m_registry.level_hidden(id);
	if (m_listener.hidden)
	{
		m_listener.hidden(id);
	}
}

void WorldAdapter::walk(UObject* level)
{
	const auto started = std::chrono::steady_clock::now();
	const std::wstring path = ue::objects::path_of(level);
	const PlacedIds ids(path);
	std::vector<Registry::Actor> actors;
	bool checked = false;
	for (UObject* actor : ue::levels::actors(level))
	{
		if (actor == nullptr || ue::objects::is_garbage(actor))
		{
			continue;
		}
		// ULevel::Actors is read at a fixed offset: an actor's outer is its level
		if (ue::objects::outer_of(actor) != level)
		{
			if (checked)
			{
				continue;
			}
			m_off = true;
			m_registry.set_off("a level's actor list is not where it was expected");
			core::log::error("replication: a level's actor list is not at the expected offset; placed IDs are off");
			return;
		}
		checked = true;
		if (ue::objects::was_loaded(actor))
		{
			actors.push_back(
				{ ids.child(ue::names::to_string(ue::objects::name_of(actor))), ue::Weak::from(actor).pack() });
		}
	}
	const auto elapsed
		= std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started);
	m_registry.level_shown(level_id(path), level_name(level), actors, static_cast<std::uint64_t>(elapsed.count()));
	if (m_listener.shown)
	{
		m_listener.shown(level_id(path), actors);
	}
}

std::optional<Guid> WorldAdapter::guid_of(const UObject* named_id)
{
	if (named_id == nullptr)
	{
		return std::nullopt;
	}
	const ue::reflection::Property property = ue::reflection::find_property(struct_of(named_id), L"Guid");
	if (!property || property.class_name != L"StructProperty" || property.element_size != 16)
	{
		warn_once("no Guid on " + core::text::to_utf8(class_name(named_id)));
		return std::nullopt;
	}
	Guid guid;
	std::memcpy(guid.data(), reinterpret_cast<const std::byte*>(named_id) + property.offset, guid.size());
	return guid;
}

std::optional<bool> WorldAdapter::dispatching()
{
	return bool_property(m_game.game_instance(), L"ShouldDispatchModifications");
}

UObject* WorldAdapter::named_id(const Guid& flag)
{
	UObject* instance = m_game.game_instance();
	auto frame = frame_of(instance, L"FindNamedIDByGuid");
	if (!frame)
	{
		warn_once(frame.error());
		return nullptr;
	}
	frame->set_struct(L"Guid", L"Guid", flag);
	if (const auto called = frame->invoke(instance); !called)
	{
		warn_once(called.error());
		return nullptr;
	}
	return frame->get<UObject*>(L"ReturnValue").value_or(nullptr);
}

std::optional<bool> WorldAdapter::value(const Guid& flag)
{
	UObject* id = named_id(flag);
	if (id == nullptr)
	{
		return std::nullopt;
	}
	UObject* instance = m_game.game_instance();
	auto frame = frame_of(instance, L"GetPersistentFlagValue");
	if (!frame)
	{
		warn_once(frame.error());
		return std::nullopt;
	}
	frame->set<UObject*>(L"NamedID", id);
	if (const auto called = frame->invoke(instance); !called)
	{
		warn_once(called.error());
		return std::nullopt;
	}
	return frame->get<bool>(L"Value").value_or(false);
}

bool WorldAdapter::write(const Guid& flag, bool value)
{
	UObject* id = named_id(flag);
	if (id == nullptr)
	{
		return false;
	}
	UObject* instance = m_game.game_instance();
	auto frame = frame_of(instance, L"WritePersistentFlag");
	if (!frame)
	{
		warn_once(frame.error());
		return false;
	}
	frame->set<UObject*>(L"NamedID", id).set<bool>(L"Value", value);
	if (const auto called = frame->invoke(instance); !called)
	{
		core::log::warn("story flags: cannot write a flag: {}", called.error());
		return false;
	}
	return true;
}

std::string WorldAdapter::name(const Guid& flag)
{
	if (const UObject* id = named_id(flag))
	{
		return core::text::to_utf8(ue::names::to_string(ue::objects::name_of(id)));
	}
	std::string hex;
	for (const std::byte byte : flag)
	{
		hex += std::format("{:02x}", std::to_integer<unsigned>(byte));
	}
	return hex;
}

} // namespace e33::game
