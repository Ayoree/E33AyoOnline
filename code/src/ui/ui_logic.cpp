#include "ui_logic.hpp"

#include "text.hpp"

#include <e33/net/hash.hpp>

#include <dxgi.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

namespace e33::ui
{

bool should_swallow(UINT msg, bool visible, bool want_keyboard) noexcept
{
	if (!visible)
	{
		return false;
	}
	if (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST)
	{
		return true;
	}
	if (msg >= WM_KEYFIRST && msg <= WM_KEYLAST)
	{
		return want_keyboard;
	}
	return false;
}

bool should_swallow_raw(DWORD type, bool visible) noexcept
{
	return visible && type == RIM_TYPEMOUSE;
}

double resolve_scale(double size, UINT dpi) noexcept
{
	return size * (dpi != 0 ? static_cast<double>(dpi) / 96.0 : 1.0);
}

bool key_pressed(UINT msg, LPARAM lparam) noexcept
{
	constexpr LPARAM was_down = LPARAM{ 1 } << 30;
	return msg == WM_KEYDOWN && (lparam & was_down) == 0;
}

int physical_key(WPARAM vk, LPARAM lparam) noexcept
{
	const bool extended = (lparam & (LPARAM{ 1 } << 24)) != 0;
	auto code = static_cast<int>((lparam >> 16) & 0xFF);
	if (code == 0)
	{
		// The navigation keys' virtual keys give the numpad's codes, which the extended bit tells apart
		code = static_cast<int>(MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC_EX));
	}
	return extended && code != 0 ? 0xE000 | (code & 0xFF) : code;
}

bool menu_key_toggles(bool visible, bool typing) noexcept
{
	return !visible || !typing;
}

Captured capture_key(int key, int other) noexcept
{
	if (key == 0x01)
	{
		return Captured::cancel;
	}
	if (key != 0 && key == other)
	{
		return Captured::other;
	}
	return menu_key_allowed(key) ? Captured::taken : Captured::refused;
}

GameOverTexts game_over_texts()
{
	return { tr(text::leave_question), tr(text::yes), tr(text::no) };
}

GameOverEscape game_over_escape(UINT msg, WPARAM vk, LPARAM lparam, bool waiting, bool visible) noexcept
{
	if (!waiting || vk != VK_ESCAPE || (msg != WM_KEYDOWN && msg != WM_KEYUP))
	{
		return GameOverEscape::pass;
	}
	return key_pressed(msg, lparam) && !visible ? GameOverEscape::toggle : GameOverEscape::swallow;
}

std::string size_label(double size)
{
	return std::format("{}%", std::lround(size * 100.0));
}

bool is_russian_tag(std::string_view tag) noexcept
{
	return tag.size() >= 2 && std::tolower(static_cast<unsigned char>(tag[0])) == 'r'
		   && std::tolower(static_cast<unsigned char>(tag[1])) == 'u' && (tag.size() == 2 || tag[2] == '-');
}

bool resolve_russian(Language chosen, bool game_russian, bool cyrillic) noexcept
{
	return cyrillic && (chosen == Language::russian || (chosen == Language::automatic && game_russian));
}

std::string language_label(Language language, bool game_russian, bool cyrillic)
{
	switch (language)
	{
		case Language::automatic:
			return tr(text::automatic_language,
				resolve_russian(Language::automatic, game_russian, cyrillic) ? "Русский" : "English");
		case Language::english:
			return "English";
		case Language::russian:
			return cyrillic ? "Русский" : "Russian";
	}
	return {};
}

std::vector<std::uint16_t> latin_cyrillic_ranges()
{
	return {
		0x0020,
		0x00FF, // Basic Latin and Latin-1 Supplement
		0x0400,
		0x052F, // Cyrillic and Cyrillic Supplement
		0x2DE0,
		0x2DFF, // Cyrillic Extended-A
		0xA640,
		0xA69F, // Cyrillic Extended-B
		0,
	};
}

SessionControls session_controls(const net::SessionView& view) noexcept
{
	SessionControls controls;
	switch (view.status)
	{
		case net::Status::idle:
		case net::Status::ended:
			controls.host_and_join = true;
			controls.host_steam = view.steam.state == net::SteamState::State::ready;
			controls.end_reason = view.status == net::Status::ended && view.end_reason != net::EndReason::none
								  && view.end_reason != net::EndReason::left;
			break;
		case net::Status::resolving:
		case net::Status::connecting:
			controls.cancel = true;
			break;
		case net::Status::awaiting_approval:
			controls.cancel = true;
			controls.waiting = true;
			break;
		case net::Status::connected:
		case net::Status::reconnecting:
			controls.leave = true;
			break;
		case net::Status::hosting:
			controls.close = true;
			controls.invite = view.transport == net::TransportKind::steam
							  && view.steam_lobby.state == net::SteamLobby::State::ready;
			break;
	}
	return controls;
}

std::string end_reason_text(net::EndReason reason, std::string_view detail)
{
	using net::EndReason;
	switch (reason)
	{
		case EndReason::none:
		case EndReason::left:
			return {};
		case EndReason::host_closed:
			return tr(text::end_host_closed);
		case EndReason::timeout:
			return tr(text::end_timeout);
		case EndReason::unreachable:
			return tr(text::end_unreachable, detail);
		case EndReason::address_invalid:
			return tr(text::end_address_invalid, detail);
		case EndReason::address_not_found:
			return tr(text::end_address_not_found, detail);
		case EndReason::bind_failed:
			return tr(text::end_bind_failed, detail);
		case EndReason::rejected_protocol:
			return tr(text::end_rejected_protocol, detail);
		case EndReason::rejected_mod_version:
			return tr(text::end_rejected_mod_version, detail);
		case EndReason::rejected_game_build:
			return tr(text::end_rejected_game_build, detail);
		case EndReason::rejected_full:
			return tr(text::end_full);
		case EndReason::protocol_error:
			return tr(text::end_protocol_error);
		case EndReason::receive_overflow:
			return tr(text::end_receive_overflow);
		case EndReason::declined:
			return tr(text::end_declined);
		case EndReason::host_busy:
			return tr(text::end_host_busy);
		case EndReason::no_free_character:
			return tr(text::end_no_free_character);
		case EndReason::steam_unavailable:
			return tr(text::end_steam_unavailable, detail);
		case EndReason::lobby_create_failed:
			return tr(text::end_lobby_create_failed, detail);
		case EndReason::lobby_join_failed:
			return tr(text::end_lobby_join_failed, detail);
		case EndReason::reconnect_failed:
			return tr(text::end_reconnect_failed, detail);
	}
	return {};
}

