#include "network.hpp"

#include "steam_hook.hpp"

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>
#include <e33/core/version.hpp>
#include <e33/net/session.hpp>
#include <e33/net/steam.hpp>
#include <e33/ue/runtime.hpp>

#include <windows.h>

#include <format>
#include <optional>

namespace e33::mod
{

namespace
{

// Steam starts the game with "+connect_lobby <id>" when a player accepts an invite with the game closed.
std::optional<std::uint64_t> connect_lobby_argument()
{
	const std::string line = core::text::to_utf8(GetCommandLineW());
	const std::optional<std::uint64_t> lobby = net::steam::connect_lobby(line);
	if (lobby && *lobby == 0)
	{
		core::log::warn("net: ignoring +connect_lobby: no lobby id follows it in '{}'", line);
		return std::nullopt;
	}
	return lobby;
}

} // namespace

net::Session* install_network(const Settings& settings, std::string game_build, const core::pe::Image& exe)
{
	net::Identity identity;
	identity.mod_version = std::format("{}", core::mod_version());
	identity.game_build = std::move(game_build);
	identity.player_name = &net::steam::persona_name;

	net::Options options;
	options.max_players = settings.net.max_players;
	options.look_up_public_ip = settings.net.look_up_public_ip;
	options.join_approval = true;

	if (const auto hooked = install_steam_hook(exe); !hooked)
	{
		core::log::warn("steam: {}; co-op over Steam is off, by IP still works", hooked.error());
		net::steam::disable(hooked.error());
	}
	// The first game-thread task runs at the engine's first tick
	ue::runtime::post_to_game_thread(&net::steam::engine_started);

	auto created = net::Session::create(std::move(identity), options);
	if (!created)
	{
		core::log::warn("net: networking is off: {}", created.error());
		return nullptr;
	}
	core::log::info("net: ready, up to {} players", options.max_players);
	net::Session* const session = created->release(); // never destroyed: its thread runs until the process exits
	if (const auto lobby = connect_lobby_argument())
	{
		core::log::info("net: started for Steam lobby {}", *lobby);
		session->join_steam_lobby(*lobby);
	}
	return session;
}

} // namespace e33::mod
