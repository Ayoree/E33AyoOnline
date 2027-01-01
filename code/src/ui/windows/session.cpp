// The player's session window.
// Player-facing: in the menu's language (ui::text), no internals.
#include "windows.hpp"

#include "../fonts.hpp"
#include "../internal.hpp"
#include "../text.hpp"
#include "../ui_logic.hpp"

#include <e33/core/text.hpp>
#include <e33/game/battle_view.hpp>
#include <e33/game/coop.hpp>
#include <e33/net/player_name.hpp>
#include <e33/net/session.hpp>

#include <windows.h>

#include <shellapi.h>

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <vector>

namespace e33::ui::windows
{

namespace
{

constexpr ImVec4 error_color{ 0.95f, 0.45f, 0.40f, 1.0f };
constexpr ImVec4 dim_color{ 0.65f, 0.65f, 0.65f, 1.0f };
constexpr ImVec4 warning_color{ 0.95f, 0.75f, 0.35f, 1.0f };
constexpr std::uint64_t blocked_load_notice_us = 8'000'000;

struct WindowState
{
	int port = net::default_port;
	std::array<char, 256> address{};
	bool name_loaded = false;
	std::array<char, net::max_name_bytes + 1> name{};
	std::string saved_name; // what save_player_name last got
	// The LAN addresses, read once per hosted session: the adapter list is not something to read every frame.
	std::uint64_t addresses_for = 0;
	std::vector<std::string> lan_addresses;
};

WindowState& state()
{
	static WindowState s;
	return s;
}

void dim_wrapped(const std::string& text)
{
	ImGui::PushStyleColor(ImGuiCol_Text, dim_color);
	ImGui::TextWrapped("%s", text.c_str());
	ImGui::PopStyleColor();
}

void error_wrapped(const std::string& text)
{
	ImGui::PushStyleColor(ImGuiCol_Text, error_color);
	ImGui::TextWrapped("%s", text.c_str());
	ImGui::PopStyleColor();
}

std::shared_ptr<const game::CoopView> coop_view(game::Coop* coop)
{
	return coop != nullptr ? coop->view() : nullptr;
}

std::string host_name(const net::SessionView& view)
{
	for (const net::PlayerView& player : view.players)
	{
		if (player.is_host)
		{
			return player.name;
		}
	}
	return view.address.empty() ? std::string(tr(text::unnamed_host)) : view.address;
}

// How much of the host's game has arrived, 0 to 1; negative when nothing is arriving.
double received_from_host(const net::SessionView& view)
{
	for (const net::BlobView& blob : view.blobs)
	{
		if (!blob.outgoing && blob.peer == net::host_player && blob.total > 0 && blob.done)
		{
			return static_cast<double>(blob.done->load(std::memory_order_relaxed)) / static_cast<double>(blob.total);
		}
	}
	return -1.0;
}

void game_unavailable(const game::CoopView* coop)
{
	if (coop != nullptr && !coop->available)
	{
		dim_wrapped(tr(text::joining_unavailable, coop->unavailable));
	}
}

// The client's game line and its notices.
void client_game(const net::SessionView& view, const game::CoopView* coop)
{
	if (coop == nullptr || !coop->available)
	{
		return;
	}
	const std::string text = client_game_text(*coop, host_name(view), received_from_host(view));
	if (!text.empty())
	{
		if (coop->failure != game::LoadResult::ok || coop->out_of_sync)
		{
			error_wrapped(text);
		}
		else
		{
			ImGui::TextWrapped("%s", text.c_str());
		}
	}
	if (coop->blocked_load_us != 0 && net::steady_now_us() - coop->blocked_load_us < blocked_load_notice_us)
	{
		error_wrapped(tr(text::leave_to_load_saves));
	}
}

void copyable(const char* id, const std::string& text)
{
	std::array<char, 128> buffer{};
	std::copy_n(text.data(), std::min(text.size(), buffer.size() - 1), buffer.data());
	ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
	ImGui::InputText(id, buffer.data(), buffer.size(), ImGuiInputTextFlags_ReadOnly);
	ImGui::SameLine();
	ImGui::PushID(id);
	if (ImGui::Button(tr(text::copy)))
	{
		ImGui::SetClipboardText(text.c_str());
	}
	ImGui::PopID();
}

// Keeps only the characters a name may have, and at most max_name_chars of them; pasting goes through it too.
int name_filter(ImGuiInputTextCallbackData* data)
{
	if (data->EventFlag == ImGuiInputTextFlags_CallbackCharFilter)
	{
		return net::name_char_allowed(static_cast<char32_t>(data->EventChar)) ? 0 : 1;
	}
	if (data->EventFlag == ImGuiInputTextFlags_CallbackEdit)
	{
		std::size_t chars = 0;
		for (int i = 0; i < data->BufTextLen; ++i)
		{
			if ((static_cast<unsigned char>(data->Buf[i]) & 0xC0) != 0x80 && ++chars > net::max_name_chars)
			{
				data->DeleteChars(i, data->BufTextLen - i);
				break;
			}
		}
	}
	return 0;
}

void save_name(net::Session& session, WindowState& s)
{
	const std::string chosen = session.chosen_player_name();
	if (chosen != s.saved_name && internal::config().save_player_name)
	{
		internal::config().save_player_name(chosen);
	}
	s.saved_name = chosen;
}

void name_field(net::Session& session, WindowState& s)
{
	if (!s.name_loaded)
	{
		s.name_loaded = true;
		const std::string chosen = session.chosen_player_name();
		std::copy_n(chosen.data(), std::min(chosen.size(), s.name.size() - 1), s.name.data());
		s.saved_name = chosen;
	}
	ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
	const std::string steam_name = session.default_player_name();
	if (ImGui::InputTextWithHint(with_id(tr(text::your_name), "name").c_str(), steam_name.c_str(), s.name.data(),
			s.name.size(), ImGuiInputTextFlags_CallbackCharFilter | ImGuiInputTextFlags_CallbackEdit, &name_filter))
	{
		session.set_player_name(s.name.data());
	}
	if (ImGui::IsItemDeactivatedAfterEdit())
	{
		save_name(session, s);
	}
	dim_wrapped(tr(text::others_see, session.player_name()));
}

// The player's characters, the one it walks as first. The host may give it any party member.
void character_cell(
	const net::SessionView& session, const net::PlayerView& player, const game::CoopView& view, game::Coop* coop)
{
	const auto walking = std::ranges::find_if(view.characters,
		[&](const auto& entry)
		{
			return entry.first == player.id;
		});
	const std::string current = walking != view.characters.end() ? walking->second : std::string();
	const auto owner = [&](const std::string& character) -> std::optional<std::uint8_t>
	{
		for (const auto& [id, own] : view.owned_characters)
		{
			if (std::ranges::contains(own, character))
			{
				return id;
			}
		}
		return std::nullopt;
	};
	std::string text = current;
	for (const auto& [id, own] : view.owned_characters)
	{
		if (id != player.id)
		{
			continue;
		}
		for (const std::string& character : own)
		{
			if (character != current)
			{
				text += (text.empty() ? "" : ", ") + character;
			}
		}
	}
	if (coop == nullptr || view.role != game::CoopView::Role::host || current.empty())
	{
		if (text.empty())
		{
			text = watching_text(view, player.id,
				[&](std::uint8_t followed)
				{
					return player_name(session, followed);
				});
		}
		ImGui::TextUnformatted(text.empty() ? "-" : text.c_str());
		return;
	}
	ImGui::SetNextItemWidth(-FLT_MIN);
	const std::string id = "##character" + std::to_string(player.id);
	if (ImGui::BeginCombo(id.c_str(), text.c_str()))
	{
		for (const std::string& character : view.party_characters)
		{
			const auto holder = owner(character);
			std::string label = character;
			if (holder && *holder != player.id)
			{
				const auto other = std::ranges::find(session.players, *holder, &net::PlayerView::id);
				label += std::format(
					" ({})", other != session.players.end() ? other->name : std::string(tr(text::taken_by_another)));
			}
			const bool own = holder == player.id;
			if (ImGui::Selectable(label.c_str(), own) && !own)
			{
				coop->assign_character(player.id, character);
			}
		}
		ImGui::EndCombo();
	}
}

// The host can reassign characters. Everyone can teleport to a friend in the same area.
void players_table(const net::SessionView& view, const game::CoopView* game_view, game::Coop* coop)
{
	constexpr ImGuiTableFlags flags
		= ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp;
	const bool character_column = game_view != nullptr && game_view->available;
	const bool game_column = character_column && game_view->role == game::CoopView::Role::host;
	if (!ImGui::BeginTable("players", 3 + (character_column ? 1 : 0) + (game_column ? 1 : 0), flags))
	{
		return;
	}
	ImGui::TableSetupColumn(tr(text::column_player), ImGuiTableColumnFlags_WidthStretch, 3.0f);
	if (character_column)
	{
		ImGui::TableSetupColumn(tr(text::column_character), ImGuiTableColumnFlags_WidthStretch, 2.0f);
	}
	ImGui::TableSetupColumn(tr(text::column_ping), ImGuiTableColumnFlags_WidthStretch, 1.0f);
	ImGui::TableSetupColumn(tr(text::column_loss), ImGuiTableColumnFlags_WidthStretch, 1.0f);
	if (game_column)
	{
		ImGui::TableSetupColumn(tr(text::column_game), ImGuiTableColumnFlags_WidthStretch, 3.0f);
	}
	ImGui::TableHeadersRow();
	for (const net::PlayerView& player : view.players)
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		if (player.away)
		{
			// A kept place: its player is gone for the game until it is back
			ImGui::TextColored(dim_color, "%s", player.name.c_str());
			ImGui::SameLine();
			ImGui::TextColored(warning_color, "(%s)", away_text(player.away_until_us, net::steady_now_us()).c_str());
			for (int column = 1; column < ImGui::TableGetColumnCount(); ++column)
			{
				ImGui::TableNextColumn();
				ImGui::TextColored(dim_color, "-");
			}
			continue;
		}
		ImGui::TextUnformatted(player.name.c_str());
		if (player.is_host || player.is_local)
		{
			ImGui::SameLine();
			ImGui::TextColored(dim_color, "%s",
				tr(player.is_host && player.is_local ? text::host_and_you
					: player.is_host                 ? text::host_mark
													 : text::you_mark));
		}
		if (character_column)
		{
			ImGui::TableNextColumn();
			character_cell(view, player, *game_view, coop);
		}
		ImGui::TableNextColumn();
		if (player.is_host)
		{
			ImGui::TextColored(dim_color, "-");
			ImGui::TableNextColumn();
			ImGui::TextColored(dim_color, "-");
			if (game_column)
			{
				ImGui::TableNextColumn();
				ImGui::TextColored(dim_color, "-");
			}
			continue;
		}
		const std::uint32_t ping_ms
			= player.link ? player.link->srtt_us.load(std::memory_order_relaxed) / 1000 : player.host_rtt_ms;
		const float loss = player.link ? player.link->loss.load(std::memory_order_relaxed) : player.host_loss;
		ImGui::TextUnformatted(tr(text::ping_ms, ping_ms).c_str());
		ImGui::TableNextColumn();
		ImGui::Text("%.1f%%", static_cast<double>(loss) * 100.0);
		if (game_column)
		{
			ImGui::TableNextColumn();
			const auto found = std::ranges::find(game_view->players, player.id, &game::CoopView::Player::id);
			ImGui::TextUnformatted(found != game_view->players.end()
									   ? host_player_game_text(*found, game_view->busy).c_str()
									   : tr(text::player_joining));
		}
	}
	ImGui::EndTable();
	if (game_view == nullptr || coop == nullptr)
	{
		return;
	}
	for (const net::PlayerView& player : view.players)
	{
		if (!can_teleport_to(view, *game_view, player))
		{
			continue;
		}
		ImGui::PushID(static_cast<int>(player.id));
		if (ImGui::Button(tr(text::teleport_to, player.name).c_str()))
		{
			coop->teleport_to(player.id);
			internal::set_visible(false);
		}
		ImGui::PopID();
	}
}

void join_requests(net::Session& session, const net::SessionView& view)
{
	if (view.join_requests.empty())
	{
		return;
	}
	ImGui::SeparatorText(tr(text::asking_to_join));
	const bool full = view.players.size() >= static_cast<std::size_t>(session.max_players());
	for (const net::JoinRequestView& request : view.join_requests)
	{
		ImGui::PushID(static_cast<int>(request.id));
		ImGui::TextUnformatted(join_request_text(request).c_str());
		ImGui::BeginDisabled(full);
		if (ImGui::Button(tr(text::accept)))
		{
			session.accept(request.id);
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		if (ImGui::Button(tr(text::decline)))
		{
			session.decline(request.id);
		}
		if (full)
		{
			ImGui::SameLine();
			ImGui::TextColored(dim_color, "%s", tr(text::session_is_full));
		}
		ImGui::PopID();
	}
	ImGui::Spacing();
}

void idle(net::Session& session, const net::SessionView& view, const game::CoopView* coop, WindowState& s)
{
	const SessionControls controls = session_controls(view);
	name_field(session, s);
	if (controls.end_reason)
	{
		error_wrapped(end_reason_text(view.end_reason, view.end_detail));
	}
	client_game(view, coop);
	if (coop != nullptr && coop->available)
	{
		dim_wrapped(tr(text::joining_leaves_game));
	}
	game_unavailable(coop);

	ImGui::SeparatorText("Steam");
	ImGui::BeginDisabled(!controls.host_steam);
	if (ImGui::Button(tr(text::host_on_steam)))
	{
		save_name(session, s);
		session.host_steam();
	}
	ImGui::EndDisabled();
	if (const std::string hint = steam_host_hint(view.steam); !hint.empty())
	{
		ImGui::SameLine();
		ImGui::TextColored(dim_color, "%s", hint.c_str());
	}
	dim_wrapped(tr(text::friends_join_on_steam));

	ImGui::SeparatorText(tr(text::by_ip));
	ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
	ImGui::InputInt(with_id(tr(text::udp_port), "port").c_str(), &s.port, 0, 0);
	s.port = std::clamp(s.port, 1024, 65535);
	internal::set_host_port(static_cast<std::uint16_t>(s.port));
	if (ImGui::Button(tr(text::host_by_ip)))
	{
		save_name(session, s);
		session.host(static_cast<std::uint16_t>(s.port));
	}
	ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
	const bool entered = ImGui::InputTextWithHint(
		"##address", tr(text::address_hint), s.address.data(), s.address.size(), ImGuiInputTextFlags_EnterReturnsTrue);
	ImGui::SameLine();
	const bool empty = s.address[0] == '\0';
	ImGui::BeginDisabled(empty);
	if ((ImGui::Button(tr(text::join_by_ip)) || entered) && !empty)
	{
		save_name(session, s);
		session.join(s.address.data());
	}
	ImGui::EndDisabled();
}

void connecting(net::Session& session, const net::SessionView& view, WindowState& s)
{
	const SessionControls controls = session_controls(view);
	const std::uint64_t elapsed = (net::steady_now_us() - view.started_us) / 1'000'000;
	const std::string target = view.address.empty() ? std::string(s.address.data()) : view.address;
	if (controls.waiting)
	{
		ImGui::TextUnformatted(tr(text::waiting_to_accept, target, elapsed).c_str());
	}
	else if (view.transport == net::TransportKind::steam)
	{
		ImGui::TextUnformatted(tr(text::joining_game, target, elapsed).c_str());
	}
	else
	{
		ImGui::TextUnformatted(tr(text::connecting_to, target, elapsed).c_str());
	}
	if (ImGui::Button(tr(text::cancel)))
	{
		session.leave();
	}
}

void hosting_by_ip(const net::SessionView& view, WindowState& s)
{
	ImGui::TextUnformatted(tr(text::hosting_on_port, view.port).c_str());
	ImGui::Spacing();
	ImGui::TextUnformatted(tr(text::friend_joins_with));
	switch (view.public_ip.state)
	{
		case net::PublicIp::State::pending:
			ImGui::TextColored(dim_color, "%s", tr(text::detecting_public_ip));
			break;
		case net::PublicIp::State::found:
			copyable("##public", std::format("{}:{}", view.public_ip.address, view.port));
			break;
		case net::PublicIp::State::none:
		case net::PublicIp::State::failed:
		{
			if (s.addresses_for != view.started_us)
			{
				s.addresses_for = view.started_us;
				s.lan_addresses.clear();
				for (net::Address address : net::local_addresses())
				{
					address.port = view.port;
					s.lan_addresses.push_back(address.to_string());
				}
			}
			ImGui::TextColored(dim_color, "%s", tr(text::public_ip_unknown));
			for (std::size_t i = 0; i < s.lan_addresses.size(); ++i)
			{
				copyable(std::format("##lan{}", i).c_str(), s.lan_addresses[i]);
			}
			if (s.lan_addresses.empty())
			{
				ImGui::TextColored(dim_color, "%s", tr(text::none_found));
			}
			break;
		}
	}
	dim_wrapped(tr(text::forward_port, view.port));
}

void hosting_on_steam(net::Session& session, const net::SessionView& view)
{
	const SessionControls controls = session_controls(view);
	ImGui::TextUnformatted(tr(text::hosting_on_steam));
	if (!controls.invite)
	{
		ImGui::TextColored(dim_color, "%s", tr(text::creating_lobby));
		return;
	}
	if (ImGui::Button(tr(text::invite_friends)))
	{
		session.invite_friends();
		internal::set_visible(false); // the Steam overlay's dialog takes over; ours would sit on top of it
	}
	if (view.steam.overlay_enabled)
	{
		dim_wrapped(tr(text::join_game_in_friends));
	}
	else
	{
		dim_wrapped(tr(text::steam_overlay_off));
	}
}

void hosting(
	net::Session& session, const net::SessionView& view, const game::CoopView* coop, game::Coop* game, WindowState& s)
{
	if (view.transport == net::TransportKind::steam)
	{
		hosting_on_steam(session, view);
	}
	else
	{
		hosting_by_ip(view, s);
	}
	ImGui::Spacing();
	game_unavailable(coop);
	join_requests(session, view);
	players_table(view, coop, game);
	if (ImGui::Button(tr(text::close_session)))
	{
		session.leave();
	}
}

void connected(
	net::Session& session, const net::SessionView& view, const game::CoopView* coop, game::Coop* coop_control)
{
	if (view.status == net::Status::reconnecting)
	{
		ImGui::PushStyleColor(ImGuiCol_Text, warning_color);
		ImGui::TextWrapped(
			"%s", reconnecting_text(host_name(view), view.reconnect_until_us, net::steady_now_us()).c_str());
		ImGui::PopStyleColor();
	}
	else
	{
		ImGui::TextUnformatted(tr(text::connected_to, view.address).c_str());
	}
	client_game(view, coop);
	// The recovery from a desync the automatic resync did not fix
	if (coop != nullptr && coop_control != nullptr && coop->state == game::ClientState::in_game && coop->out_of_sync
		&& view.status == net::Status::connected)
	{
		if (ImGui::Button(tr(text::get_game_again, host_name(view)).c_str()))
		{
			coop_control->request_resync();
		}
	}
	game_unavailable(coop);
	ImGui::Spacing();
	players_table(view, coop, coop_control);
	if (ImGui::Button(tr(text::leave)))
	{
		session.leave();
	}
}

// Above the window's foot: each choice applies at once, and the overlay has the mod keep it once a frame sees it
// changed. A key's capture lasts only while its button shows.
void settings()
{
	ImGui::Spacing();
	if (!ImGui::CollapsingHeader(with_id(tr(text::settings), "settings").c_str()))
	{
		internal::set_capturing(internal::Capturing::none);
		return;
	}
	const Choices choices = internal::choices();
	const bool game_russian = internal::game_russian();
	const bool cyrillic = fonts::cyrillic();
	const float width = ImGui::GetFontSize() * 10.0f;
	ImGui::SetNextItemWidth(width);
	if (ImGui::BeginCombo(with_id(tr(text::language), "language").c_str(),
			language_label(choices.language, game_russian, cyrillic).c_str()))
	{
		for (const Language language : { Language::automatic, Language::english, Language::russian })
		{
			if (ImGui::Selectable(
					language_label(language, game_russian, cyrillic).c_str(), language == choices.language))
			{
				internal::set_language(language);
			}
		}
		ImGui::EndCombo();
	}
	if (!cyrillic && resolve_russian(choices.language, game_russian, true))
	{
		// Shown only while the menu cannot be in Russian: English alone
		dim_wrapped("The menu's font has no Cyrillic, so the menu stays in English. Set ui.font_path in Config.toml "
					"to a font that has it, such as C:\\Windows\\Fonts\\segoeui.ttf.");
	}
	ImGui::SetNextItemWidth(width);
	if (ImGui::BeginCombo(with_id(tr(text::interface_size), "size").c_str(), size_label(choices.size).c_str()))
	{
		for (const double size : sizes)
		{
			if (ImGui::Selectable(size_label(size).c_str(), size == choices.size) && size != choices.size)
			{
				internal::set_size(size);
			}
		}
		ImGui::EndCombo();
	}
	const internal::Capturing capturing = internal::capturing();
	const auto key_row = [&](const std::string& label, internal::Capturing which, const char* id)
	{
		ImGui::TextUnformatted(label.c_str());
		ImGui::SameLine();
		if (ImGui::Button(std::format("{}##{}", tr(capturing == which ? text::press_a_key : text::change), id).c_str()))
		{
			internal::set_capturing(capturing == which ? internal::Capturing::none : which);
		}
	};
	key_row(tr(text::menu_key, key_name(choices.menu_key)), internal::Capturing::menu_key, "menu_key");
	key_row(tr(text::accept_key, key_name(choices.accept_key)), internal::Capturing::accept_key, "accept_key");
	if (capturing != internal::Capturing::none)
	{
		dim_wrapped(tr(text::escape_keeps_key));
	}
	if (bool on = choices.rich_presence;
		ImGui::Checkbox(with_id(tr(text::rich_presence), "rich_presence").c_str(), &on))
	{
		internal::set_rich_presence(on);
	}
}

// The window's foot, whatever the session
void bug_report(BugReportProvider* provider)
{
	if (provider == nullptr)
	{
		return;
	}
	const BugReportView view = provider->bug_report();
	ImGui::Spacing();
	ImGui::Separator();
	ImGui::BeginDisabled(view.saving);
	if (ImGui::Button(tr(text::save_bug_report)))
	{
		provider->save_bug_report();
	}
	ImGui::EndDisabled();
	if (view.saving)
	{
		ImGui::SameLine();
		ImGui::TextDisabled("%s", tr(text::saving));
	}
	if (!view.error.empty())
	{
		error_wrapped(tr(text::report_not_saved, view.error));
	}
	else if (!view.path.empty())
	{
		dim_wrapped(core::text::to_utf8(view.path));
		if (ImGui::Button(tr(text::show_in_folder)))
		{
			const std::wstring parameters = L"/select,\"" + view.path + L"\"";
			ShellExecuteW(nullptr, L"open", L"explorer.exe", parameters.c_str(), nullptr, SW_SHOWNORMAL);
		}
	}
	else
	{
		dim_wrapped(tr(text::report_contents));
	}
}

void session_body(net::Session* session, game::Coop* coop)
{
	if (session == nullptr)
	{
		ImGui::TextWrapped("%s", tr(text::networking_unavailable));
		return;
	}

	WindowState& s = state();
	const auto view = session->view();
	const auto game_view = coop_view(coop);
	switch (view->status)
	{
		case net::Status::idle:
		case net::Status::ended:
			idle(*session, *view, game_view.get(), s);
			break;
		case net::Status::resolving:
		case net::Status::connecting:
		case net::Status::awaiting_approval:
			connecting(*session, *view, s);
			break;
		case net::Status::hosting:
			hosting(*session, *view, game_view.get(), coop, s);
			break;
		case net::Status::connected:
		case net::Status::reconnecting:
			connected(*session, *view, game_view.get(), coop);
			break;
	}
}

} // namespace

void session_window(net::Session* session, game::Coop* coop, BugReportProvider* report)
{
	ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 26.0f, 0.0f), ImGuiCond_FirstUseEver);
	if (internal::take_session_focus())
	{
		ImGui::SetNextWindowCollapsed(false);
		ImGui::SetNextWindowFocus();
	}
	if (ImGui::Begin(with_id(tr(text::coop_window), "coop").c_str()))
	{
		if (!internal::config().known_build)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, warning_color);
			ImGui::TextWrapped("%s", tr(text::unknown_game_version));
			ImGui::PopStyleColor();
		}
		session_body(session, coop);
		settings();
		bug_report(report);
	}
	else
	{
		internal::set_capturing(internal::Capturing::none);
	}
	ImGui::End();
}