PauseEntry pause_entry(const net::SessionView& view)
{
	using Action = PauseEntry::Action;
	switch (view.status)
	{
		case net::Status::idle:
		case net::Status::ended:
			switch (view.steam.state)
			{
				case net::SteamState::State::ready:
					return { Action::host_steam, true, tr(text::open_lobby) };
				case net::SteamState::State::waiting:
					return { Action::host_steam, false, tr(text::open_lobby) };
				case net::SteamState::State::unavailable:
					return { Action::host_ip, true, tr(text::open_lobby) };
			}
			break;
		case net::Status::hosting:
			if (view.transport == net::TransportKind::steam)
			{
				return { Action::invite,
					view.steam_lobby.state == net::SteamLobby::State::ready && view.steam.overlay_enabled,
					tr(text::invite_friends) };
			}
			break;
		case net::Status::resolving:
		case net::Status::connecting:
		case net::Status::awaiting_approval:
		case net::Status::connected:
		case net::Status::reconnecting:
			break;
	}
	return {};
}

std::string steam_host_hint(const net::SteamState& steam)
{
	switch (steam.state)
	{
		case net::SteamState::State::ready:
			return {};
		case net::SteamState::State::waiting:
			return tr(text::waiting_for_steam);
		case net::SteamState::State::unavailable:
			return tr(text::steam_unavailable, steam.reason);
	}
	return {};
}

std::string join_request_text(const net::JoinRequestView& request)
{
	if (request.steam)
	{
		const std::string& name = request.steam_name.empty() ? request.name : request.steam_name;
		return tr(request.on_friends_list ? text::request_friend : text::request_not_friend, name);
	}
	return tr(text::request_by_ip, request.name, request.address);
}

std::string key_name(int key)
{
	if (key == 0)
	{
		return tr(text::no_key);
	}
	// The main block's rows by scan code, as a US keyboard labels them
	constexpr std::array<std::pair<int, std::string_view>, 4> rows{ {
		{ 0x02, "1234567890-=" },
		{ 0x10, "QWERTYUIOP[]" },
		{ 0x1E, "ASDFGHJKL;'" },
		{ 0x2C, "ZXCVBNM,./" },
	} };
	for (const auto& [first, labels] : rows)
	{
		if (key >= first && key < first + static_cast<int>(labels.size()))
		{
			return std::string(1, labels[static_cast<std::size_t>(key - first)]);
		}
	}
	switch (key)
	{
		case 0x29:
			return "~";
		case 0x2B:
		case 0x56: // the key beside the left Shift on a European keyboard
			return "\\";
		case 0x0E:
			return "Backspace";
		case 0x0F:
			return "Tab";
		case 0x1C:
			return "Enter";
		case 0x39:
			return tr(text::key_space);
		case 0x3A:
			return "Caps Lock";
		case 0x45:
			return "Pause";
		case 0x46:
			return "Scroll Lock";
		case 0x37:
			return "Num *";
		case 0x4A:
			return "Num -";
		case 0x4E:
			return "Num +";
		case 0x53:
			return "Num .";
		case 0x52:
			return "Num 0";
		case 0x4F:
		case 0x50:
		case 0x51:
			return std::format("Num {}", key - 0x4F + 1);
		case 0x4B:
		case 0x4C:
		case 0x4D:
			return std::format("Num {}", key - 0x4B + 4);
		case 0x47:
		case 0x48:
		case 0x49:
			return std::format("Num {}", key - 0x47 + 7);
		case 0x57:
			return "F11";
		case 0x58:
			return "F12";
		case 0x76:
			return "F24";
		case 0xE01C:
			return "Num Enter";
		case 0xE035:
			return "Num /";
		case 0xE037:
			return "Print Screen";
		case 0xE045:
			return "Num Lock";
		case 0xE047:
			return "Home";
		case 0xE04F:
			return "End";
		case 0xE049:
			return "Page Up";
		case 0xE051:
			return "Page Down";
		case 0xE052:
			return "Insert";
		case 0xE053:
			return "Delete";
		case 0xE048:
			return tr(text::key_up);
		case 0xE050:
			return tr(text::key_down);
		case 0xE04B:
			return tr(text::key_left);
		case 0xE04D:
			return tr(text::key_right);
		case 0xE05D:
			return tr(text::key_menu);
		default:
			break;
	}
	if (key >= 0x3B && key <= 0x44)
	{
		return std::format("F{}", key - 0x3B + 1);
	}
	if (key >= 0x64 && key <= 0x6E)
	{
		return std::format("F{}", key - 0x64 + 13);
	}
	return tr(text::key_code, key);
}

std::string player_name(const net::SessionView& view, std::uint8_t player)
{
	const auto found = std::ranges::find(view.players, player, &net::PlayerView::id);
	return found != view.players.end() ? found->name : tr(text::numbered_player, player);
}

bool can_teleport_to(
	const net::SessionView& session, const game::CoopView& coop, const net::PlayerView& player) noexcept
{
	return (session.status == net::Status::hosting || session.status == net::Status::connected) && coop.available
		   && player.id != session.local_id && !player.away && std::ranges::contains(coop.teleport_targets, player.id);
}

