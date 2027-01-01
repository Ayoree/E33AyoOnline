#include "text.hpp"
#include "ui_logic.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace e33::ui;
using namespace std::chrono_literals;
using Catch::Approx;
using NoticeKind = CornerNotice::Kind;
using Lines = std::vector<CornerNotice>;

namespace
{

// The menu in Russian while it lives; the other cases read the English forms.
struct InRussian
{
	InRussian() noexcept
	{
		set_russian_in_force(true);
	}
	~InRussian()
	{
		set_russian_in_force(false);
	}
	InRussian(const InRussian&) = delete;
	InRussian& operator=(const InRussian&) = delete;
};

} // namespace

TEST_CASE(
	"the game gets no mouse while the overlay is shown, and the keyboard only when ImGui does not want it", "[ui]")
{
	CHECK_FALSE(should_swallow(WM_MOUSEMOVE, false, true)); // hidden: nothing is swallowed
	CHECK(should_swallow(WM_LBUTTONDOWN, true, false)); // shown: the game gets no mouse at all
	CHECK(should_swallow(WM_MOUSEMOVE, true, false));
	CHECK(should_swallow(WM_MOUSEWHEEL, true, false));
	CHECK(should_swallow(WM_KEYDOWN, true, true));
	CHECK(should_swallow(WM_CHAR, true, true));
	CHECK_FALSE(should_swallow(WM_KEYDOWN, true, false));
	CHECK_FALSE(should_swallow(WM_PAINT, true, true)); // neither mouse nor keyboard
	CHECK_FALSE(should_swallow(WM_NCLBUTTONDOWN, true, true)); // the window's frame stays the system's

	CHECK(should_swallow_raw(RIM_TYPEMOUSE, true));
	CHECK_FALSE(should_swallow_raw(RIM_TYPEMOUSE, false));
	CHECK_FALSE(should_swallow_raw(RIM_TYPEKEYBOARD, true));
	CHECK_FALSE(should_swallow_raw(RIM_TYPEHID, true));
}

TEST_CASE("the interface's scale is the player's size times the window's DPI over 96", "[ui]")
{
	CHECK(resolve_scale(1.0, 96) == Approx(1.0));
	CHECK(resolve_scale(1.0, 144) == Approx(1.5));
	CHECK(resolve_scale(1.25, 192) == Approx(2.5));
	CHECK(resolve_scale(0.75, 0) == Approx(0.75)); // an unknown DPI counts as 96
}

TEST_CASE("the settings' words, and the menu key's capture: Escape cancels, a key the menu cannot use is not taken",
	"[ui][settings]")
{
	std::vector<std::string> labels;
	for (const double size : sizes)
	{
		labels.push_back(size_label(size));
	}
	CHECK(labels == std::vector<std::string>{ "75%", "100%", "125%", "150%", "175%", "200%" });
	// By what Automatic resolves to; each language named in itself, Russian in Latin letters with no Cyrillic font
	CHECK(language_label(Language::automatic, false, true) == "Automatic (English)");
	CHECK(language_label(Language::automatic, true, true) == "Automatic (Русский)");
	CHECK(language_label(Language::automatic, true, false) == "Automatic (English)");
	CHECK(language_label(Language::english, true, true) == "English");
	CHECK(language_label(Language::russian, false, true) == "Русский");
	CHECK(language_label(Language::russian, false, false) == "Russian");
	{
		const InRussian russian;
		CHECK(language_label(Language::automatic, true, true) == "Автоматически (Русский)");
		CHECK(language_label(Language::english, false, true) == "English");
	}

	// Physical keys: F6, Insert, A, 7, the numpad's 5, the key left of 1, Space, Enter, F24, "/" and the numpad's "/"
	CHECK(capture_key(0x01, default_accept_key) == Captured::cancel);
	for (const int key : { 0x40, 0xE052, 0x1E, 0x08, 0x4C, 0x29, 0x39, 0x1C, 0x76, 0x35, 0xE035 })
	{
		CHECK(capture_key(key, default_accept_key) == Captured::taken);
	}
	// Shift, Ctrl and Alt on each side, an extended key's own Shift, the Windows keys, a press with no key, none
	for (const int key : { 0x2A, 0x36, 0x1D, 0xE01D, 0x38, 0xE038, 0xE02A, 0xE05B, 0xE05C, 0, 0x80, 0xE000, 0xE11D })
	{
		CHECK(capture_key(key, default_accept_key) == Captured::refused);
	}
	// The menu key and the accept key never the same: each capture refuses the other's key and keeps it from doing
	// anything else (the menu key would close the menu, the accept key accept a join), and no accept key refuses
	// nothing more
	CHECK(capture_key(default_accept_key, default_accept_key) == Captured::other);
	CHECK(capture_key(default_menu_key, default_menu_key) == Captured::other);
	CHECK(capture_key(default_menu_key, default_accept_key) == Captured::taken);
	CHECK(capture_key(default_accept_key, 0) == Captured::taken);
	CHECK(capture_key(0x01, default_menu_key) == Captured::cancel);

	// A press's physical key from its lParam's scan code and extended bit, whatever virtual key the layout gave it:
	// the key right of "." types "/" in English (VK_OEM_2) and "." in Russian (VK_OEM_PERIOD)
	CHECK(physical_key(VK_OEM_2, 0x00350001) == 0x35);
	CHECK(physical_key(VK_OEM_PERIOD, 0x00350001) == 0x35);
	CHECK(physical_key(VK_DIVIDE, 0x01350001) == 0xE035);
	CHECK(physical_key(VK_INSERT, 0x01520001) == 0xE052);
	// A press a program sent with no scan code: the active layout's for its virtual key
	CHECK(physical_key(VK_F6, 0x00000001) == 0x40);
	CHECK(physical_key(VK_INSERT, 0x01000001) == 0xE052);
	CHECK(physical_key(VK_INSERT, 0x00000001) == 0x52); // the numpad's 0 with Num Lock off, as Windows takes it
	CHECK(physical_key(VK_LBUTTON, 0x00000001) == 0);

	// A held key's repeats are not presses: the menu toggles once, and a key just taken does not toggle it at once
	CHECK(key_pressed(WM_KEYDOWN, 0x00000001));
	CHECK_FALSE(key_pressed(WM_KEYDOWN, 0x40000001));
	CHECK_FALSE(key_pressed(WM_KEYUP, static_cast<LPARAM>(0xC0000001)));
	CHECK_FALSE(key_pressed(WM_SYSKEYDOWN, 0x20000001));

	// The menu key types a character on some layouts ("." on a Russian one): while a field of the shown menu takes
	// typing, it types there rather than closing the menu
	CHECK(menu_key_toggles(false, false));
	CHECK(menu_key_toggles(false, true));
	CHECK(menu_key_toggles(true, false));
	CHECK_FALSE(menu_key_toggles(true, true));
}

TEST_CASE("the menu's language: the one chosen, the game's under Automatic, English with a font without Cyrillic",
	"[ui][settings]")
{
	for (const std::string_view tag : { "ru", "ru-RU", "RU", "Ru-ru" })
	{
		CHECK(is_russian_tag(tag));
	}
	for (const std::string_view tag : { "en", "en-US", "fr", "zh-Hans", "", "r", "rus", "run", "ru_RU", "be-RU" })
	{
		CHECK_FALSE(is_russian_tag(tag));
	}

	CHECK(resolve_russian(Language::automatic, true, true));
	CHECK_FALSE(resolve_russian(Language::automatic, false, true));
	CHECK_FALSE(resolve_russian(Language::english, true, true));
	CHECK(resolve_russian(Language::russian, false, true));
	// The built-in font has no Cyrillic: English whatever is chosen
	CHECK_FALSE(resolve_russian(Language::russian, false, false));
	CHECK_FALSE(resolve_russian(Language::automatic, true, false));
}

TEST_CASE("each text in the language in force, a Russian form taking its arguments in its own order", "[ui][text]")
{
	// Every text's two forms are checked against its arguments, and for being there, as the table is compiled: the
	// build itself is the test of the whole table.
	constexpr Format<int, std::string_view> ordered{ "{} for {}", "{1}: {0}" };

	CHECK(std::string_view(tr(text::settings)) == "Settings");
	CHECK(tr(text::menu_key, "F6") == "Menu key: F6");
	CHECK(tr(ordered, 3, "Bea") == "3 for Bea");
	CHECK(key_name(0x39) == "Space");
	CHECK(key_name(0x7F) == "key 0x7f");
	CHECK(key_name(0) == "none");
	CHECK(tr(text::accept_key, key_name(default_accept_key)) == "Key to accept a join: F8");
	{
		const InRussian russian;
		CHECK(std::string_view(tr(text::settings)) == "Настройки");
		CHECK(tr(text::menu_key, "F6") == "Клавиша меню: F6");
		CHECK(key_name(0) == "нет");
		CHECK(tr(text::accept_key, key_name(default_accept_key)) == "Клавиша приёма игрока: F8");
		CHECK(tr(ordered, 3, "Bea") == "Bea: 3");
		CHECK(key_name(0x39) == "Пробел");
		CHECK(key_name(0xE04B) == "Влево");
		CHECK(key_name(0x7F) == "клавиша 0x7f");
		CHECK(key_name(0xE052) == "Insert"); // as it is printed on the key
		CHECK(key_name(default_menu_key) == "/"); // its US label, though it types "." on a Russian layout
		// A client on Steam has the host's Steam name where an address would be: after a declined noun too
		CHECK(tr(text::connected_to, "Ayo") == "Подключено к хосту Ayo");
	}
	CHECK(std::string_view(tr(text::settings)) == "Settings");

	// ImGui keeps a header's open state by its ID, which stays as the language changes
	CHECK(with_id(tr(text::settings), "settings") == "Settings###settings");
	CHECK(with_id("Настройки", "settings") == "Настройки###settings");
}

TEST_CASE("latin_cyrillic_ranges is well formed", "[ui]")
{
	const auto ranges = latin_cyrillic_ranges();
	REQUIRE(ranges.size() >= 3);
	CHECK(ranges.back() == 0); // terminator
	for (std::size_t i = 0; i + 1 < ranges.size(); i += 2)
	{
		CHECK(ranges[i] != 0);
		CHECK(ranges[i] <= ranges[i + 1]);
	}
}

