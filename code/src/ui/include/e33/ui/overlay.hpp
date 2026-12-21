#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace e33::net
{
class Session;
struct SessionView;
} // namespace e33::net

namespace e33::game
{
class Coop;
struct CoopView;
struct BattleView;
} // namespace e33::game

namespace e33::ui
{

struct HookStatsRow
{
	std::wstring path;
	std::uint64_t pre = 0;
	std::uint64_t post = 0;
	std::uint64_t skipped = 0;
	std::chrono::nanoseconds time{}; // the callbacks', nested hooks' callbacks included
	std::uint64_t id = 0; // the hook's own: two hooks of one function have two
};

// The build check as the dev "Hooks" window shows it.
struct BuildCheckView
{
	std::string refused; // why the check cannot start now; empty when it can
	bool running = false;
	bool done = false; // a check has run; the fields below are its
	std::string reference; // the reference journal and its build, or "none"
	std::size_t signatures = 0;
	std::size_t signatures_found = 0;
	std::size_t hooks = 0;
	std::size_t hooks_found = 0;
	std::size_t names = 0;
	std::size_t names_found = 0;
	std::size_t owners_loaded = 0;
	std::size_t owners_not_loadable = 0;
	std::size_t failed = 0; // the signatures, hooks and names that did not resolve
	std::string report; // the report file's name; empty when it could not be written
	std::string journal; // a Debug build's journal file; empty otherwise
	std::size_t journal_entries = 0;
};

struct HookStatsProvider
{
	HookStatsProvider() = default;
	HookStatsProvider(const HookStatsProvider&) = delete;
	HookStatsProvider& operator=(const HookStatsProvider&) = delete;
	virtual ~HookStatsProvider() = default;

	[[nodiscard]] virtual std::vector<HookStatsRow> rows() = 0;
	[[nodiscard]] virtual BuildCheckView build_check() = 0;
	// Queues the check for the game thread; nothing when it is refused or already queued.
	virtual void start_build_check() = 0;
};

// The bug report as the "Co-op" window shows it.
struct BugReportView
{
	bool saving = false;
	std::wstring path; // the last report saved; empty before one
	std::string error; // why the last one could not be saved
};

struct BugReportProvider
{
	BugReportProvider() = default;
	BugReportProvider(const BugReportProvider&) = delete;
	BugReportProvider& operator=(const BugReportProvider&) = delete;
	virtual ~BugReportProvider() = default;