std::string join_notice_text(
	const std::vector<net::JoinRequestView>& requests, std::string_view key, std::string_view accept)
{
	if (requests.empty())
	{
		return {};
	}
	const net::JoinRequestView& first = requests.front();
	const std::string& name = first.steam_name.empty() ? first.name : first.steam_name;
	if (!accept.empty())
	{
		return requests.size() > 1 ? tr(text::join_request_more_accept, name, requests.size() - 1, accept, key)
								   : tr(text::join_request_one_accept, name, accept, key);
	}
	return requests.size() > 1 ? tr(text::join_request_more, name, requests.size() - 1, key)
							   : tr(text::join_request_one, name, key);
}

const net::JoinRequestView* accept_key_request(const net::SessionView& view, int max_players) noexcept
{
	if (view.status != net::Status::hosting || view.join_requests.empty()
		|| view.players.size() >= static_cast<std::size_t>(max_players))
	{
		return nullptr;
	}
	return &view.join_requests.front();
}

std::string busy_text(game::Busy busy)
{
	switch (busy)
	{
		case game::Busy::none:
		case game::Busy::count:
			return {};
		case game::Busy::no_game:
			return tr(text::busy_no_game);
		case game::Busy::battle:
			return tr(text::busy_battle);
		case game::Busy::map_change:
			return tr(text::busy_map_change);
		case game::Busy::area_change:
			return tr(text::busy_area_change);
		case game::Busy::save_or_load:
			return tr(text::busy_saving);
		case game::Busy::game_action:
			return tr(text::busy_scene);
		case game::Busy::dialogue:
			return tr(text::busy_dialogue);
		case game::Busy::menu:
			return tr(text::busy_menu);
		case game::Busy::not_on_ground:
			return tr(text::busy_mid_air);
	}
	return {};
}

std::string load_failure_text(game::LoadResult result)
{
	switch (result)
	{
		case game::LoadResult::ok:
		case game::LoadResult::count:
			return {};
		case game::LoadResult::bad_header:
			return tr(text::load_bad_header);
		case game::LoadResult::rejected:
			return tr(text::load_rejected);
		case game::LoadResult::failed:
			return tr(text::load_failed);
		case game::LoadResult::content_missing:
			return tr(text::load_content_missing);
		case game::LoadResult::timeout:
			return tr(text::load_timeout);
	}
	return {};
}

std::string domains_text(std::uint8_t domains)
{
	static constexpr std::array<const Label*, game::domain_count> names{ &text::domain_party, &text::domain_inventory,
		&text::domain_world, &text::domain_story };
	std::string joined;
	for (std::size_t d = 0; d < names.size(); ++d)
	{
		if ((domains & (1u << d)) != 0)
		{
			joined += (joined.empty() ? "" : ", ") + std::string(tr(*names[d]));
		}
	}
	return joined;
}

std::string client_game_text(const game::CoopView& view, std::string_view host, double received)
{
	using game::ClientState;
	switch (view.state)
	{
		case ClientState::idle:
			return view.failure != game::LoadResult::ok ? tr(text::could_not_join, load_failure_text(view.failure))
														: std::string();
		case ClientState::waiting:
			if (view.host_state == game::HostState::loading)
			{
				return received >= 0.0 ? tr(text::receiving_game_part, host, static_cast<int>(received * 100.0))
									   : tr(text::receiving_game, host);
			}
			if (view.host_state == game::HostState::waiting_safe && view.busy != game::Busy::none)
			{
				return tr(text::waiting_for_busy, host, busy_text(view.busy));
			}
			return tr(text::waiting_for, host);
		case ClientState::loading:
			return tr(text::loading_game, host);
		case ClientState::checking:
			return tr(text::checking);
		case ClientState::in_game:
			return view.out_of_sync ? tr(text::out_of_sync_with, host, domains_text(view.differing))
									: tr(text::in_game_of, host);
		case ClientState::leaving:
			return view.failure != game::LoadResult::ok
					   ? tr(text::could_not_join_returning, load_failure_text(view.failure))
					   : std::string(tr(text::returning_to_title));
	}
	return {};
}

std::string host_player_game_text(const game::CoopView::Player& player, game::Busy busy)
{
	switch (player.state)
	{
		case game::HostState::preparing:
			return tr(text::player_joining);
		case game::HostState::waiting_safe:
			return busy == game::Busy::none ? std::string(tr(text::player_joining))
											: tr(text::joining_waiting_for_you, busy_text(busy));
		case game::HostState::loading:
			return tr(text::loading_your_game);
		case game::HostState::in_game:
			return tr(text::in_your_game);
		case game::HostState::out_of_sync:
			return player.failure != game::LoadResult::ok ? tr(text::could_not_load, load_failure_text(player.failure))
														  : tr(text::out_of_sync, domains_text(player.differing));
		case game::HostState::count:
			break;
	}
	return {};
}

std::string paused_notice_text(const game::CoopView& view, const std::vector<std::string>& names)
{
	if (!view.paused)
	{
		return {};
	}
	if (view.role == game::CoopView::Role::client)
	{
		return tr(text::others_loading_paused);
	}
	std::string joined;
	for (const std::string& name : names)
	{
		joined += (joined.empty() ? "" : ", ") + name;
	}
	if (joined.empty())
	{
		return tr(text::someone_joining_paused);
	}
	return tr(names.size() > 1 ? text::many_joining_paused : text::one_joining_paused, joined);
}

std::vector<CornerNotice> travel_notices(
	const game::CoopView& view, const std::function<std::string(std::uint8_t)>& name)
{
	using Kind = CornerNotice::Kind;
	std::vector<CornerNotice> lines;
	if (view.travel_requested)
	{
		lines.push_back({ Kind::waiting, tr(text::travel_waiting_for_host) });
	}
	if (view.travel_pending)
	{
		lines.push_back({ Kind::waiting, tr(text::travel_pending, name(view.travel_pending->requester)) });
	}
	return lines;
}