TEST_CASE("the session window offers what fits the session's status", "[ui][session]")
{
	e33::net::SessionView view;
	view.status = e33::net::Status::idle;
	CHECK(session_controls(view).host_and_join);
	CHECK_FALSE(session_controls(view).end_reason);

	view.status = e33::net::Status::ended;
	view.end_reason = e33::net::EndReason::left;
	CHECK(session_controls(view).host_and_join);
	CHECK_FALSE(session_controls(view).end_reason); // leaving on purpose is not news
	view.end_reason = e33::net::EndReason::timeout;
	CHECK(session_controls(view).end_reason);

	view.status = e33::net::Status::connecting;
	CHECK(session_controls(view).cancel);
	CHECK_FALSE(session_controls(view).host_and_join);
	view.status = e33::net::Status::connected;
	CHECK(session_controls(view).leave);
	view.status = e33::net::Status::hosting;
	CHECK(session_controls(view).close);
}

TEST_CASE("the Steam controls follow Steam's state, the lobby and approval", "[ui][session]")
{
	using e33::net::SteamState;
	e33::net::SessionView view;
	CHECK_FALSE(session_controls(view).host_steam);
	CHECK(steam_host_hint(view.steam) == "Waiting for Steam...");
	view.steam = SteamState{ SteamState::State::unavailable, "the game does not use Steam", false };
	CHECK_FALSE(session_controls(view).host_steam);
	CHECK(steam_host_hint(view.steam) == "Steam is not available: the game does not use Steam.");
	{
		// The reason comes from where Steam failed, as it is
		const InRussian russian;
		CHECK(steam_host_hint(view.steam) == "Steam недоступен: the game does not use Steam.");
	}
	view.steam = SteamState{ SteamState::State::ready, {}, true };
	CHECK(session_controls(view).host_steam);
	CHECK(steam_host_hint(view.steam).empty());

	view.status = e33::net::Status::hosting;
	view.transport = e33::net::TransportKind::steam;
	CHECK_FALSE(session_controls(view).invite);
	view.steam_lobby.state = e33::net::SteamLobby::State::ready;
	CHECK(session_controls(view).invite);
	view.transport = e33::net::TransportKind::ip;
	CHECK_FALSE(session_controls(view).invite);

	view.status = e33::net::Status::awaiting_approval;
	CHECK(session_controls(view).waiting);
	CHECK(session_controls(view).cancel);
}

TEST_CASE("the pause menu's entry hosts, invites or is not there by the session's state", "[ui][session]")
{
	using e33::net::Status;
	using e33::net::SteamState;
	using Action = PauseEntry::Action;
	e33::net::SessionView view;

	// No session: Steam waiting greys it, Steam ready hosts on Steam, Steam unavailable hosts by IP
	CHECK(pause_entry(view) == PauseEntry{ Action::host_steam, false, "Open online lobby" });
	view.steam = SteamState{ SteamState::State::ready, {}, true };
	CHECK(pause_entry(view) == PauseEntry{ Action::host_steam, true, "Open online lobby" });
	view.steam = SteamState{ SteamState::State::unavailable, "the game does not use Steam", false };
	CHECK(pause_entry(view) == PauseEntry{ Action::host_ip, true, "Open online lobby" });
	view.status = Status::ended;
	view.end_reason = e33::net::EndReason::lobby_create_failed;
	CHECK(pause_entry(view) == PauseEntry{ Action::host_ip, true, "Open online lobby" });
	{
		const InRussian russian;
		CHECK(pause_entry(view).text == "Открыть онлайн лобби");
	}

	// Hosting on Steam: live once the lobby is ready and the overlay is on
	view.status = Status::hosting;
	view.transport = e33::net::TransportKind::steam;
	view.steam = SteamState{ SteamState::State::ready, {}, true };
	CHECK(pause_entry(view) == PauseEntry{ Action::invite, false, "Invite friends" });
	view.steam_lobby.state = e33::net::SteamLobby::State::ready;
	CHECK(pause_entry(view) == PauseEntry{ Action::invite, true, "Invite friends" });
	{
		const InRussian russian;
		CHECK(pause_entry(view).text == "Пригласить друзей");
	}
	view.steam.overlay_enabled = false;
	CHECK(pause_entry(view) == PauseEntry{ Action::invite, false, "Invite friends" });

	// Hosting by IP and every client state: no entry
	view.transport = e33::net::TransportKind::ip;
	CHECK(pause_entry(view) == PauseEntry{});
	view.transport = e33::net::TransportKind::steam;
	for (const Status status :
		{ Status::resolving, Status::connecting, Status::awaiting_approval, Status::connected, Status::reconnecting })
	{
		view.status = status;
		CHECK(pause_entry(view) == PauseEntry{});
	}
}

TEST_CASE("the accept key takes the host's first join request while the session has room", "[ui][session]")
{
	e33::net::SessionView view;
	view.status = e33::net::Status::hosting;
	view.players.resize(2);
	CHECK(accept_key_request(view, 4) == nullptr); // no request

	e33::net::JoinRequestView first;
	first.id = 7;
	first.name = "Cid";
	e33::net::JoinRequestView second;
	second.id = 9;
	second.name = "Dan";
	view.join_requests = { first, second };
	const e33::net::JoinRequestView* taken = accept_key_request(view, 4);
	REQUIRE(taken != nullptr);
	CHECK(taken->id == 7); // the first to ask, the one the notice names
	CHECK(taken == &view.join_requests.front());

	// Full, an away player's kept place counted, as the window's Accept is greyed
	view.players.resize(3);
	view.players[2].away = true;
	CHECK(accept_key_request(view, 4) != nullptr);
	CHECK(accept_key_request(view, 3) == nullptr);

	// Only the host answers requests
	for (const e33::net::Status status : { e33::net::Status::idle, e33::net::Status::connected, e33::net::Status::ended,
			 e33::net::Status::reconnecting })
	{
		view.status = status;
		CHECK(accept_key_request(view, 4) == nullptr);
	}
}

TEST_CASE("join requests read as the host needs them, verified names first", "[ui][session]")
{
	e33::net::JoinRequestView steam;
	steam.name = "Claimed";
	steam.steam = true;
	CHECK(join_request_text(steam) == "Claimed · not on your friends list");
	steam.steam_name = "Verified";
	steam.on_friends_list = true;
	CHECK(join_request_text(steam) == "Verified · on your friends list");

	e33::net::JoinRequestView by_ip;
	by_ip.name = "Someone";
	by_ip.address = "203.0.113.7";
	CHECK(join_request_text(by_ip) == "Someone · 203.0.113.7 · name not verified");
	{
		const InRussian russian;
		CHECK(join_request_text(steam) == "Verified · в вашем списке друзей");
		CHECK(join_request_text(by_ip) == "Someone · 203.0.113.7 · имя не проверено");
	}

	// A player the session has no row for, named after a noun in Russian ("за игроком №3")
	CHECK(player_name(e33::net::SessionView{}, 3) == "player 3");
	{
		const InRussian russian;
		CHECK(player_name(e33::net::SessionView{}, 3) == "№3");
	}

	CHECK(join_notice_text({}, "Insert").empty());
	CHECK(join_notice_text({ steam }, "Insert") == "'Verified' wants to join your game. Press Insert to answer.");
	CHECK(join_notice_text({ steam, by_ip }, "F8")
		  == "'Verified' and 1 more want to join your game. Press F8 to answer.");
	{
		const InRussian russian;
		CHECK(join_notice_text({ steam }, "Insert")
			  == "Игрок «Verified» просит войти в вашу игру. Нажмите Insert, чтобы ответить.");
		CHECK(join_notice_text({ steam, by_ip }, "F8")
			  == "Игрок «Verified» и ещё 1 просят войти в вашу игру. Нажмите F8, чтобы ответить.");
	}
	// While the accept key would accept the first request, the notice names it before the menu key
	CHECK(join_notice_text({ steam }, "/", "F8")
		  == "'Verified' wants to join your game. Press F8 to accept, / to answer.");
	CHECK(join_notice_text({ steam, by_ip }, "/", "F8")
		  == "'Verified' and 1 more want to join your game. Press F8 to accept 'Verified', / to answer.");
	CHECK(join_notice_text({}, "/", "F8").empty());
	{
		const InRussian russian;
		CHECK(join_notice_text({ steam }, "/", "F8")
			  == "Игрок «Verified» просит войти в вашу игру. Нажмите F8, чтобы принять, или /, чтобы ответить.");
		CHECK(join_notice_text({ steam, by_ip }, "/", "F8")
			  == "Игрок «Verified» и ещё 1 просят войти в вашу игру. Нажмите F8, чтобы принять игрока «Verified», "
				 "или /, чтобы ответить.");
	}

	// Physical keys by their US labels
	CHECK(key_name(default_menu_key) == "/");
	CHECK(key_name(0xE035) == "Num /");
	CHECK(key_name(0x34) == ".");
	CHECK(key_name(0xE052) == "Insert");
	CHECK(key_name(0x3B) == "F1");
	CHECK(key_name(0x44) == "F10");
	CHECK(key_name(0x58) == "F12");
	CHECK(key_name(0x64) == "F13");
	CHECK(key_name(0x76) == "F24");
	CHECK(key_name(0x29) == "~");
	CHECK(key_name(0x1E) == "A");
	CHECK(key_name(0x10) == "Q");
	CHECK(key_name(0x32) == "M");
	CHECK(key_name(0x0B) == "0");
	CHECK(key_name(0x0D) == "=");
	CHECK(key_name(0x28) == "'");
	CHECK(key_name(0x52) == "Num 0");
	CHECK(key_name(0x4F) == "Num 1");
	CHECK(key_name(0x4C) == "Num 5");
	CHECK(key_name(0x49) == "Num 9");
	CHECK(key_name(0xE049) == "Page Up");
	CHECK(key_name(0xE01C) == "Num Enter");
	CHECK(key_name(0x1C) == "Enter");
	CHECK(key_name(0x7F) == "key 0x7f"); // no name here
}