	[[nodiscard]] virtual BugReportView bug_report() = 0;
	// Saves a report off the render thread; nothing while one is being saved.
	virtual void save_bug_report() = 0;
};

// The menu's language
enum class Language : std::uint8_t
{
	automatic, // the game's own
	english,
	russian,
};

// The interface sizes the "Settings" header offers, as factors of the automatic size (the window's DPI over 96)
inline constexpr std::array<double, 6> sizes{ 0.75, 1.0, 1.25, 1.5, 1.75, 2.0 };

// The menu key is a physical key, whatever keyboard layout is active: its scan code as a key press's lParam gives it,
// 0xE000 | code for an extended key (Insert 0xE052, the numpad's "/" 0xE035), MapVirtualKey's MAPVK_VK_TO_VSC_EX form.
// By default the key right of "." on a US keyboard, "/" there and "." on a Russian layout.
inline constexpr int default_menu_key = 0x35;
// The key that accepts the host's first join request: a physical key as the menu key, F8 by default; 0 for none.
inline constexpr int default_accept_key = 0x42;

// Whether a physical key can be the menu key or the accept key: a key's code, and not Escape, which cancels a change of
// the key, a modifier alone or a Windows key.
[[nodiscard]] constexpr bool menu_key_allowed(int key) noexcept
{
	switch (key)
	{
		case 0x01: // Escape
		case 0x2A: // Shift, Ctrl and Alt on each side, and the Shift an extended key's press may come with
		case 0x36:
		case 0xE02A:
		case 0xE036:
		case 0x1D:
		case 0xE01D:
		case 0x38:
		case 0xE038:
		case 0xE05B: // the Windows keys
		case 0xE05C:
			return false;
		default:
			return (key >= 0x01 && key <= 0x7F) || (key >= 0xE001 && key <= 0xE07F);
	}
}

// What the player chooses in the "Co-op" window's "Settings" header
struct Choices
{
	Language language = Language::automatic;
	double size = 1.0; // one of `sizes`
	int menu_key = default_menu_key; // the physical key that opens the menu
	int accept_key = default_accept_key; // never the menu key
	bool rich_presence = true; // this player's state on Discord and Steam while in a session
	friend bool operator==(const Choices&, const Choices&) = default;
};

struct Config
{
	bool enabled = true;
	Choices choices; // the player's, as the last launch left them
	std::wstring font_path;
	std::wstring ini_path; // where ImGui keeps window positions; empty disables it
	bool open_on_start = false;
	bool dev_windows = false; // the dev toolbar and windows; players see only the player windows
	bool known_build = true; // false: the game's build is not one the mod knows, which the "Co-op" window says
	// Keep the player's chosen name (empty: none) and choices for the next launch, each at its change, on the render
	// thread; null keeps nothing.
	std::function<void(const std::string&)> save_player_name;
	std::function<void(const Choices&)> save_choices;
};

struct Providers
{
	HookStatsProvider* hooks = nullptr;
	net::Session* session = nullptr; // null when networking could not start
	game::Coop* coop = nullptr; // the game layer over the session; null with no session
	BugReportProvider* bug_report = nullptr;
};

// Reads the DX12 and DXGI vtables and installs the Present, ResizeBuffers and ExecuteCommandLists hooks. ImGui
// itself starts on the first intercepted Present. Called once from E33Init, before the game's entry point. The
// providers must outlive the overlay. On an error the mod runs without the overlay.
[[nodiscard]] std::expected<void, std::string> install(const Config& config, const Providers& providers);

// Makes the detours inert and restores the window procedure. The inline hooks stay in place but pass through.
void shutdown();

// The frames built with the menu showing, since the overlay began. Any thread.
[[nodiscard]] std::uint64_t menu_frames() noexcept;

// The game's pause menu's entry: what its press does, none for no entry; whether it can be pressed; its text in the
// language in force.
struct PauseEntry
{
	enum class Action : std::uint8_t
	{
		none,
		host_steam,
		host_ip, // Steam is unavailable: hosts on the "Co-op" window's port and shows that window
		invite,
	};
	Action action = Action::none;
	bool enabled = false;
	std::string text;
	friend bool operator==(const PauseEntry&, const PauseEntry&) = default;
};
// The entry for the session's state now. Any thread.
[[nodiscard]] PauseEntry pause_menu_entry(const net::Session& session);
// The entry's press, as the "Co-op" window's buttons do it: what it did, none when the entry cannot be pressed now.
// Any thread.
PauseEntry::Action press_pause_menu_entry(net::Session& session);

// A client's game-over wait as the game shows it: its leave popup's title and buttons, in the language in force. Any
// thread.
struct GameOverTexts
{
	std::string question;
	std::string yes;
	std::string no;
	friend bool operator==(const GameOverTexts&, const GameOverTexts&) = default;
};
[[nodiscard]] GameOverTexts game_over_texts();

// This player's rich presence on Discord and Steam, in the language in force.
struct Presence
{
	std::string details; // what the player does: "Fighting Goblu with friends"
	std::string state; // "Party of 2"
	// The session id's XXH64 in hexadecimal, the same on every machine of the session; empty before a client's first
	// accept
	std::string party_id;
	std::size_t party_size = 0;
	std::int64_t start = 0; // when this machine's session began, Unix seconds
	std::uint64_t steam_lobby = 0; // the Steam lobby this machine hosts and friends can join; 0 for none
	friend bool operator==(const Presence&, const Presence&) = default;
};
// The presence for the state now, with `start` as its start time; none outside a session or with the player's choice
// off, for the services to clear what they show. Any thread.
[[nodiscard]] std::optional<Presence> presence(
	const net::SessionView& session, const game::CoopView* coop, const game::BattleView* battle, std::int64_t start);

// The game's own language as an IETF tag ("ru", "en", "zh-Hans"), which "Automatic" follows from the next frame. Any
// thread; English until told.
void set_game_language(std::string_view tag) noexcept;

} // namespace e33::ui