namespace
{

std::optional<std::uint8_t> followed_by(const game::CoopView& view, std::uint8_t player)
{
	const auto found = std::ranges::find(view.watching, player, &std::pair<std::uint8_t, std::uint8_t>::first);
	return found != view.watching.end() ? std::optional(found->second) : std::nullopt;
}

} // namespace

std::string watching_text(
	const game::CoopView& view, std::uint8_t player, const std::function<std::string(std::uint8_t)>& name)
{
	const auto followed = followed_by(view, player);
	return followed ? tr(text::watching, name(*followed)) : std::string();
}

namespace
{

std::string joined_names(std::span<const std::uint8_t> players, const std::function<std::string(std::uint8_t)>& name)
{
	std::string joined;
	for (const std::uint8_t player : players)
	{
		joined += (joined.empty() ? "" : ", ") + name(player);
	}
	return joined;
}

} // namespace

std::vector<CornerNotice> cinematic_notices(
	const game::CoopView& view, std::uint8_t local, const std::function<std::string(std::uint8_t)>& name)
{
	using Part = game::CinematicsView::Part;
	using Kind = CornerNotice::Kind;
	std::vector<CornerNotice> lines;
	for (const game::CinematicsView::Taking& taking : view.cinematics.taking)
	{
		if (taking.part == Part::pending)
		{
			lines.push_back({ Kind::waiting, tr(text::cutscene_pending, name(taking.origin)) });
			continue;
		}
		std::vector<std::uint8_t> waiting;
		std::ranges::copy_if(taking.waiting, std::back_inserter(waiting),
			[&](std::uint8_t player)
			{
				return player != local;
			});
		if (taking.part == Part::held && !waiting.empty())
		{
			lines.push_back(
				{ Kind::waiting, tr(waiting.size() > 1 ? text::cutscene_waiting_many : text::cutscene_waiting_one,
									 joined_names(waiting, name)) });
		}
		if (taking.paused && taking.paused_by != local)
		{
			lines.push_back({ Kind::waiting, tr(text::cutscene_paused_by, name(taking.paused_by)) });
		}
	}
	return lines;
}

std::string skip_vote_text(const game::CoopView& view)
{
	for (const game::CinematicsView::Taking& taking : view.cinematics.taking)
	{
		const auto voters = std::ranges::count_if(taking.participants, &game::CinematicsView::Participant::voted);
		if (voters != 0)
		{
			return tr(text::cutscene_skip_votes, static_cast<std::size_t>(voters), taking.participants.size());
		}
	}
	return {};
}

std::vector<CornerNotice> dialogue_notices(
	const game::CoopView& view, const game::BattleView* battle, const std::function<std::string(std::uint8_t)>& name)
{
	using Kind = CornerNotice::Kind;
	std::vector<CornerNotice> lines;
	// The game's overlay keeps its own prompts hidden: the watch's way out is named here
	const bool watch_holds
		= view.dialogues.watching && !view.dialogues.suspended
		  && std::ranges::any_of(view.dialogues.views,
			  [&](const game::DialoguesView::Shown& shown)
			  {
				  return shown.talker == *view.dialogues.watching && shown.step != game::DialoguesView::Step::ended;
			  });
	if (view.dialogues.native || watch_holds)
	{
		lines.push_back({ Kind::waiting, tr(text::watch_leave) });
	}
	if (battle == nullptr)
	{
		return lines;
	}
	if (battle->story_battle_asked)
	{
		lines.push_back({ Kind::waiting, tr(text::story_battle_waiting, name(net::host_player)) });
	}
	for (const std::uint8_t player : battle->story_battles)
	{
		lines.push_back({ Kind::waiting, tr(text::story_battle_held, name(player)) });
	}
	return lines;
}

std::vector<DialoguePanel> dialogue_panels(const game::CoopView& view, bool in_battle, std::uint8_t local,
	const std::function<std::string(std::uint8_t)>& name)
{
	using Step = game::DialoguesView::Step;
	std::vector<DialoguePanel> panels;
	const auto own = std::ranges::find_if(view.dialogues.views,
		[&](const game::DialoguesView::Shown& shown)
		{
			return shown.talker == local && shown.step != Step::ended;
		});
	const bool own_dialogue = own != view.dialogues.views.end();
	// This machine's own dialogue holds the game's UI input too, but is no menu until its merchant or selector opens
	const bool menu = view.menu_open || (view.ui_input && !own_dialogue)
					  || (own_dialogue && (own->step == Step::trading || own->step == Step::characters));
	if (in_battle || menu)
	{
		return panels;
	}
	const bool collapsed = view.cinematics.here || own_dialogue;
	for (const game::DialoguesView::Shown& shown : view.dialogues.views)
	{
		if (shown.talker == local || shown.step == Step::ended)
		{
			continue;
		}
		const bool watch_holds = view.dialogues.watching == shown.talker && !view.dialogues.suspended;
		// The game's own overlay shows it
		if (watch_holds && view.dialogues.native)
		{
			continue;
		}
		DialoguePanel& panel = panels.emplace_back();
		panel.title
			= tr(shown.kind == game::DialoguesView::Kind::question ? text::dialogue_asked : text::dialogue_talking,
				name(shown.talker));
		if (collapsed && !watch_holds)
		{
			panel.collapsed = true;
			continue;
		}
		panel.speaker = shown.speaker;
		panel.line = shown.line;
		switch (shown.step)
		{
			case Step::choice:
				panel.choices = shown.choices;
				panel.picked = shown.picked;
				break;
			case Step::characters:
				panel.step = tr(text::dialogue_choosing_characters);
				break;
			case Step::trading:
				panel.step = tr(text::dialogue_trading);
				break;
			case Step::battle:
				panel.step = tr(text::dialogue_in_battle);
				break;
			case Step::ended:
			case Step::line:
				break;
		}
	}
	return panels;
}