TEST_CASE("every end reason worth telling has words, and they carry the detail", "[ui][session]")
{
	using e33::net::EndReason;
	CHECK(end_reason_text(EndReason::left, "").empty());
	CHECK(end_reason_text(EndReason::none, "").empty());
	CHECK(end_reason_text(EndReason::rejected_mod_version, "you 0.1.0, host 0.2.0")
		  == "The host runs another version of the mod (you 0.1.0, host 0.2.0). Both players need the same one.");
	CHECK(end_reason_text(EndReason::rejected_game_build, "you 1, host 2").ends_with("on both computers."));
	CHECK(end_reason_text(EndReason::reconnect_failed, "the host did not answer")
		  == "Lost the connection to the host and could not get back: the host did not answer.");
	CHECK(end_reason_text(EndReason::unreachable, "203.0.113.7:33033").find("203.0.113.7:33033") != std::string::npos);
	{
		const InRussian russian;
		CHECK(end_reason_text(EndReason::rejected_mod_version, "you 0.1.0, host 0.2.0")
			  == "У хоста другая версия мода (you 0.1.0, host 0.2.0). Обоим игрокам нужна одна и та же.");
		CHECK(end_reason_text(EndReason::left, "").empty());
	}
	// Each reason in both languages, so none is left in English alone
	for (const EndReason reason : { EndReason::host_closed, EndReason::timeout, EndReason::unreachable,
			 EndReason::address_invalid, EndReason::address_not_found, EndReason::bind_failed,
			 EndReason::rejected_protocol, EndReason::rejected_mod_version, EndReason::rejected_game_build,
			 EndReason::rejected_full, EndReason::protocol_error, EndReason::receive_overflow, EndReason::declined,
			 EndReason::host_busy, EndReason::no_free_character, EndReason::steam_unavailable,
			 EndReason::lobby_create_failed, EndReason::lobby_join_failed, EndReason::reconnect_failed })
	{
		const std::string english = end_reason_text(reason, "x");
		CHECK_FALSE(english.empty());
		const InRussian russian;
		CHECK(end_reason_text(reason, "x") != english);
	}
}

TEST_CASE("hosts and guests can teleport only to available friends", "[ui][session]")
{
	e33::net::SessionView session;
	e33::game::CoopView coop;
	coop.available = true;
	coop.teleport_targets = { 0, 1, 2 };
	e33::net::PlayerView player;
	session.status = e33::net::Status::hosting;
	player.id = 1;
	CHECK(can_teleport_to(session, coop, player));
	session.status = e33::net::Status::connected;
	session.local_id = 1;
	player.id = 0;
	CHECK(can_teleport_to(session, coop, player));
	player.id = 2;
	CHECK(can_teleport_to(session, coop, player));
	player.id = 1;
	CHECK_FALSE(can_teleport_to(session, coop, player));
	player.id = 2;
	player.away = true;
	CHECK_FALSE(can_teleport_to(session, coop, player));
	player.away = false;
	session.status = e33::net::Status::reconnecting;
	CHECK_FALSE(can_teleport_to(session, coop, player));
	session.status = e33::net::Status::connected;
	coop.available = false;
	CHECK_FALSE(can_teleport_to(session, coop, player));
	coop.available = true;
	coop.teleport_targets.clear();
	CHECK_FALSE(can_teleport_to(session, coop, player));
}

TEST_CASE("the client's game line follows the join, in words for the player", "[ui][game]")
{
	using e33::game::Busy;
	using e33::game::ClientState;
	using e33::game::HostState;
	using e33::game::LoadResult;
	e33::game::CoopView view;
	view.available = true;
	CHECK(client_game_text(view, "Ayo", -1.0).empty());

	view.state = ClientState::waiting;
	CHECK(client_game_text(view, "Ayo", -1.0) == "Waiting for Ayo...");
	view.host_state = HostState::waiting_safe;
	view.busy = Busy::battle;
	CHECK(client_game_text(view, "Ayo", -1.0) == "Waiting for Ayo: in a battle...");
	view.host_state = HostState::loading;
	CHECK(client_game_text(view, "Ayo", 0.45) == "Receiving Ayo's game... 45%");
	CHECK(client_game_text(view, "Ayo", -1.0) == "Receiving Ayo's game...");

	view.state = ClientState::loading;
	CHECK(client_game_text(view, "Ayo", -1.0) == "Loading Ayo's game...");
	view.state = ClientState::in_game;
	CHECK(client_game_text(view, "Ayo", -1.0) == "In Ayo's game");
	view.out_of_sync = true;
	view.differing = 0b0101;
	CHECK(client_game_text(view, "Ayo", -1.0) == "Out of sync with Ayo: party, world");

	view.state = ClientState::leaving;
	view.failure = LoadResult::content_missing;
	CHECK(client_game_text(view, "Ayo", -1.0)
		  == "Could not join: the host's game needs content you do not have. Returning to the title screen...");
	view.state = ClientState::idle;
	CHECK(client_game_text(view, "Ayo", -1.0) == "Could not join: the host's game needs content you do not have.");

	{
		const InRussian russian;
		CHECK(client_game_text(view, "Ayo", -1.0)
			  == "Не удалось присоединиться: игре хоста нужен контент, которого у "
				 "вас нет.");
		view.failure = LoadResult::ok;
		view.state = ClientState::waiting;
		view.host_state = HostState::waiting_safe;
		CHECK(client_game_text(view, "Ayo", -1.0) == "Ждём хоста Ayo: в бою...");
		view.host_state = HostState::loading;
		CHECK(client_game_text(view, "Ayo", 0.45) == "Получаем игру хоста Ayo... 45%");
		view.state = ClientState::in_game;
		CHECK(client_game_text(view, "Ayo", -1.0) == "Расхождение с игрой хоста Ayo: отряд, мир");
	}

	// Each in both languages, so none is left in English alone
	for (int busy = 1; busy < static_cast<int>(Busy::count); ++busy)
	{
		const std::string english = busy_text(static_cast<Busy>(busy));
		CHECK_FALSE(english.empty());
		const InRussian russian;
		CHECK(busy_text(static_cast<Busy>(busy)) != english);
	}
	for (int result = 1; result < static_cast<int>(LoadResult::count); ++result)
	{
		const std::string english = load_failure_text(static_cast<LoadResult>(result));
		CHECK_FALSE(english.empty());
		const InRussian russian;
		CHECK(load_failure_text(static_cast<LoadResult>(result)) != english);
	}
	CHECK(domains_text(0b1111) == "party, inventory, world, story");
	CHECK(domains_text(0).empty());
	{
		const InRussian russian;
		CHECK(domains_text(0b1111) == "отряд, инвентарь, мир, сюжет");
	}
}

TEST_CASE("the host's game column and its paused notice", "[ui][game]")
{
	using e33::game::Busy;
	using e33::game::HostState;
	using e33::game::LoadResult;
	e33::game::CoopView::Player player;
	CHECK(host_player_game_text(player, Busy::none) == "joining");
	player.state = HostState::waiting_safe;
	CHECK(host_player_game_text(player, Busy::dialogue) == "joining, waiting for you: in a dialogue");
	player.state = HostState::loading;
	CHECK(host_player_game_text(player, Busy::none) == "loading your game");
	player.state = HostState::in_game;
	CHECK(host_player_game_text(player, Busy::none) == "in your game");
	player.state = HostState::out_of_sync;
	player.differing = 0b0010;
	CHECK(host_player_game_text(player, Busy::none) == "out of sync: inventory");
	player.failure = LoadResult::timeout;
	CHECK(host_player_game_text(player, Busy::none) == "could not load: loading took too long");
	{
		const InRussian russian;
		CHECK(
			host_player_game_text(player, Busy::none) == "не удалось загрузить: загрузка заняла слишком много времени");
		player.failure = LoadResult::ok;
		CHECK(host_player_game_text(player, Busy::none) == "расхождение: инвентарь");
		player.state = HostState::waiting_safe;
		CHECK(host_player_game_text(player, Busy::dialogue) == "подключается, ждёт вас: в диалоге");
	}

	e33::game::CoopView view;
	CHECK(paused_notice_text(view, { "Bea" }).empty());
	view.paused = true;
	CHECK(paused_notice_text(view, { "Bea" }) == "Bea is joining · your game is paused");
	CHECK(paused_notice_text(view, { "Bea", "Cid" }) == "Bea, Cid are joining · your game is paused");
	CHECK(paused_notice_text(view, {}) == "A player is joining · your game is paused");
	{
		const InRussian russian;
		CHECK(paused_notice_text(view, { "Bea" }) == "Подключается игрок Bea · ваша игра на паузе");
		CHECK(paused_notice_text(view, { "Bea", "Cid" }) == "Подключаются игроки Bea, Cid · ваша игра на паузе");
		CHECK(paused_notice_text(view, {}) == "Подключается игрок · ваша игра на паузе");
	}
	view.role = e33::game::CoopView::Role::client; // held by the host
	CHECK(paused_notice_text(view, {}) == "Waiting for the other players to load · your game is paused");
	{
		const InRussian russian;
		CHECK(paused_notice_text(view, {}) == "Ждём загрузки остальных игроков · ваша игра на паузе");
	}
}

TEST_CASE("a transition's corner notices: the waits, for the host and a client's area change", "[ui][game]")
{
	const auto name = [](std::uint8_t player)
	{
		return player == 0 ? std::string("Ayo") : std::string("Bea");
	};
	e33::game::CoopView view;
	CHECK(travel_notices(view, name).empty());

	view.travel_requested = true;
	CHECK(travel_notices(view, name) == Lines{ { NoticeKind::waiting, "Waiting for the host to travel." } });
	view.travel_requested = false;
	view.travel_pending.emplace().requester = 1;
	CHECK(travel_notices(view, name) == Lines{ { NoticeKind::waiting, "Bea is waiting to change area." } });

	// Both waits at once, the host's first
	view.travel_requested = true;
	CHECK(travel_notices(view, name)
		  == Lines{ { NoticeKind::waiting, "Waiting for the host to travel." },
			  { NoticeKind::waiting, "Bea is waiting to change area." } });

	// In Russian, a name after a noun (the refusals moved to toasts, in transient_toasts)
	const InRussian russian;
	CHECK(travel_notices(view, name)
		  == Lines{
			  { NoticeKind::waiting, "Ждём перехода хоста." }, { NoticeKind::waiting, "Игрок Bea ждёт смены зоны." } });
}

TEST_CASE("a watcher's row names the player it follows, and its own wait banner holds no line of it", "[ui][game]")
{
	const auto name = [](std::uint8_t player)
	{
		return player == 0 ? std::string("Ayo") : std::string("Bea");
	};
	e33::game::CoopView view;
	CHECK(watching_text(view, 2, name).empty());

	view.watching = { { 2, 0 }, { 3, 1 } };
	CHECK(watching_text(view, 2, name) == "watching Ayo");
	CHECK(watching_text(view, 3, name) == "watching Bea");
	CHECK(watching_text(view, 1, name).empty());
	{
		const InRussian russian;
		CHECK(watching_text(view, 2, name) == "наблюдает за игроком Ayo");
	}

	// Spectators see no notice of their own watch
	e33::net::SessionView session;
	session.status = e33::net::Status::connected;
	session.local_id = 2;
	view.role = e33::game::CoopView::Role::client;
	CHECK(corner_notices(session, &view, nullptr, "Insert", {}).empty());
	e33::game::BattleView battle;
	battle.active = true;
	CHECK(corner_notices(session, &view, &battle, "Insert", {}).empty());
}

