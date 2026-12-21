#include "presence.hpp"

#include <e33/core/log.hpp>
#include <e33/game/battle_view.hpp>
#include <e33/game/coop.hpp>
#include <e33/net/discord.hpp>
#include <e33/net/session.hpp>
#include <e33/net/steam.hpp>
#include <e33/ue/runtime.hpp>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace e33::mod::presence
{

namespace
{

// The mod's own Discord application, whose name Discord shows as "Playing ..."
constexpr std::string_view discord_application = "1570668966198775838";

struct Ticked
{
	net::Session& session;
	game::Coop& coop;
	Tracker tracker;
	std::unique_ptr<net::discord::Client> discord; // null when its thread could not start
};

std::int64_t unix_now()
{
	return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
		.count();
}

void tick(Ticked& ticked)
{
	const std::shared_ptr<const net::SessionView> session = ticked.session.view();
	const std::shared_ptr<const game::CoopView> coop = ticked.coop.view();
	const std::shared_ptr<const game::BattleView> battle = ticked.coop.battle_view();
	const std::optional<ui::Presence> now
		= ui::presence(*session, coop.get(), battle.get(), ticked.tracker.start(session->session_id, unix_now()));
	if (!ticked.tracker.changed(now))
	{
		return;
	}
	if (now)
	{
		core::log::info(
			"presence: {} · {} (party {}, {} players)", now->details, now->state, now->party_id, now->party_size);
		net::steam::set_rich_presence(net::steam::rich_presence_keys(net::steam::RichPresence{
			.status = now->details,
			.group = now->party_id,
			.group_size = now->party_size,
			.lobby = now->steam_lobby,
		}));
		if (ticked.discord)
		{
			ticked.discord->set(net::discord::Activity{
				.details = now->details,
				.state = now->state,
				.party_id = now->party_id,
				.start = now->start,
			});
		}
	}
	else
	{
		core::log::info("presence: none");
		net::steam::set_rich_presence({});
		if (ticked.discord)
		{
			ticked.discord->set(std::nullopt);
		}
	}
}

} // namespace

void install(net::Session& session, game::Coop& coop)
{
	// Lives as long as the process: a tick callback uses it
	auto discord = net::discord::Client::create({ .client_id = std::string(discord_application) });
	if (!discord)
	{
		core::log::warn("presence: no Discord status: {}", discord.error());
	}
	auto* ticked = new Ticked{
		.session = session,
		.coop = coop,
		.tracker = {},
		.discord = discord ? std::move(*discord) : nullptr,
	};
	ue::runtime::post_to_game_thread(
		[ticked]
		{
			ue::runtime::add_tick(
				[ticked]
				{
					tick(*ticked);
				});
		});
}

} // namespace e33::mod::presence