DialogueDisplay dialogue_display(std::span<const DialoguePanel> panels)
{
	DialogueDisplay display;
	for (const DialoguePanel& panel : panels)
	{
		if (panel.collapsed)
		{
			display.banner.push_back(panel.title);
			continue;
		}
		std::vector<std::string> lines;
		if (!panel.line.empty())
		{
			lines.push_back(
				panel.speaker.empty() ? panel.line : tr(text::dialogue_speaker_line, panel.speaker, panel.line));
		}
		for (std::size_t c = 0; c < panel.choices.size(); ++c)
		{
			lines.push_back(
				std::format("{} {}", static_cast<std::int32_t>(c) == panel.picked ? ">" : "-", panel.choices[c]));
		}
		if (!panel.step.empty())
		{
			lines.push_back(panel.step);
		}
		game::DialogueSubtitle& subtitle = display.subtitles.emplace_back();
		subtitle.header = panel.title;
		for (const std::string& line : lines)
		{
			if (!subtitle.body.empty())
			{
				subtitle.body += '\n';
			}
			subtitle.body += line;
		}
	}
	return display;
}

std::string turn_line_text(const game::BattleView& battle, const std::function<std::string(std::uint8_t)>& name)
{
	if (!battle.active)
	{
		return {};
	}
	std::string line;
	if (battle.owner && !battle.own_turn)
	{
		line = tr(text::turn_of, name(*battle.owner), battle.character);
	}
	if (battle.waiting_for)
	{
		line += (line.empty() ? "" : "\n") + tr(text::turn_waiting_for, name(*battle.waiting_for));
	}
	return line;
}

std::string walker_text(std::string_view character, std::string_view stand_in)
{
	std::string text(character.empty() ? "-" : character);
	if (!stand_in.empty())
	{
		text += std::format(", standing in as {}", stand_in);
	}
	return text;
}