TEST_CASE("a drop and a return in the window's lines and the corner notices", "[ui][session]")
{
	constexpr std::uint64_t now = 1'000'000'000;
	CHECK(reconnecting_text("Alex", now + 94'200'000, now) == "Connection to Alex lost. Reconnecting... 95 s left");
	CHECK(away_text(now + 30'000'000, now) == "reconnecting · 30 s left");
	CHECK(away_text(0, now) == "reconnecting"); // a client does not know the host's time
	{
		const InRussian russian;
		CHECK(reconnecting_text("Alex", now + 94'200'000, now)
			  == "Связь с хостом Alex потеряна. Переподключение... осталось 95 с");
		CHECK(away_text(now + 30'000'000, now) == "переподключается · осталось 30 с");
		CHECK(away_text(0, now) == "переподключается");
	}

	SECTION("a client: reconnecting while it lasts, then reconnected for a while")
	{
		ConnectionNotices notices;
		e33::net::SessionView view;
		view.status = e33::net::Status::connected;
		CHECK(notices.update(view, "Alex", now).empty());
		view.status = e33::net::Status::reconnecting;
		CHECK(notices.update(view, "Alex", now)
			  == Lines{ { NoticeKind::waiting, "Connection to Alex lost · reconnecting" } });
		view.status = e33::net::Status::connected;
		CHECK(notices.update(view, "Alex", now + 1) == Lines{ { NoticeKind::news, "Reconnected" } });
		CHECK(notices.update(view, "Alex", now + 1 + travel_notice_us).empty());
	}
	SECTION("the host: another player lost, then back")
	{
		ConnectionNotices notices;
		e33::net::SessionView view;
		view.status = e33::net::Status::hosting;
		view.roster_current = true;
		view.players.resize(2);
		view.players[0].name = "Host";
		view.players[0].is_host = true;
		view.players[0].is_local = true;
		view.players[1].id = 1;
		view.players[1].name = "Lune";
		CHECK(notices.update(view, "", now).empty());
		view.players[1].away = true;
		const CornerNotice lost{ NoticeKind::news, "Lune lost the connection · their place is kept for 2 minutes" };
		CHECK(notices.update(view, "", now) == Lines{ lost });
		view.players[1].away = false;
		CHECK(notices.update(view, "", now + 1) == Lines{ lost, { NoticeKind::news, "Lune is back" } });
	}
	SECTION("in Russian: a name after a noun, never a verb that would take its gender")
	{
		const InRussian russian;
		ConnectionNotices notices;
		e33::net::SessionView view;
		view.status = e33::net::Status::connected;
		view.roster_current = true;
		view.local_id = 1;
		view.players.resize(3);
		view.players[0].name = "Ayo";
		view.players[0].is_host = true;
		view.players[1].id = 1;
		view.players[1].name = "Bea";
		view.players[1].is_local = true;
		view.players[2].id = 2;
		view.players[2].name = "Cid";
		CHECK(notices.update(view, "Ayo", now).empty());

		view.players[2].away = true;
		const CornerNotice lost{ NoticeKind::news, "Связь с игроком Cid потеряна · место сохраняется 2 мин" };
		CHECK(notices.update(view, "Ayo", now) == Lines{ lost });
		view.players[2].away = false;
		const CornerNotice back{ NoticeKind::news, "Игрок Cid снова в игре" };
		CHECK(notices.update(view, "Ayo", now) == Lines{ lost, back });
		view.players.pop_back();
		view.players.push_back(view.players[0]);
		view.players[2].id = 3;
		view.players[2].name = "Dan";
		view.players[2].is_host = false;
		CHECK(notices.update(view, "Ayo", now)
			  == Lines{ lost, back, { NoticeKind::news, "Игрок Dan теперь в сессии" },
				  { NoticeKind::news, "Игрок Cid больше не в сессии" } });

		view.status = e33::net::Status::reconnecting;
		view.roster_current = false;
		const Lines dropped = notices.update(view, "Ayo", now + travel_notice_us);
		CHECK(dropped == Lines{ { NoticeKind::waiting, "Связь с хостом Ayo потеряна · переподключение" } });
		view.status = e33::net::Status::connected;
		CHECK(notices.update(view, "Ayo", now + travel_notice_us)
			  == Lines{ { NoticeKind::news, "Связь восстановлена" } });
	}
}

TEST_CASE("a player joining or leaving shows for a while, after the session's first view; a drop is not a leave",
	"[ui][session]")
{
	constexpr std::uint64_t now = 1'000'000'000;
	const auto player = [](std::uint8_t id, std::string name)
	{
		e33::net::PlayerView row;
		row.id = id;
		row.name = std::move(name);
		row.is_host = id == 0;
		return row;
	};

	SECTION("the host: who was there at the start is not news; a kept place that runs out is a leave")
	{
		ConnectionNotices notices;
		e33::net::SessionView view;
		view.status = e33::net::Status::hosting;
		view.roster_current = true;
		view.players = { player(0, "Ayo"), player(1, "Bea") };
		view.players[0].is_local = true;
		CHECK(notices.update(view, "", now).empty());

		view.players.push_back(player(2, "Cid"));
		CHECK(notices.update(view, "", now) == Lines{ { NoticeKind::news, "Cid joined" } });
		view.players.erase(view.players.begin() + 1);
		CHECK(notices.update(view, "", now + 1)
			  == Lines{ { NoticeKind::news, "Cid joined" }, { NoticeKind::news, "Bea left" } });

		const std::uint64_t later = now + 1 + travel_notice_us;
		view.players[1].away = true;
		const CornerNotice lost{ NoticeKind::news, "Cid lost the connection · their place is kept for 2 minutes" };
		CHECK(notices.update(view, "", later) == Lines{ lost });
		view.players.pop_back();
		CHECK(notices.update(view, "", later) == Lines{ lost, { NoticeKind::news, "Cid left" } });
		CHECK(notices.update(view, "", later + travel_notice_us).empty());

		// A new session starts afresh
		view.status = e33::net::Status::ended;
		view.players.clear();
		CHECK(notices.update(view, "", later + travel_notice_us).empty());
		view.status = e33::net::Status::connected;
		view.roster_current = false; // connected, the roster not come yet
		CHECK(notices.update(view, "Ayo", later + travel_notice_us).empty());
		view.roster_current = true;
		view.local_id = 2;
		view.players = { player(0, "Ayo"), player(1, "Bea"), player(2, "Cid") };
		view.players[2].is_local = true;
		CHECK(notices.update(view, "Ayo", later + travel_notice_us).empty());
	}
	SECTION("a client's own drop: the others are not gone, and what changed meanwhile shows when the roster comes")
	{
		ConnectionNotices notices;
		e33::net::SessionView view;
		view.status = e33::net::Status::connected;
		view.roster_current = true;
		view.local_id = 1;
		view.players = { player(0, "Ayo"), player(1, "Bea"), player(2, "Cid") };
		view.players[1].is_local = true;
		CHECK(notices.update(view, "Ayo", now).empty());

		// The roster is cut to the host and this client while it reconnects, and just after its return
		view.status = e33::net::Status::reconnecting;
		view.roster_current = false;
		view.players.pop_back();
		CHECK(notices.update(view, "Ayo", now)
			  == Lines{ { NoticeKind::waiting, "Connection to Ayo lost · reconnecting" } });
		view.status = e33::net::Status::connected;
		CHECK(notices.update(view, "Ayo", now + 1) == Lines{ { NoticeKind::news, "Reconnected" } });

		view.roster_current = true;
		view.players.push_back(player(3, "Dan"));
		CHECK(notices.update(view, "Ayo", now + 2)
			  == Lines{ { NoticeKind::news, "Reconnected" }, { NoticeKind::news, "Dan joined" },
				  { NoticeKind::news, "Cid left" } });
	}
}

TEST_CASE("the corner notices by kind: to answer, waiting, then news, each kind in its sources' order", "[ui][session]")
{
	e33::net::SessionView session;
	session.status = e33::net::Status::hosting;
	session.players.resize(2);
	session.players[0].name = "Ayo";
	session.players[0].is_host = true;
	session.players[0].is_local = true;
	session.players[1].id = 1;
	session.players[1].name = "Bea";
	CHECK(corner_notices(session, nullptr, nullptr, "Insert", {}).empty());
	e33::net::JoinRequestView request;
	request.name = "Cid";
	session.join_requests = { request };
	const CornerNotice asking{ NoticeKind::answer, "'Cid' wants to join your game. Press Insert to answer." };
	CHECK(corner_notices(session, nullptr, nullptr, "Insert", {}) == Lines{ asking });
	CHECK(corner_notices(session, nullptr, nullptr, "Insert", {}, "F8")
		  == Lines{ { NoticeKind::answer, "'Cid' wants to join your game. Press F8 to accept, Insert to answer." } });

	// The join answer, then the waits (a passed connection wait, the host's pause, a client's story battle; the watch
	// shows none), then the news (a passed connection line); the refusals are toasts now (transient_toasts)
	e33::game::CoopView coop;
	coop.role = e33::game::CoopView::Role::host;
	coop.paused = true;
	coop.players = { { .id = 1, .state = e33::game::HostState::loading } };
	coop.watching = { { 0, 1 } };
	e33::game::BattleView battle;
	battle.story_battles = { 1 };
	const Lines lines = corner_notices(session, &coop, &battle, "Insert",
		{ { NoticeKind::waiting, "Connection to Dan lost · reconnecting" }, { NoticeKind::news, "Dan joined" } });
	CHECK(lines
		  == Lines{ asking, { NoticeKind::waiting, "Connection to Dan lost · reconnecting" },
			  { NoticeKind::waiting, "Bea is joining · your game is paused" },
			  { NoticeKind::waiting, "Bea's battle waits until this game can start it." },
			  { NoticeKind::news, "Dan joined" } });
	// The game's banner: the join request first, then a shared battle's turn line, then the waits, one a line, in their
	// order; a news line is a toast, not on it
	CHECK(wait_banner_text({}, lines)
		  == "'Cid' wants to join your game. Press Insert to answer.\nConnection to Dan lost · reconnecting\nBea is "
			 "joining · your game is paused\nBea's battle waits until this game can start it.");
	CHECK(wait_banner_text("Bea's turn: Lune\nWaiting for Cid", lines)
		  == "'Cid' wants to join your game. Press Insert to answer.\nBea's turn: Lune\nWaiting for Cid\nConnection to "
			 "Dan lost · reconnecting\nBea is joining · your game is paused\nBea's battle waits until this game can "
			 "start it.");
	CHECK(wait_banner_text("Waiting for Cid", Lines{ asking })
		  == "'Cid' wants to join your game. Press Insert to answer.\nWaiting for Cid");
	CHECK(wait_banner_text("Waiting for Cid", Lines{}) == "Waiting for Cid");
	CHECK(wait_banner_text({}, Lines{ { NoticeKind::news, "Dan joined" } }).empty());
	CHECK(wait_banner_text({}, Lines{}).empty());

	session.join_requests.clear();
	const InRussian russian;
	CHECK(corner_notices(session, &coop, &battle, "Insert", {})
		  == Lines{ { NoticeKind::waiting, "Подключается игрок Bea · ваша игра на паузе" },
			  { NoticeKind::waiting, "Бой игрока Bea начнётся, когда ваша игра сможет его начать." } });
}