void join_notice(net::Session* session, game::Coop* coop, const Choices& choices, bool shown)
{
	if (session == nullptr)
	{
		return;
	}
	const auto view = session->view();
	const std::uint64_t now = net::steady_now_us();
	static ConnectionNotices connection_notices;
	std::vector<CornerNotice> connection = connection_notices.update(*view, host_name(*view), now);
	// The transient events (joins and leaves, a led travel, rests, watchers) show as game toasts, fired once each, the
	// overlay open or not; the rest of the connection lines (the reconnecting wait) go with the waits.
	const auto game_view = coop_view(coop);
	std::vector<std::string> connection_news;
	std::vector<CornerNotice> connection_rest;
	for (CornerNotice& line : connection)
	{
		if (line.kind == CornerNotice::Kind::news)
		{
			connection_news.push_back(std::move(line.text));
		}
		else
		{
			connection_rest.push_back(std::move(line));
		}
	}
	const auto battle = coop != nullptr ? coop->battle_view() : nullptr;
	if (coop != nullptr)
	{
		static ToastEdges toasts;
		for (const ToastNotice& toast :
			toasts.appeared(transient_toasts(*view, game_view.get(), battle.get(), connection_news, now)))
		{
			coop->show_toast(toast.kind, toast.text);
		}
	}
	const bool accepts = choices.accept_key != 0 && accept_key_request(*view, session->max_players()) != nullptr;
	std::vector<CornerNotice> lines = corner_notices(*view, game_view.get(), battle.get(), key_name(choices.menu_key),
		std::move(connection_rest), accepts ? key_name(choices.accept_key) : std::string());
	if (!shown)
	{
		// The open window lists the requests with their buttons
		std::erase_if(lines,
			[](const CornerNotice& line)
			{
				return line.kind == CornerNotice::Kind::answer;
			});
	}
	// A join request, the turn line and the waits show on the game's banner, the other players' dialogues as game
	// subtitle lines, a skip vote on the paused cutscene's skip prompt
	if (coop != nullptr)
	{
		const auto name = [&](std::uint8_t player)
		{
			return player_name(*view, player);
		};
		DialogueDisplay dialogues;
		if (game_view != nullptr)
		{
			dialogues = dialogue_display(
				dialogue_panels(*game_view, battle != nullptr && battle->active, view->local_id, name));
		}
		for (std::string& title : dialogues.banner)
		{
			lines.push_back({ CornerNotice::Kind::waiting, std::move(title) });
		}
		static std::vector<game::DialogueSubtitle> subtitles;
		if (dialogues.subtitles != subtitles)
		{
			subtitles = dialogues.subtitles;
			coop->show_dialogue_subtitles(std::move(dialogues.subtitles));
		}
		static std::string skip;
		if (std::string text = game_view != nullptr ? skip_vote_text(*game_view) : std::string(); text != skip)
		{
			skip = text;
			coop->show_skip_votes(std::move(text));
		}
		const std::string turn = battle != nullptr ? turn_line_text(*battle, name) : std::string();
		static std::string banner;
		if (std::string text = wait_banner_text(turn, lines); text != banner)
		{
			banner = text;
			coop->show_wait_banner(std::move(text));
		}
	}
}

} // namespace e33::ui::windows