namespace
{

std::uint64_t seconds_left(std::uint64_t until_us, std::uint64_t now_us)
{
	return until_us > now_us ? (until_us - now_us + 999'999) / 1'000'000 : 0;
}

} // namespace

std::string reconnecting_text(std::string_view host, std::uint64_t until_us, std::uint64_t now_us)
{
	return tr(text::reconnecting, host, seconds_left(until_us, now_us));
}

std::string away_text(std::uint64_t until_us, std::uint64_t now_us)
{
	return until_us == 0 ? std::string(tr(text::away)) : tr(text::away_for, seconds_left(until_us, now_us));
}

std::vector<CornerNotice> ConnectionNotices::update(
	const net::SessionView& view, std::string_view host, std::uint64_t now_us)
{
	const bool reconnecting = view.status == net::Status::reconnecting;
	if (m_reconnecting && view.status == net::Status::connected)
	{
		m_shown.push_back({ tr(text::reconnected), now_us + travel_notice_us });
	}
	m_reconnecting = reconnecting;

	const bool in_session = view.status == net::Status::hosting || view.status == net::Status::connected
							|| view.status == net::Status::reconnecting;
	if (!in_session)
	{
		m_away.clear();
		m_roster.reset();
	}
	// A client's roster cut by its own drop is not the others leaving: what changed shows once the host's comes again
	else if (view.roster_current)
	{
		const bool first = !m_roster;
		const auto show = [&](std::string text)
		{
			if (!first)
			{
				m_shown.push_back({ std::move(text), now_us + travel_notice_us });
			}
		};
		std::vector<net::PlayerId> away;
		std::vector<Known> roster;
		for (const net::PlayerView& player : view.players)
		{
			const bool was = std::ranges::contains(m_away, player.id);
			if (player.away && !was)
			{
				show(tr(text::player_dropped, player.name, net::reconnect_window_us / 60'000'000));
			}
			else if (!player.away && was)
			{
				show(tr(text::player_back, player.name));
			}
			if (player.away)
			{
				away.push_back(player.id);
			}
			if (player.is_local)
			{
				continue;
			}
			if (!first && !std::ranges::contains(*m_roster, player.id, &Known::id))
			{
				show(tr(text::player_joined, player.name));
			}
			roster.push_back({ player.id, player.name });
		}
		if (!first)
		{
			for (const Known& known : *m_roster)
			{
				if (!std::ranges::contains(roster, known.id, &Known::id))
				{
					show(tr(text::player_left, known.name));
				}
			}
		}
		m_away = std::move(away);
		m_roster = std::move(roster);
	}
	std::erase_if(m_shown,
		[&](const Shown& shown)
		{
			return now_us >= shown.until_us;
		});

	std::vector<CornerNotice> lines;
	if (reconnecting)
	{
		lines.push_back({ CornerNotice::Kind::waiting, tr(text::host_connection_lost, host) });
	}
	for (const Shown& shown : m_shown)
	{
		lines.push_back({ CornerNotice::Kind::news, shown.text });
	}
	return lines;
}

std::vector<CornerNotice> corner_notices(const net::SessionView& session, const game::CoopView* coop,
	const game::BattleView* battle, std::string_view key, std::vector<CornerNotice> connection, std::string_view accept)
{
	using Kind = CornerNotice::Kind;
	std::vector<CornerNotice> lines;
	const auto add = [&](Kind kind, std::string text)
	{
		if (!text.empty())
		{
			lines.push_back({ kind, std::move(text) });
		}
	};
	const auto append = [&](std::vector<CornerNotice> more)
	{
		std::ranges::move(more, std::back_inserter(lines));
	};
	const auto name = [&](std::uint8_t player)
	{
		return player_name(session, player);
	};

	add(Kind::answer, join_notice_text(session.join_requests, key, accept));
	append(std::move(connection));
	if (coop != nullptr)
	{
		std::vector<std::string> joining;
		for (const game::CoopView::Player& player : coop->players)
		{
			if (player.state == game::HostState::waiting_safe || player.state == game::HostState::loading)
			{
				if (const auto found = std::ranges::find(session.players, player.id, &net::PlayerView::id);
					found != session.players.end())
				{
					joining.push_back(found->name);
				}
			}
		}
		add(Kind::waiting, paused_notice_text(*coop, joining));
		append(travel_notices(*coop, name));
		append(cinematic_notices(*coop, session.local_id, name));
		append(dialogue_notices(*coop, battle, name));
		if (coop->game_over_line)
		{
			add(Kind::waiting, tr(text::waiting_for_host));
		}
	}
	std::ranges::stable_sort(lines, {}, &CornerNotice::kind);
	return lines;
}

std::string wait_banner_text(std::string_view turn_line, std::span<const CornerNotice> lines)
{
	std::string text;
	const auto add = [&](std::string_view line)
	{
		if (!line.empty())
		{
			text += (text.empty() ? "" : "\n") + std::string(line);
		}
	};
	for (const CornerNotice& line : lines)
	{
		if (line.kind == CornerNotice::Kind::answer)
		{
			add(line.text);
		}
	}
	add(turn_line);
	for (const CornerNotice& line : lines)
	{
		if (line.kind == CornerNotice::Kind::waiting)
		{
			add(line.text);
		}
	}
	return text;
}

std::optional<Presence> presence(const PresenceInput& input)
{
	const net::SessionView* session = input.session;
	if (!input.enabled || session == nullptr
		|| (session->status != net::Status::hosting && session->status != net::Status::connected
			&& session->status != net::Status::reconnecting))
	{
		return std::nullopt;
	}
	const game::CoopView* coop = input.coop;
	const auto own_dialogue = [&]
	{
		return std::ranges::any_of(coop->dialogues.views,
			[&](const game::DialoguesView::Shown& shown)
			{
				return shown.talker == session->local_id && shown.step != game::DialoguesView::Step::ended;
			});
	};
	Presence out;
	if (input.battle != nullptr && input.battle->active)
	{
		out.details = input.battle->enemy.empty() ? std::string(tr(text::presence_battle))
												  : tr(text::presence_fighting, input.battle->enemy);
	}
	else if (coop != nullptr && coop->cinematics.here)
	{
		out.details = tr(text::presence_cutscene);
	}
	else if (coop != nullptr && ((coop->dialogues.watching && !coop->dialogues.suspended) || own_dialogue()))
	{
		out.details = tr(text::presence_dialogue);
	}
	else if (coop != nullptr && coop->level.type == game::LevelType::camp)
	{
		out.details = tr(text::presence_camp);
	}
	else if (coop != nullptr && coop->level.type == game::LevelType::world_map)
	{
		out.details = tr(text::presence_world_map);
	}
	else if (coop != nullptr && coop->level.type == game::LevelType::exploration && !coop->level.name.empty())
	{
		out.details = tr(text::presence_area, coop->level.name);
	}
	else
	{
		out.details = tr(text::presence_default);
	}
	out.party_size = std::max<std::size_t>(session->players.size(), 1);
	out.state = tr(text::presence_party, out.party_size);
	if (session->session_id != 0)
	{
		std::array<std::byte, sizeof(session->session_id)> bytes;
		std::memcpy(bytes.data(), &session->session_id, bytes.size());
		out.party_id = std::format("{:016x}", net::xxh64(bytes));
	}
	out.start = input.start;
	if (session->status == net::Status::hosting && session->transport == net::TransportKind::steam
		&& session->steam_lobby.state == net::SteamLobby::State::ready)
	{
		out.steam_lobby = session->steam_lobby.id;
	}
	return out;
}

std::vector<ToastNotice> transient_toasts(const net::SessionView& session, const game::CoopView* coop,
	const game::BattleView* battle, std::span<const std::string> connection_news, std::uint64_t now_us)
{
	using Kind = game::ToastKind;
	std::vector<ToastNotice> toasts;
	for (const std::string& line : connection_news)
	{
		toasts.push_back({ Kind::news, line });
	}
	if (coop == nullptr)
	{
		return toasts;
	}
	const auto name = [&](std::uint8_t player)
	{
		return player_name(session, player);
	};
	const auto recent = [&](std::uint64_t stamp_us)
	{
		return stamp_us != 0 && now_us - stamp_us < travel_notice_us;
	};

	// The news: a map change any player led, a shared rest or heal, who watches this machine, a cutscene another player
	// plays alone
	if (recent(coop->travel_started_us))
	{
		toasts.push_back({ Kind::news, tr(text::travel_led, name(coop->travel_leader)) });
	}
	if (recent(coop->healed_us))
	{
		toasts.push_back(
			{ Kind::news, tr(coop->healed_rest ? text::player_rested : text::player_healed, name(coop->healed_by)) });
	}
	if (const std::vector<std::uint8_t>& watchers = coop->dialogues.watched_by; !watchers.empty())
	{
		toasts.push_back({ Kind::news,
			tr(watchers.size() > 1 ? text::watched_by_many : text::watched_by_one, joined_names(watchers, name)) });
	}
	if (recent(coop->cinematic_refused_us) && coop->cinematic_refused_origin != session.local_id)
	{
		toasts.push_back({ Kind::news, tr(text::cutscene_alone_other, name(coop->cinematic_refused_origin)) });
	}

	// The refusals: an action of this player's that did not happen
	if (recent(coop->travel_dropped_us))
	{
		switch (coop->travel_dropped)
		{
			case game::TransitionDrop::busy:
				toasts.push_back({ Kind::warning, tr(text::travel_busy) });
				break;
			case game::TransitionDrop::left:
				toasts.push_back({ Kind::warning, tr(text::travel_host_left) });
				break;
			case game::TransitionDrop::destination:
				toasts.push_back({ Kind::warning, tr(text::travel_destination) });
				break;
			case game::TransitionDrop::not_in_game: // the requester is loading the host's game by then
				break;
		}
	}
	if (recent(coop->refused_new_game_plus_us))
	{
		toasts.push_back({ Kind::warning, tr(text::only_host_new_game_plus) });
	}
	if (recent(coop->cinematic_refused_us) && coop->cinematic_refused_origin == session.local_id)
	{
		toasts.push_back({ Kind::warning, tr(text::cutscene_alone_here) });
	}
	if (recent(coop->npc_busy_us))
	{
		toasts.push_back({ Kind::warning, tr(text::npc_busy, name(coop->npc_busy_talker)) });
	}
	if (recent(coop->held_chest_us))
	{
		toasts.push_back({ Kind::warning, tr(text::chest_held) });
	}
	if (recent(coop->party_removal_refused_us))
	{
		toasts.push_back({ Kind::warning, tr(text::only_host_takes_out) });
	}
	if (recent(coop->character_change_refused_us))
	{
		toasts.push_back({ Kind::warning,
			tr(coop->character_change_unowned ? text::only_host_changes_outside : text::only_player_changes) });
	}
	if (recent(coop->picto_take_refused_us))
	{
		toasts.push_back({ Kind::warning, tr(text::worn_by_other) });
	}
	if (recent(coop->teleport_failed_us))
	{
		toasts.push_back({ Kind::warning, tr(text::teleport_failed) });
	}
	if (battle != nullptr && recent(battle->abandon_refused_us))
	{
		toasts.push_back({ Kind::warning, tr(text::only_host_abandon) });
	}
	return toasts;
}

std::vector<ToastNotice> ToastEdges::appeared(std::vector<ToastNotice> current)
{
	std::vector<ToastNotice> fresh;
	for (const ToastNotice& toast : current)
	{
		if (!std::ranges::contains(m_last, toast))
		{
			fresh.push_back(toast);
		}
	}
	m_last = std::move(current);
	return fresh;
}

std::vector<PerfRow> perf_rows(std::span<const core::perf::Listed> sections, const core::perf::Figures& game,
	const core::perf::Figures& render, bool menu_open)
{
	using core::perf::Kind;
	using core::perf::Thread;
	std::vector<PerfRow> rows;
	for (const Thread thread : { Thread::game, Thread::render })
	{
		if (thread == Thread::game)
		{
			rows.push_back({ "game thread", game, false, core::perf::budgets.game_thread_over(game) });
		}
		else
		{
			rows.push_back({ "render thread", render, false, core::perf::budgets.overlay_over(render, menu_open) });
		}
		for (const Kind kind : { Kind::total, Kind::part })
		{
			for (const core::perf::Listed& section : sections)
			{
				if (section.thread == thread && section.kind == kind)
				{
					rows.push_back({ section.name, section.last, kind == Kind::part, false });
				}
			}
		}
	}
	return rows;
}

std::vector<TrafficLine> traffic_lines(std::span<const game::ReplicationView::TrafficRow> rows)
{
	std::vector<TrafficLine> lines;
	lines.reserve(rows.size());
	for (const game::ReplicationView::TrafficRow& row : rows)
	{
		lines.push_back({ row.stream ? std::format("stream {} ({})", *row.stream, row.subsystem) : row.subsystem,
			row.rate.out, row.rate.in });
	}
	std::ranges::stable_sort(lines, std::ranges::greater{},
		[](const TrafficLine& line)
		{
			return line.out + line.in;
		});
	return lines;
}

std::vector<std::uint64_t> HookTimes::roll(std::span<const HookStatsRow> rows, core::perf::Clock::time_point now)
{
	for (Kept& kept : m_rates | std::views::values)
	{
		kept.seen = false;
	}
	std::vector<std::uint64_t> out;
	out.reserve(rows.size());
	for (const HookStatsRow& row : rows)
	{
		Kept& kept = m_rates[row.id];
		kept.seen = true;
		kept.rate.roll(static_cast<std::uint64_t>(row.time.count()), now);
		out.push_back(kept.rate.per_second());
	}
	std::erase_if(m_rates,
		[](const auto& entry)
		{
			return !entry.second.seen;
		});
	return out;
}

bool present_failed(HRESULT result, UINT flags) noexcept
{
	return FAILED(result) && !(result == DXGI_ERROR_WAS_STILL_DRAWING && (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0);
}

namespace
{

struct Named
{
	UINT value;
	std::string_view name;
};

std::string result_text(HRESULT result)
{
	static constexpr std::array<std::pair<HRESULT, std::string_view>, 19> names{ {
		{ DXGI_ERROR_INVALID_CALL, "DXGI_ERROR_INVALID_CALL" },
		{ DXGI_ERROR_NOT_FOUND, "DXGI_ERROR_NOT_FOUND" },
		{ DXGI_ERROR_MORE_DATA, "DXGI_ERROR_MORE_DATA" },
		{ DXGI_ERROR_UNSUPPORTED, "DXGI_ERROR_UNSUPPORTED" },
		{ DXGI_ERROR_DEVICE_REMOVED, "DXGI_ERROR_DEVICE_REMOVED" },
		{ DXGI_ERROR_DEVICE_HUNG, "DXGI_ERROR_DEVICE_HUNG" },
		{ DXGI_ERROR_DEVICE_RESET, "DXGI_ERROR_DEVICE_RESET" },
		{ DXGI_ERROR_WAS_STILL_DRAWING, "DXGI_ERROR_WAS_STILL_DRAWING" },
		{ DXGI_ERROR_FRAME_STATISTICS_DISJOINT, "DXGI_ERROR_FRAME_STATISTICS_DISJOINT" },
		{ DXGI_ERROR_GRAPHICS_VIDPN_SOURCE_IN_USE, "DXGI_ERROR_GRAPHICS_VIDPN_SOURCE_IN_USE" },
		{ DXGI_ERROR_DRIVER_INTERNAL_ERROR, "DXGI_ERROR_DRIVER_INTERNAL_ERROR" },
		{ DXGI_ERROR_NONEXCLUSIVE, "DXGI_ERROR_NONEXCLUSIVE" },
		{ DXGI_ERROR_NOT_CURRENTLY_AVAILABLE, "DXGI_ERROR_NOT_CURRENTLY_AVAILABLE" },
		{ DXGI_ERROR_MODE_CHANGE_IN_PROGRESS, "DXGI_ERROR_MODE_CHANGE_IN_PROGRESS" },
		{ DXGI_ERROR_ACCESS_LOST, "DXGI_ERROR_ACCESS_LOST" },
		{ DXGI_ERROR_ACCESS_DENIED, "DXGI_ERROR_ACCESS_DENIED" },
		{ DXGI_ERROR_NON_COMPOSITED_UI, "DXGI_ERROR_NON_COMPOSITED_UI" },
		{ E_INVALIDARG, "E_INVALIDARG" },
		{ E_OUTOFMEMORY, "E_OUTOFMEMORY" },
	} };
	const auto hex = static_cast<std::uint32_t>(result);
	const auto it = std::ranges::find(names, result, &std::pair<HRESULT, std::string_view>::first);
	return it != names.end() ? std::format("{} (0x{:08X})", it->second, hex) : std::format("0x{:08X}", hex);
}

// "ALLOW_TEARING|DO_NOT_WAIT (0x208)", a bit without a name in hex; "none" for 0
std::string flags_text(UINT flags, std::span<const Named> names)
{
	if (flags == 0)
	{
		return "none";
	}
	std::string text;
	UINT rest = flags;
	for (const Named& named : names)
	{
		if ((flags & named.value) != 0)
		{
			text += text.empty() ? "" : "|";
			text += named.name;
			rest &= ~named.value;
		}
	}
	if (rest != 0)
	{
		text += std::format("{}0x{:X}", text.empty() ? "" : "|", rest);
	}
	return std::format("{} (0x{:X})", text, flags);
}

} // namespace

std::string present_failure_text(const PresentFailure& failure)
{
	static constexpr std::array<Named, 9> present_flags{ {
		{ DXGI_PRESENT_TEST, "TEST" },
		{ DXGI_PRESENT_DO_NOT_SEQUENCE, "DO_NOT_SEQUENCE" },
		{ DXGI_PRESENT_RESTART, "RESTART" },
		{ DXGI_PRESENT_DO_NOT_WAIT, "DO_NOT_WAIT" },
		{ DXGI_PRESENT_STEREO_PREFER_RIGHT, "STEREO_PREFER_RIGHT" },
		{ DXGI_PRESENT_STEREO_TEMPORARY_MONO, "STEREO_TEMPORARY_MONO" },
		{ DXGI_PRESENT_RESTRICT_TO_OUTPUT, "RESTRICT_TO_OUTPUT" },
		{ DXGI_PRESENT_USE_DURATION, "USE_DURATION" },
		{ DXGI_PRESENT_ALLOW_TEARING, "ALLOW_TEARING" },
	} };
	static constexpr std::array<Named, 13> swapchain_flags{ {
		{ DXGI_SWAP_CHAIN_FLAG_NONPREROTATED, "NONPREROTATED" },
		{ DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH, "ALLOW_MODE_SWITCH" },
		{ DXGI_SWAP_CHAIN_FLAG_GDI_COMPATIBLE, "GDI_COMPATIBLE" },
		{ DXGI_SWAP_CHAIN_FLAG_RESTRICTED_CONTENT, "RESTRICTED_CONTENT" },
		{ DXGI_SWAP_CHAIN_FLAG_RESTRICT_SHARED_RESOURCE_DRIVER, "RESTRICT_SHARED_RESOURCE_DRIVER" },
		{ DXGI_SWAP_CHAIN_FLAG_DISPLAY_ONLY, "DISPLAY_ONLY" },
		{ DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT, "FRAME_LATENCY_WAITABLE_OBJECT" },
		{ DXGI_SWAP_CHAIN_FLAG_FOREGROUND_LAYER, "FOREGROUND_LAYER" },
		{ DXGI_SWAP_CHAIN_FLAG_FULLSCREEN_VIDEO, "FULLSCREEN_VIDEO" },
		{ DXGI_SWAP_CHAIN_FLAG_YUV_VIDEO, "YUV_VIDEO" },
		{ DXGI_SWAP_CHAIN_FLAG_HW_PROTECTED, "HW_PROTECTED" },
		{ DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING, "ALLOW_TEARING" },
		{ DXGI_SWAP_CHAIN_FLAG_RESTRICTED_TO_ALL_HOLOGRAPHIC_DISPLAYS, "RESTRICTED_TO_ALL_HOLOGRAPHIC_DISPLAYS" },
	} };
	std::string text = std::format("ui: {} failed: {}, sync interval {}, flags {}, on thread {}",
		failure.present1 ? "Present1" : "Present", result_text(failure.result), failure.sync_interval,
		flags_text(failure.flags, present_flags), failure.thread);
	if (!failure.thread_name.empty())
	{
		text += std::format(" '{}'", failure.thread_name);
	}
	text += failure.fullscreen ? (*failure.fullscreen ? ", fullscreen" : ", windowed") : ", fullscreen state unknown";
	text += failure.swapchain_flags
				? std::format(", swapchain flags {}", flags_text(*failure.swapchain_flags, swapchain_flags))
				: std::string(", swapchain flags unknown");
	if (failure.removed_reason)
	{
		text += std::format(", the device's removed reason {}", result_text(*failure.removed_reason));
	}
	return text;
}

} // namespace e33::ui