TEST_CASE("a client's game-over wait: the popup's texts, the banner's wait line, and Esc toggling the leave popup",
	"[ui][session]")
{
	CHECK(game_over_texts() == GameOverTexts{ "Do you really want to leave the party?", "Yes", "No" });
	{
		const InRussian russian;
		CHECK(game_over_texts() == GameOverTexts{ "Вы действительно хотите покинуть группу?", "Да", "Нет" });
	}

	e33::net::SessionView session;
	session.status = e33::net::Status::connected;
	e33::game::CoopView coop;
	coop.role = e33::game::CoopView::Role::client;
	CHECK(corner_notices(session, &coop, nullptr, "Insert", {}).empty());
	coop.game_over_waiting = true;
	coop.game_over_line = true;
	CHECK(corner_notices(session, &coop, nullptr, "Insert", {})
		  == Lines{ { NoticeKind::waiting, "Waiting for the host..." } });
	{
		const InRussian russian;
		CHECK(corner_notices(session, &coop, nullptr, "Insert", {})
			  == Lines{ { NoticeKind::waiting, "Ожидание хоста..." } });
	}
	// Gone while the leave popup shows, and on the screen's way out
	coop.game_over_line = false;
	CHECK(corner_notices(session, &coop, nullptr, "Insert", {}).empty());

	// Escape's first press, a held key's repeat, its release
	constexpr LPARAM pressed = 0x00010001;
	constexpr LPARAM repeated = pressed | (LPARAM{ 1 } << 30);
	constexpr LPARAM released = pressed | (LPARAM{ 3 } << 30);
	CHECK(game_over_escape(WM_KEYDOWN, VK_ESCAPE, pressed, true, false) == GameOverEscape::toggle);
	CHECK(game_over_escape(WM_KEYDOWN, VK_ESCAPE, repeated, true, false) == GameOverEscape::swallow);
	CHECK(game_over_escape(WM_KEYUP, VK_ESCAPE, released, true, false) == GameOverEscape::swallow);
	// With the menu open it is the overlay's alone
	CHECK(game_over_escape(WM_KEYDOWN, VK_ESCAPE, pressed, true, true) == GameOverEscape::swallow);
	CHECK(game_over_escape(WM_KEYUP, VK_ESCAPE, released, true, true) == GameOverEscape::swallow);
	// No wait, another key, another message
	CHECK(game_over_escape(WM_KEYDOWN, VK_ESCAPE, pressed, false, false) == GameOverEscape::pass);
	CHECK(game_over_escape(WM_KEYUP, VK_ESCAPE, released, false, false) == GameOverEscape::pass);
	CHECK(game_over_escape(WM_KEYDOWN, VK_RETURN, pressed, true, false) == GameOverEscape::pass);
	CHECK(game_over_escape(WM_SYSKEYDOWN, VK_ESCAPE, pressed, true, false) == GameOverEscape::pass);
}

namespace
{

std::string three_names(std::uint8_t player)
{
	return player == 0 ? std::string("Ayo") : player == 1 ? std::string("Bea") : std::string("Cid");
}

// A panel collapsed to its title
DialoguePanel titled(std::string title)
{
	DialoguePanel panel;
	panel.title = std::move(title);
	panel.collapsed = true;
	return panel;
}

} // namespace

TEST_CASE(
	"a shared cutscene's waits (a copy to start, the held start, the pause) and its skip prompt's vote", "[ui][game]")
{
	using Part = e33::game::CinematicsView::Part;
	e33::game::CoopView view;
	CHECK(cinematic_notices(view, 1, three_names).empty());

	e33::game::CinematicsView::Taking& taking = view.cinematics.taking.emplace_back();
	taking.origin = 0;
	taking.part = Part::pending;
	CHECK(cinematic_notices(view, 1, three_names)
		  == Lines{ { NoticeKind::waiting, "Ayo started a cutscene: it plays when you are free." } });

	// Held at the barrier: the others it waits for, never this machine itself
	taking.part = Part::held;
	taking.waiting = { 1, 2 };
	CHECK(cinematic_notices(view, 1, three_names) == Lines{ { NoticeKind::waiting, "Waiting for Cid to watch." } });
	CHECK(
		cinematic_notices(view, 0, three_names) == Lines{ { NoticeKind::waiting, "Waiting for Bea, Cid to watch." } });
	taking.waiting = { 1 };
	CHECK(cinematic_notices(view, 1, three_names).empty());
	taking.part = Part::starting;
	taking.waiting = { 2 };
	CHECK(cinematic_notices(view, 1, three_names).empty()); // its own start not reached yet

	// The pause: another player's, a wait while it holds, never this machine's own
	taking.part = Part::playing;
	taking.waiting.clear();
	taking.paused = true;
	taking.paused_by = 2;
	CHECK(cinematic_notices(view, 1, three_names) == Lines{ { NoticeKind::waiting, "Cid paused the cutscene." } });
	CHECK(cinematic_notices(view, 2, three_names).empty());
	taking.paused = false;
	CHECK(cinematic_notices(view, 1, three_names).empty());

	// The votes are the skip prompt's label, never a notice
	taking.paused = true;
	taking.paused_by = 1;
	taking.participants = { { 0, true, false, false }, { 1, true, false, false }, { 2, true, false, false } };
	CHECK(skip_vote_text(view).empty()); // the prompt keeps its own label
	taking.participants[0].voted = true;
	taking.participants[2].voted = true;
	CHECK(cinematic_notices(view, 1, three_names).empty());
	CHECK(skip_vote_text(view) == "Skip: 2 of 3");
	taking.participants[1].voted = true;
	CHECK(skip_vote_text(view) == "Skip: 3 of 3");

	// In Russian: a list of names after a noun of its number, and no verb that would take a player's gender (a lone
	// play is a refusal toast, in transient_toasts)
	const InRussian russian;
	taking.participants[1].voted = false;
	taking.paused_by = 2;
	CHECK(cinematic_notices(view, 1, three_names)
		  == Lines{ { NoticeKind::waiting, "Сцена на паузе по просьбе игрока Cid." } });
	CHECK(skip_vote_text(view) == "Пропуск: 2 из 3");
	taking.paused = false;
	taking.participants.clear();
	CHECK(skip_vote_text(view).empty());
	taking.part = Part::held;
	taking.waiting = { 1, 2 };
	CHECK(cinematic_notices(view, 1, three_names)
		  == Lines{ { NoticeKind::waiting, "Ждём игрока Cid, чтобы начать сцену." } });
	CHECK(cinematic_notices(view, 0, three_names)
		  == Lines{ { NoticeKind::waiting, "Ждём игроков Bea, Cid, чтобы начать сцену." } });
	taking.part = Part::pending;
	CHECK(cinematic_notices(view, 1, three_names)
		  == Lines{ { NoticeKind::waiting, "Сцена игрока Ayo начнётся, когда вы освободитесь." } });
}

TEST_CASE("the dialogues' corner notices: a client's dialogue battle on both sides", "[ui][game]")
{
	e33::game::CoopView view;
	e33::game::BattleView battle;
	CHECK(dialogue_notices(view, &battle, three_names).empty());
	CHECK(dialogue_notices(view, nullptr, three_names).empty());

	battle.story_battle_asked = true;
	CHECK(dialogue_notices(view, &battle, three_names)
		  == Lines{ { NoticeKind::waiting, "Waiting for Ayo to start the battle." } });
	battle.story_battle_asked = false;
	battle.story_battles = { 1, 2 };
	CHECK(dialogue_notices(view, &battle, three_names)
		  == Lines{ { NoticeKind::waiting, "Bea's battle waits until this game can start it." },
			  { NoticeKind::waiting, "Cid's battle waits until this game can start it." } });

	// A busy NPC is a refusal toast now (transient_toasts)
	const InRussian russian;
	battle.story_battle_asked = true;
	battle.story_battles = { 2 };
	CHECK(dialogue_notices(view, &battle, three_names)
		  == Lines{ { NoticeKind::waiting, "Ждём, пока хост Ayo начнёт бой." },
			  { NoticeKind::waiting, "Бой игрока Cid начнётся, когда ваша игра сможет его начать." } });
}

TEST_CASE("transient events show as toasts: the news (a led travel, a rest, watchers, a lone cutscene, comings and "
		  "goings) and the refusals",
	"[ui][session]")
{
	using Toasts = std::vector<ToastNotice>;
	using e33::game::ToastKind;
	using e33::game::TransitionDrop;
	constexpr std::uint64_t now = 100'000'000;
	e33::net::SessionView session;
	session.players.resize(3);
	session.players[0].name = "Ayo";
	session.players[1].id = 1;
	session.players[1].name = "Bea";
	session.players[2].id = 2;
	session.players[2].name = "Cid";
	session.local_id = 1;

	// No game layer: only the connection news (joins and leaves) pass through, in order
	const std::vector<std::string> news{ "Cid joined", "Bea left" };
	CHECK(transient_toasts(session, nullptr, nullptr, news, now)
		  == Toasts{ { ToastKind::news, "Cid joined" }, { ToastKind::news, "Bea left" } });

	e33::game::CoopView coop;
	// A map change any player led, while recent
	coop.travel_started_us = now - 1'000'000;
	coop.travel_leader = 0;
	CHECK(transient_toasts(session, &coop, nullptr, {}, now)
		  == Toasts{ { ToastKind::news, "Ayo led the party to another area." } });
	CHECK(transient_toasts(session, &coop, nullptr, {}, now + travel_notice_us).empty());
	coop.travel_started_us = 0;

	// A shared rest and a party heal
	coop.healed_us = now;
	coop.healed_by = 2;
	coop.healed_rest = true;
	CHECK(transient_toasts(session, &coop, nullptr, {}, now)
		  == Toasts{ { ToastKind::news, "Cid rested: the party is healed." } });
	coop.healed_rest = false;
	CHECK(transient_toasts(session, &coop, nullptr, {}, now) == Toasts{ { ToastKind::news, "Cid healed the party." } });
	coop.healed_us = 0;

	// Who watches this machine's conversation
	coop.dialogues.watched_by = { 0, 2 };
	CHECK(transient_toasts(session, &coop, nullptr, {}, now)
		  == Toasts{ { ToastKind::news, "Ayo, Cid are watching your conversation." } });
	coop.dialogues.watched_by.clear();

	// Another player's cutscene that plays for them alone (news); this machine's own plays alone (a refusal, below)
	coop.cinematic_refused_us = now;
	coop.cinematic_refused_origin = 2;
	CHECK(transient_toasts(session, &coop, nullptr, {}, now)
		  == Toasts{ { ToastKind::news, "Cid's cutscene plays for them alone." } });
	coop = {};

	// The refusals (warning): an action of this player's that did not happen
	coop.travel_dropped_us = now;
	for (const auto& [reason, text] : { std::pair{ TransitionDrop::busy, "Another area change is under way." },
			 std::pair{ TransitionDrop::left, "The host left this area." },
			 std::pair{ TransitionDrop::destination, "The host's game cannot go there." } })
	{
		coop.travel_dropped = reason;
		CHECK(transient_toasts(session, &coop, nullptr, {}, now) == Toasts{ { ToastKind::warning, text } });
	}
	coop.travel_dropped = TransitionDrop::not_in_game; // the requester is loading the host's game by then
	CHECK(transient_toasts(session, &coop, nullptr, {}, now).empty());
	coop = {};

	coop.refused_new_game_plus_us = now;
	CHECK(transient_toasts(session, &coop, nullptr, {}, now)
		  == Toasts{ { ToastKind::warning, "Only the host can start New Game Plus." } });
	coop = {};

	coop.cinematic_refused_us = now;
	coop.cinematic_refused_origin = 1; // this machine's own
	CHECK(transient_toasts(session, &coop, nullptr, {}, now)
		  == Toasts{ { ToastKind::warning, "This cutscene plays for you alone: another one is starting." } });
	coop = {};

	coop.npc_busy_us = now;
	coop.npc_busy_talker = 2;
	CHECK(transient_toasts(session, &coop, nullptr, {}, now)
		  == Toasts{ { ToastKind::warning, "Cid is talking to them." } });
	coop = {};

	coop.held_chest_us = now;
	CHECK(transient_toasts(session, &coop, nullptr, {}, now)
		  == Toasts{ { ToastKind::warning, "Another player is opening it." } });
	coop = {};

	coop.party_removal_refused_us = now;
	CHECK(transient_toasts(session, &coop, nullptr, {}, now)
		  == Toasts{ { ToastKind::warning, "Only the host can take a character out of the party." } });
	coop = {};

	coop.character_change_refused_us = now;
	CHECK(transient_toasts(session, &coop, nullptr, {}, now)
		  == Toasts{ { ToastKind::warning, "Only this character's player can change it." } });
	coop.character_change_unowned = true;
	CHECK(transient_toasts(session, &coop, nullptr, {}, now)
		  == Toasts{ { ToastKind::warning, "Only the host can change a character outside the party." } });
	coop = {};

	coop.picto_take_refused_us = now;
	CHECK(transient_toasts(session, &coop, nullptr, {}, now)
		  == Toasts{ { ToastKind::warning, "This item is worn by a character you do not control." } });
	coop = {};

	coop.teleport_failed_us = now;
	CHECK(transient_toasts(session, &coop, nullptr, {}, now)
		  == Toasts{ { ToastKind::warning, "Could not teleport to that player." } });
	CHECK(transient_toasts(session, &coop, nullptr, {}, now + travel_notice_us).empty());
	coop = {};

	// The battle's abandon refusal needs the battle view; it stands while recent, then clears
	e33::game::BattleView battle;
	battle.abandon_refused_us = now;
	CHECK(transient_toasts(session, &coop, &battle, {}, now)
		  == Toasts{ { ToastKind::warning, "Only the host can abandon a battle." } });
	CHECK(transient_toasts(session, &coop, &battle, {}, now + travel_notice_us).empty());

	// All the news together, the connection news first; then the news and a refusal in Russian
	coop.travel_started_us = now;
	coop.travel_leader = 0;
	coop.healed_us = now;
	coop.healed_by = 2;
	coop.healed_rest = true;
	coop.dialogues.watched_by = { 2 };
	coop.cinematic_refused_us = now;
	coop.cinematic_refused_origin = 2;
	CHECK(transient_toasts(session, &coop, nullptr, news, now)
		  == Toasts{ { ToastKind::news, "Cid joined" }, { ToastKind::news, "Bea left" },
			  { ToastKind::news, "Ayo led the party to another area." },
			  { ToastKind::news, "Cid rested: the party is healed." },
			  { ToastKind::news, "Cid is watching your conversation." },
			  { ToastKind::news, "Cid's cutscene plays for them alone." } });

	const InRussian russian;
	CHECK(transient_toasts(session, &coop, &battle, {}, now)
		  == Toasts{ { ToastKind::news, "Игрок Ayo ведёт отряд в другую зону." },
			  { ToastKind::news, "Привал игрока Cid: отряд исцелён." },
			  { ToastKind::news, "Ваш разговор смотрит игрок Cid." },
			  { ToastKind::news, "Сцена игрока Cid идёт без остальных." },
			  { ToastKind::warning, "Покинуть бой может только хост." } });
}

TEST_CASE("the toast diff fires each transient notice once, and again after it clears", "[ui][session]")
{
	using Toasts = std::vector<ToastNotice>;
	using e33::game::ToastKind;
	ToastEdges diff;
	const ToastNotice a{ ToastKind::news, "Ayo joined" };
	const ToastNotice b{ ToastKind::news, "Bea rested: the party is healed." };
	CHECK(diff.appeared({ a }) == Toasts{ a }); // first sight fires
	CHECK(diff.appeared({ a }).empty()); // still standing: nothing new
	CHECK(diff.appeared({ a, b }) == Toasts{ b }); // only the new line
	CHECK(diff.appeared({ a, b }).empty());
	CHECK(diff.appeared({ b }).empty()); // a cleared, b stays
	CHECK(diff.appeared({ b, a }) == Toasts{ a }); // a comes back, fires again
}

TEST_CASE("the dialogue panel shows each other player's dialogue under way, collapsed while this machine has its own",
	"[ui][game]")
{
	using Kind = e33::game::DialoguesView::Kind;
	using Step = e33::game::DialoguesView::Step;
	e33::game::CoopView view;
	CHECK(dialogue_panels(view, false, 1, three_names).empty());

	view.dialogues.views = {
		{ 0, 3, Kind::dialogue, Step::choice, "Sophie", "You came.", { "I did.", "Of course." }, 1 },
		{ 1, 1, Kind::dialogue, Step::line, "Guard", "Halt.", {}, -1 }, // this machine's own
		{ 2, 7, Kind::question, Step::ended, "", "Rest here?", {}, -1 },
	};
	// The own view under way collapses the others' to their titles; the ended one shows nowhere
	CHECK(dialogue_panels(view, false, 1, three_names) == std::vector{ titled("Ayo is talking") });
	view.dialogues.views[1].step = Step::ended;
	CHECK(dialogue_panels(view, false, 1, three_names)
		  == std::vector<DialoguePanel>{
			  { "Ayo is talking", "Sophie", "You came.", { "I did.", "Of course." }, 1, "" } });
	CHECK(dialogue_panels(view, true, 1, three_names).empty()); // in a battle here

	// A cutscene here collapses them too
	view.cinematics.here = true;
	CHECK(dialogue_panels(view, false, 1, three_names) == std::vector{ titled("Ayo is talking") });
	view.cinematics.here = false;

	// A step of its own keeps the line before it, with no choices; a question is asked
	view.dialogues.views[0].step = Step::trading;
	view.dialogues.views[2].step = Step::choice;
	view.dialogues.views[2].choices = { "Yes", "No" };
	CHECK(dialogue_panels(view, false, 1, three_names)
		  == std::vector<DialoguePanel>{ { "Ayo is talking", "Sophie", "You came.", {}, -1, "trading" },
			  { "Cid is asked", "", "Rest here?", { "Yes", "No" }, -1, "" } });
	for (const auto& [step, text] : { std::pair{ Step::characters, "choosing characters" },
			 std::pair{ Step::battle, "in a battle" }, std::pair{ Step::line, "" } })
	{
		view.dialogues.views[0].step = step;
		CHECK(dialogue_panels(view, false, 1, three_names).front().step == text);
	}

	const InRussian russian;
	view.dialogues.views[0].step = Step::trading;
	CHECK(dialogue_panels(view, false, 1, three_names)
		  == std::vector<DialoguePanel>{ { "Игрок Ayo разговаривает", "Sophie", "You came.", {}, -1, "торгует" },
			  { "Игрок Cid отвечает на вопрос", "", "Rest here?", { "Yes", "No" }, -1, "" } });
	for (const auto& [step, text] :
		{ std::pair{ Step::characters, "выбирает персонажей" }, std::pair{ Step::battle, "в бою" } })
	{
		view.dialogues.views[0].step = step;
		CHECK(dialogue_panels(view, false, 1, three_names).front().step == text);
	}
}

TEST_CASE(
	"the dialogue panels are not drawn under a menu of the game and come back as they stand at its close", "[ui][game]")
{
	using Kind = e33::game::DialoguesView::Kind;
	using Step = e33::game::DialoguesView::Step;
	e33::game::CoopView view;
	view.dialogues.views = {
		{ 0, 3, Kind::dialogue, Step::choice, "Sophie", "You came.", { "I did.", "Of course." }, 1 },
		{ 2, 5, Kind::dialogue, Step::line, "Guard", "Halt.", {}, -1 },
	};
	const std::vector<DialoguePanel> whole{
		{ "Ayo is talking", "Sophie", "You came.", { "I did.", "Of course." }, 1, "" },
		{ "Cid is talking", "Guard", "Halt.", {}, -1, "" },
	};
	REQUIRE(dialogue_panels(view, false, 1, three_names) == whole);

	// The game menu, the pause menu, the rest point's menu or photo mode, the watched dialogue's panel too
	view.menu_open = true;
	CHECK(dialogue_panels(view, false, 1, three_names).empty());
	view.dialogues.watching = 2;
	CHECK(dialogue_panels(view, false, 1, three_names).empty());
	view.dialogues.watching.reset();
	view.menu_open = false;
	// The game's UI holding the input with no dialogue of this machine's: a document, a merchant, the world map's map
	view.ui_input = true;
	CHECK(dialogue_panels(view, false, 1, three_names).empty());
	// Back as they stand now: Sophie's next line
	view.ui_input = false;
	view.dialogues.views[0].line = "Again?";
	view.dialogues.views[0].step = Step::line;
	CHECK(dialogue_panels(view, false, 1, three_names).front()
		  == DialoguePanel{ "Ayo is talking", "Sophie", "Again?", {}, -1, "" });

	// This machine's own dialogue holds the UI input too: the titles stay until its merchant or selector opens
	view.dialogues.views.push_back({ 1, 9, Kind::dialogue, Step::line, "Merchant", "Wares?", {}, -1 });
	view.ui_input = true;
	CHECK(dialogue_panels(view, false, 1, three_names)
		  == std::vector{ titled("Ayo is talking"), titled("Cid is talking") });
	for (const Step step : { Step::trading, Step::characters })
	{
		view.dialogues.views.back().step = step;
		CHECK(dialogue_panels(view, false, 1, three_names).empty());
	}
	view.dialogues.views.back().step = Step::battle;
	CHECK(dialogue_panels(view, false, 1, three_names).size() == 2);
	// Ended while the game's UI still holds the input: no own dialogue then, so a menu
	view.dialogues.views.back().step = Step::ended;
	CHECK(dialogue_panels(view, false, 1, three_names).empty());
}

TEST_CASE(
	"the watched dialogue's panel stays whole and its way out on the banner until its watch is suspended", "[ui][game]")
{
	using Kind = e33::game::DialoguesView::Kind;
	using Step = e33::game::DialoguesView::Step;
	e33::game::CoopView view;
	view.dialogues.views = {
		{ 0, 3, Kind::dialogue, Step::choice, "Sophie", "You came.", { "I did.", "Of course." }, 1 },
		{ 2, 5, Kind::dialogue, Step::line, "Guard", "Halt.", {}, -1 },
	};
	const Lines way_out{ { NoticeKind::waiting, "Esc or the gamepad's pause button stops watching." } };
	CHECK(dialogue_notices(view, nullptr, three_names).empty()); // no watch
	view.dialogues.watching = 2;
	const DialoguePanel watched{ "Cid is talking", "Guard", "Halt.", {}, -1, "" };
	CHECK(dialogue_panels(view, false, 1, three_names)
		  == std::vector<DialoguePanel>{
			  { "Ayo is talking", "Sophie", "You came.", { "I did.", "Of course." }, 1, "" }, watched });
	CHECK(dialogue_notices(view, nullptr, three_names) == way_out);

	// A cutscene here collapses the others' panels, not the watched one while its watch holds the view
	view.cinematics.here = true;
	CHECK(dialogue_panels(view, false, 1, three_names) == std::vector{ titled("Ayo is talking"), watched });
	// Suspended, the watch is shown as any other dialogue, with no way out: the pause button is the game's then
	view.dialogues.suspended = true;
	CHECK(dialogue_panels(view, false, 1, three_names)
		  == std::vector{ titled("Ayo is talking"), titled("Cid is talking") });
	CHECK(dialogue_notices(view, nullptr, three_names).empty());
	view.cinematics.here = false;
	CHECK(dialogue_panels(view, false, 1, three_names).back() == watched);
	CHECK(dialogue_panels(view, true, 1, three_names).empty()); // in a battle here
	view.dialogues.suspended = false;

	// The watched talker's dialogue over: no panel, no way out
	view.dialogues.views[1].step = Step::ended;
	CHECK(dialogue_panels(view, false, 1, three_names).size() == 1);
	CHECK(dialogue_notices(view, nullptr, three_names).empty());
	view.dialogues.views[1].step = Step::line;

	const InRussian russian;
	CHECK(dialogue_notices(view, nullptr, three_names)
		  == Lines{ { NoticeKind::waiting, "Esc или кнопка паузы геймпада завершает просмотр." } });
}

TEST_CASE(
	"the game's overlay showing the watched dialogue takes its panel's place, the way out on the banner", "[ui][game]")
{
	using Kind = e33::game::DialoguesView::Kind;
	using Step = e33::game::DialoguesView::Step;
	e33::game::CoopView view;
	view.dialogues.views = {
		{ 0, 3, Kind::dialogue, Step::choice, "Sophie", "You came.", { "I did.", "Of course." }, 1 },
		{ 2, 5, Kind::dialogue, Step::line, "Guard", "Halt.", {}, -1 },
	};
	const DialoguePanel other{ "Ayo is talking", "Sophie", "You came.", { "I did.", "Of course." }, 1, "" };
	const Lines way_out{ { NoticeKind::waiting, "Esc or the gamepad's pause button stops watching." } };
	view.dialogues.watching = 2;
	view.dialogues.native = true;
	CHECK(dialogue_panels(view, false, 1, three_names) == std::vector{ other });
	CHECK(dialogue_notices(view, nullptr, three_names) == way_out);

	// A step of its own: the overlay hidden, the watched panel back, the way out still named
	view.dialogues.native = false;
	view.dialogues.views[1].step = Step::trading;
	CHECK(dialogue_panels(view, false, 1, three_names)
		  == std::vector<DialoguePanel>{ other, { "Cid is talking", "Guard", "Halt.", {}, -1, "trading" } });
	CHECK(dialogue_notices(view, nullptr, three_names) == way_out);
}

TEST_CASE("the dialogue panels show as game subtitle lines, a collapsed one's title on the banner", "[ui][game]")
{
	CHECK(dialogue_display({}) == DialogueDisplay{});

	const std::vector<DialoguePanel> panels{
		{ "Ayo is talking", "Sophie", "You came.", { "I did.", "Of course." }, 1, "" },
		titled("Bea is talking"),
		{ "Cid is asked", "", "Rest here?", {}, -1, "" },
		{ "Dan is talking", "Merchant", "Wares?", {}, -1, "trading" },
		{ "Eve is talking", "", "", {}, -1, "" }, // under way, no line yet
	};
	CHECK(dialogue_display(panels)
		  == DialogueDisplay{ { "Bea is talking" },
			  { { "Ayo is talking", "Sophie: You came.\n- I did.\n> Of course." }, { "Cid is asked", "Rest here?" },
				  { "Dan is talking", "Merchant: Wares?\ntrading" }, { "Eve is talking", "" } } });

	const InRussian russian;
	CHECK(dialogue_display(
			  std::vector<DialoguePanel>{ { "Игрок Ayo разговаривает", "Sophie", "Ты пришёл.", {}, -1, "" } })
			  .subtitles
		  == std::vector<e33::game::DialogueSubtitle>{ { "Игрок Ayo разговаривает", "Sophie: Ты пришёл." } });
}

TEST_CASE("the turn line names another player's turn and whom the battle waits for", "[ui][game]")
{
	e33::game::BattleView battle;
	battle.owner = 1;
	battle.character = "Lune";
	battle.waiting_for = 2;
	CHECK(turn_line_text(battle, three_names).empty()); // no shared battle

	battle.active = true;
	CHECK(turn_line_text(battle, three_names) == "Bea's turn: Lune\nWaiting for Cid");
	battle.own_turn = true;
	CHECK(turn_line_text(battle, three_names) == "Waiting for Cid");
	battle.waiting_for.reset();
	CHECK(turn_line_text(battle, three_names).empty());
	battle.own_turn = false;
	battle.owner.reset(); // an enemy's turn
	CHECK(turn_line_text(battle, three_names).empty());

	const InRussian russian;
	battle.owner = 1;
	battle.waiting_for = 2;
	CHECK(turn_line_text(battle, three_names) == "Ход игрока Bea: Lune\nЖдём игрока Cid");
}

TEST_CASE("the dev avatars window names a scene's stand-in after the player's own character", "[ui][game]")
{
	CHECK(walker_text("Lune", "") == "Lune");
	CHECK(walker_text("Lune", "Verso") == "Lune, standing in as Verso");
	CHECK(walker_text("", "") == "-");
	// A watcher in a cinematic's copy
	CHECK(walker_text("", "Sciel") == "-, standing in as Sciel");
}

TEST_CASE("the performance window's time: each thread's total against its budget, then its totals, then its parts",
	"[ui][perf]")
{
	using e33::core::perf::Figures;
	using e33::core::perf::Kind;
	using e33::core::perf::Listed;
	using e33::core::perf::Thread;
	const std::vector<Listed> sections{ { "ticks", Kind::total, Thread::game, Figures{ 400us, 1ms } },
		{ "overlay", Kind::total, Thread::render, Figures{ 250us, 600us } },
		{ "coop.session", Kind::part, Thread::game, Figures{ 50us, 90us } },
		{ "hooks", Kind::total, Thread::game, Figures{ 60us, 1500us } } };

	CHECK(perf_rows(sections, Figures{ 460us, 2ms }, Figures{ 250us, 600us }, false)
		  == std::vector<PerfRow>{ { "game thread", Figures{ 460us, 2ms }, false, false },
			  { "ticks", Figures{ 400us, 1ms }, false, false }, { "hooks", Figures{ 60us, 1500us }, false, false },
			  { "coop.session", Figures{ 50us, 90us }, true, false },
			  { "render thread", Figures{ 250us, 600us }, false, false },
			  { "overlay", Figures{ 250us, 600us }, false, false } });

	// The game thread's worst frame over, the render thread's mean over the closed menu's budget but not the open's
	const std::vector<PerfRow> over = perf_rows(sections, Figures{ 460us, 2001us }, Figures{ 310us, 600us }, false);
	CHECK(over.front().over);
	CHECK(over[4].over);
	CHECK_FALSE(over[1].over); // a section is shown, not judged
	CHECK_FALSE(perf_rows(sections, Figures{}, Figures{ 310us, 600us }, true)[4].over);
	CHECK(perf_rows(sections, Figures{ 501us, 0ns }, Figures{}, true).front().over);
}

TEST_CASE("the performance window's replication rows: named by subsystem or stream, the largest first", "[ui][perf]")
{
	using Row = e33::game::ReplicationView::TrafficRow;
	const std::vector<Row> rows{ { "core", std::nullopt, { 900, 900 }, { 10, 0 } },
		{ "battle", std::nullopt, { 4000, 3000 }, { 0, 120 } }, { "inventory", std::nullopt, { 0, 0 }, { 0, 0 } },
		{ "avatars", std::uint8_t{ 3 }, { 60000, 58000 }, { 5600, 5500 } },
		{ "battle", std::uint8_t{ 5 }, { 0, 0 }, { 60, 60 } },
		{ "an unknown subsystem", std::uint8_t{ 1 }, { 0, 200 }, { 0, 0 } } };

	CHECK(traffic_lines(rows)
		  == std::vector<TrafficLine>{ { "stream 3 (avatars)", 5600, 5500 }, { "battle", 0, 120 },
			  { "stream 5 (battle)", 60, 60 }, { "core", 10, 0 }, { "inventory", 0, 0 },
			  { "stream 1 (an unknown subsystem)", 0, 0 } });
}

TEST_CASE("the hooks window's time per second is each hook's own, two hooks of one function apart", "[ui][perf]")
{
	const e33::core::perf::Clock::time_point start = e33::core::perf::Clock::now();
	const std::wstring heal = L"/game/ac_jrpg_charactersmanager.ac_jrpg_charactersmanager_c.fullhealallcharacters";
	HookTimes times;
	std::vector<HookStatsRow> rows{ { heal, 1, 1, 0, 0ns, 7 }, { heal, 1, 1, 0, 0ns, 9 } };
	CHECK(times.roll(rows, start) == std::vector<std::uint64_t>{ 0, 0 });
	rows[0].time = 3ms;
	rows[1].time = 40us;
	CHECK(times.roll(rows, start + 1s) == std::vector<std::uint64_t>{ 3'000'000, 40'000 });

	// One removed and added again: a new id, its time from zero, its rate from its first second
	rows[1] = { heal, 0, 0, 0, 0ns, 10 };
	CHECK(times.roll(rows, start + 2s) == std::vector<std::uint64_t>{ 0, 0 });
	rows[0].time = 4ms;
	rows[1].time = 200us;
	CHECK(times.roll(rows, start + 3s) == std::vector<std::uint64_t>{ 1'000'000, 200'000 });
}

TEST_CASE("a failed present's log line names the result, the flags, the thread and the swapchain's state", "[ui]")
{
	constexpr UINT do_not_wait = 0x8;
	CHECK_FALSE(present_failed(S_OK, 0));
	CHECK_FALSE(present_failed(static_cast<HRESULT>(0x087A0001L), 0)); // DXGI_STATUS_OCCLUDED, a success
	CHECK_FALSE(present_failed(static_cast<HRESULT>(0x887A000AL), do_not_wait));
	CHECK(present_failed(static_cast<HRESULT>(0x887A000AL), 0));
	CHECK(present_failed(static_cast<HRESULT>(0x887A0001L), do_not_wait));

	PresentFailure failure{ .result = static_cast<HRESULT>(0x887A0001L),
		.sync_interval = 0,
		.flags = 0x200,
		.thread = 12144,
		.thread_name = "nv.sl.dlss_g.thread.dlssg",
		.fullscreen = true,
		.swapchain_flags = 0x800 | 0x40 | 0x2,
		.removed_reason = {} };
	CHECK(present_failure_text(failure)
		  == "ui: Present failed: DXGI_ERROR_INVALID_CALL (0x887A0001), sync interval 0, flags ALLOW_TEARING (0x200), "
			 "on thread 12144 'nv.sl.dlss_g.thread.dlssg', fullscreen, swapchain flags "
			 "ALLOW_MODE_SWITCH|FRAME_LATENCY_WAITABLE_OBJECT|ALLOW_TEARING (0x842)");

	// Present1, nothing it could read, a bit with no name, a removed device
	failure = { .present1 = true,
		.result = static_cast<HRESULT>(0x887A0005L),
		.sync_interval = 1,
		.flags = 0x8 | 0x10000,
		.thread = 7,
		.thread_name = {},
		.fullscreen = {},
		.swapchain_flags = {},
		.removed_reason = static_cast<HRESULT>(0x887A0006L) };
	CHECK(present_failure_text(failure)
		  == "ui: Present1 failed: DXGI_ERROR_DEVICE_REMOVED (0x887A0005), sync interval 1, flags DO_NOT_WAIT|0x10000 "
			 "(0x10008), on thread 7, fullscreen state unknown, swapchain flags unknown, the device's removed reason "
			 "DXGI_ERROR_DEVICE_HUNG (0x887A0006)");

	failure = PresentFailure{};
	failure.result = static_cast<HRESULT>(0x80001234L);
	failure.fullscreen = false;
	failure.swapchain_flags = 0;
	CHECK(
		present_failure_text(failure)
		== "ui: Present failed: 0x80001234, sync interval 0, flags none, on thread 0, windowed, swapchain flags none");
}

TEST_CASE("rich presence: the first state that holds, the party's line, nothing outside a session", "[ui][presence]")
{
	using e33::game::DialoguesView;
	using e33::game::LevelType;
	e33::net::SessionView session;
	session.status = e33::net::Status::connected;
	session.local_id = 1;
	session.session_id = 0x0123456789ABCDEF;
	session.players.resize(2);
	e33::game::CoopView coop;
	e33::game::BattleView battle;
	const auto details = [&](const PresenceInput& from)
	{
		const std::optional<Presence> built = presence(from);
		return built ? built->details : std::string("(none)");
	};
	const auto shown = [](std::uint8_t talker, DialoguesView::Step step)
	{
		DialoguesView::Shown view;
		view.talker = talker;
		view.step = step;
		return view;
	};
	const PresenceInput input{ .session = &session, .coop = &coop, .battle = &battle, .enabled = true, .start = 1700 };

	// Joining, loading or a level with no row: the default line
	std::optional<Presence> out = presence(input);
	REQUIRE(out);
	CHECK(out->details == "Playing with friends in Clair Obscur: Expedition 33");
	CHECK(out->state == "Party of 2");
	CHECK(out->party_size == 2);
	CHECK(out->party_id.size() == 16);
	CHECK(out->start == 1700);
	CHECK(out->steam_lobby == 0);
	CHECK(presence(input) == out); // the same input, the same presence

	coop.level = { LevelType::exploration, "Lumière" };
	CHECK(details(input) == "Exploring Lumière with friends");
	coop.level.name.clear();
	CHECK(details(input) == "Playing with friends in Clair Obscur: Expedition 33"); // an area with no name
	coop.level = { LevelType::world_map, "The Continent" };
	CHECK(details(input) == "Travelling the world map with friends");
	coop.level = { LevelType::camp, "Camp" };
	CHECK(details(input) == "At the camp with friends");
	coop.level = { LevelType::main_menu, "Main Menu" };
	CHECK(details(input) == "Playing with friends in Clair Obscur: Expedition 33");

	// A dialogue over the camp: this player's own under way, or its watch not suspended; another's alone is not
	coop.level = { LevelType::camp, "Camp" };
	coop.dialogues.views = { shown(0, DialoguesView::Step::line) };
	CHECK(details(input) == "At the camp with friends");
	coop.dialogues.views.push_back(shown(1, DialoguesView::Step::ended));
	CHECK(details(input) == "At the camp with friends");
	coop.dialogues.views[1].step = DialoguesView::Step::choice;
	CHECK(details(input) == "In a conversation, with friends");
	coop.dialogues.views.pop_back();
	coop.dialogues.watching = 0;
	coop.dialogues.suspended = true;
	CHECK(details(input) == "At the camp with friends");
	coop.dialogues.suspended = false;
	CHECK(details(input) == "In a conversation, with friends");

	// A cutscene over a dialogue, a battle over a cutscene
	coop.cinematics.here = true;
	CHECK(details(input) == "Watching a cutscene with friends");
	battle.active = true;
	CHECK(details(input) == "In a battle with friends"); // the enemies not spawned yet
	battle.enemy = "Lancelier";
	CHECK(details(input) == "Fighting Lancelier with friends");

	// The party: its id the same on every machine of the session, none before a client's accept
	e33::net::SessionView host = session;
	host.status = e33::net::Status::hosting;
	host.local_id = 0;
	host.players.resize(3);
	const std::optional<Presence> hosting
		= presence({ .session = &host, .coop = &coop, .battle = &battle, .start = 5 });
	REQUIRE(hosting);
	CHECK(hosting->party_id == out->party_id);
	CHECK(hosting->state == "Party of 3");
	CHECK(hosting->steam_lobby == 0); // not on Steam
	host.transport = e33::net::TransportKind::steam;
	host.steam_lobby = { e33::net::SteamLobby::State::pending, 0 };
	CHECK(presence({ .session = &host, .coop = &coop, .battle = &battle })->steam_lobby == 0);
	host.steam_lobby = { e33::net::SteamLobby::State::ready, 109775241000000000 };
	CHECK(presence({ .session = &host, .coop = &coop, .battle = &battle })->steam_lobby == 109775241000000000);
	session.transport = e33::net::TransportKind::steam;
	session.steam_lobby = host.steam_lobby;
	CHECK(presence(input)->steam_lobby == 0); // a client's lobby is the host's to offer
	session.session_id = 0;
	CHECK(presence(input)->party_id.empty());

	// Reconnecting is still the session; anything else is none, as is the choice off
	session.status = e33::net::Status::reconnecting;
	CHECK(presence(input).has_value());
	for (const auto status : { e33::net::Status::idle, e33::net::Status::resolving, e33::net::Status::connecting,
			 e33::net::Status::awaiting_approval, e33::net::Status::ended })
	{
		session.status = status;
		CHECK_FALSE(presence(input).has_value());
	}
	session.status = e33::net::Status::connected;
	CHECK_FALSE(presence({ .session = &session, .coop = &coop, .battle = &battle, .enabled = false }).has_value());
	CHECK_FALSE(presence({ .session = nullptr }).has_value());
	// Without the game layer's views, the default line
	CHECK(details({ .session = &session }) == "Playing with friends in Clair Obscur: Expedition 33");

	// In Russian: present tense, a game name after a colon
	const InRussian russian;
	CHECK(details(input) == "В бою с друзьями: Lancelier");
	CHECK(presence(input)->state == "Игроков в группе: 2");
	battle.enemy.clear();
	CHECK(details(input) == "В бою с друзьями");
	battle.active = false;
	CHECK(details(input) == "Смотрит сцену с друзьями");
	coop.cinematics.here = false;
	CHECK(details(input) == "В разговоре, с друзьями");
	coop.dialogues.watching.reset();
	CHECK(details(input) == "В лагере с друзьями");
	coop.level = { LevelType::world_map, "Континент" };
	CHECK(details(input) == "Путешествует по карте мира с друзьями");
	coop.level = { LevelType::exploration, "Люмьер" };
	CHECK(details(input) == "Исследует с друзьями: Люмьер");
	coop.level = {};
	CHECK(details(input) == "Играет с друзьями в Clair Obscur: Expedition 33");
}
