#pragma once

#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <type_traits>

// The player-facing texts in English and Russian. Each text is a constant here, its name the ID; the dev windows, the
// log and the bug report stay English and are not here.
namespace e33::ui
{

// A text with no arguments, given to ImGui as it is.
struct Label
{
	consteval Label(const char* english_form, const char* russian_form) : english(english_form), russian(russian_form)
	{
		if (english[0] == '\0' || russian[0] == '\0')
		{
			throw "a text needs both of its forms";
		}
	}
	const char* english;
	const char* russian;
};

// A text with arguments. Both forms are checked against the arguments when built, and a call's arguments against
// the text; a Russian form may take them in another order ("{1} {0}").
template<typename... Args> struct Format
{
	consteval Format(std::format_string<Args...> english_form, std::format_string<Args...> russian_form)
		: english(english_form), russian(russian_form)
	{
		if (english.get().empty() || russian.get().empty())
		{
			throw "a text needs both of its forms";
		}
	}
	std::format_string<Args...> english;
	std::format_string<Args...> russian;
};

// Whether the menu speaks Russian this frame: set by the overlay at each frame's start from the player's choice,
// the game's language and the font.
void set_russian_in_force(bool russian) noexcept;
[[nodiscard]] bool russian_in_force() noexcept;

[[nodiscard]] inline const char* tr(const Label& text) noexcept
{
	return russian_in_force() ? text.russian : text.english;
}

template<typename... Args>
[[nodiscard]] std::string tr(const Format<Args...>& text, const std::type_identity_t<Args>&... args)
{
	return std::vformat((russian_in_force() ? text.russian : text.english).get(), std::make_format_args(args...));
}

// A text with an ImGui ID that stays the same in every language ("Settings###settings"): ImGui keeps a window's
// place and a header's open state by the ID, which is otherwise the text.
[[nodiscard]] std::string with_id(std::string_view text, std::string_view id);

} // namespace e33::ui

namespace e33::ui::text
{

// The keys' names that are words, not what a key has printed on it (ui_logic's key_name)
inline constexpr Label key_space{ "Space", "Пробел" };
inline constexpr Label key_up{ "Up", "Вверх" };
inline constexpr Label key_down{ "Down", "Вниз" };
inline constexpr Label key_left{ "Left", "Влево" };
inline constexpr Label key_right{ "Right", "Вправо" };
inline constexpr Label key_menu{ "Menu", "Меню" };
inline constexpr Format<int> key_code{ "key {:#x}", "клавиша {:#x}" };
inline constexpr Label no_key{ "none", "нет" };

// The "Co-op" window's "Settings" header (windows/session.cpp)
inline constexpr Label settings{ "Settings", "Настройки" };
inline constexpr Label language{ "Language", "Язык" };
inline constexpr Format<std::string_view> automatic_language{ "Automatic ({})", "Автоматически ({})" };
inline constexpr Label interface_size{ "Interface size", "Размер интерфейса" };
inline constexpr Format<std::string_view> menu_key{ "Menu key: {}", "Клавиша меню: {}" };
inline constexpr Format<std::string_view> accept_key{ "Key to accept a join: {}", "Клавиша приёма игрока: {}" };
inline constexpr Label rich_presence{ "Rich presence", "Статус в Discord и Steam" };
inline constexpr Label change{ "Change", "Изменить" };
inline constexpr Label press_a_key{ "Press a key...", "Нажмите клавишу..." };
inline constexpr Label escape_keeps_key{ "Escape keeps the current key.", "Escape оставляет прежнюю клавишу." };

// A name the session does not know. The Russian forms put a declined noun before every player's name ("хоста {}",
// "за игроком {}"), so a name never has to agree or decline, and these fit after it.
inline constexpr Label unnamed_host{ "the host", "без имени" };
inline constexpr Format<std::uint8_t> numbered_player{ "player {}", "№{}" };

// The "Co-op" window (windows/session.cpp)
inline constexpr Label coop_window{ "Co-op", "Совместная игра" };
inline constexpr Label networking_unavailable{ "Networking is unavailable. The mod's log says why.",
	"Сеть недоступна. Причина записана в журнале мода." };
inline constexpr Label unknown_game_version{
	"The mod does not know this version of the game: some co-op features may not work. Players join only a game of "
	"the same version.",
	"Мод не знает эту версию игры: часть возможностей совместной игры может не работать. Присоединиться можно только к "
	"игре той же версии."
};
inline constexpr Format<std::string_view> joining_unavailable{ "Joining a game is unavailable: {}.",
	"Присоединиться к игре нельзя: {}." };
inline constexpr Label leave_to_load_saves{ "Leave the session to load your own saves.",
	"Чтобы загрузить свои сохранения, выйдите из сессии." };
inline constexpr Label copy{ "Copy", "Копировать" };
inline constexpr Label your_name{ "Your name", "Ваше имя" };
inline constexpr Format<std::string_view> others_see{ "Others see: {}.", "Другие видят: {}." };
inline constexpr Label joining_leaves_game{
	"Joining leaves your current game: unsaved progress is lost. Leaving the session takes you to the title screen.",
	"Вход в чужую игру закрывает вашу: несохранённый прогресс будет потерян. Выход из сессии ведёт на титульный экран."
};
inline constexpr Label host_on_steam{ "Host on Steam", "Создать сессию в Steam" };
inline constexpr Label waiting_for_steam{ "Waiting for Steam...", "Ожидание Steam..." };
inline constexpr Format<std::string_view> steam_unavailable{ "Steam is not available: {}.", "Steam недоступен: {}." };
inline constexpr Label friends_join_on_steam{ "Friends join from your Steam invite or the Steam friends list.",
	"Друзья входят по вашему приглашению в Steam или из списка друзей Steam." };
inline constexpr Label by_ip{ "By IP", "По IP" };
inline constexpr Label udp_port{ "UDP port", "Порт UDP" };
inline constexpr Label host_by_ip{ "Host by IP", "Создать сессию по IP" };
inline constexpr Label address_hint{ "IP address, e.g. 203.0.113.7:33033", "IP-адрес, например 203.0.113.7:33033" };
inline constexpr Label join_by_ip{ "Join by IP", "Подключиться по IP" };
inline constexpr Format<std::string_view, std::uint64_t> waiting_to_accept{ "Waiting for {} to accept... {} s",
	"Ждём, пока хост {} примет запрос... {} с" };
inline constexpr Format<std::string_view, std::uint64_t> joining_game{ "Joining {}'s game... {} s",
	"Вход в игру хоста {}... {} с" };
inline constexpr Format<std::string_view, std::uint64_t> connecting_to{ "Connecting to {}... {} s",
	"Подключение к {}... {} с" };
inline constexpr Label cancel{ "Cancel", "Отмена" };
inline constexpr Format<unsigned> hosting_on_port{ "Hosting on UDP port {}", "Сессия открыта на порту UDP {}" };
inline constexpr Label friend_joins_with{ "Your friend joins with this address:",
	"Друг подключается по этому адресу:" };
inline constexpr Label detecting_public_ip{ "Detecting public IP...", "Определяем внешний IP..." };
inline constexpr Label public_ip_unknown{ "Your public IP is unknown; these are your addresses on the local network:",
	"Внешний IP неизвестен; ваши адреса в локальной сети:" };
inline constexpr Label none_found{ "(none found)", "(не найдены)" };
inline constexpr Format<unsigned> forward_port{ "For the internet, forward UDP port {} on your router.",
	"Для игры через интернет пробросьте порт UDP {} на роутере." };
inline constexpr Label hosting_on_steam{ "Hosting on Steam", "Сессия открыта в Steam" };
inline constexpr Label creating_lobby{ "Creating the Steam lobby...", "Создаём лобби Steam..." };
inline constexpr Label invite_friends{ "Invite friends", "Пригласить друзей" };
inline constexpr Label join_game_in_friends{ "Friends can also use Join Game in the Steam friends list.",
	"Друзья также могут выбрать «Присоединиться к игре» в списке друзей Steam." };
inline constexpr Label steam_overlay_off{ "The Steam overlay is off: invite from the Steam friends list instead.",
	"Оверлей Steam выключен: приглашайте из списка друзей Steam." };
// The game's pause menu's entry (ui_logic's pause_entry); "Invite friends" as above
inline constexpr Label open_lobby{ "Open online lobby", "Открыть онлайн лобби" };
inline constexpr Label close_session{ "Close session", "Закрыть сессию" };
inline constexpr Format<std::string_view> connected_to{ "Connected to {}", "Подключено к хосту {}" };
inline constexpr Format<std::string_view> get_game_again{ "Get {}'s game again", "Снова получить игру хоста {}" };
inline constexpr Label leave{ "Leave", "Выйти" };
inline constexpr Format<std::string_view, std::uint64_t> reconnecting{
	"Connection to {} lost. Reconnecting... {} s left", "Связь с хостом {} потеряна. Переподключение... осталось {} с"
};

// The players table and the join requests
inline constexpr Label column_player{ "Player", "Игрок" };
inline constexpr Label column_character{ "Character", "Персонаж" };
inline constexpr Label column_ping{ "Ping", "Пинг" };
inline constexpr Label column_loss{ "Loss", "Потери" };
inline constexpr Label column_game{ "Game", "Игра" };
inline constexpr Format<std::string_view> teleport_to{ "Teleport to {}", "Телепорт к {}" };
inline constexpr Label host_and_you{ "(host, you)", "(хост, вы)" };
inline constexpr Label host_mark{ "(host)", "(хост)" };
inline constexpr Label you_mark{ "(you)", "(вы)" };
inline constexpr Format<std::uint32_t> ping_ms{ "{} ms", "{} мс" };
inline constexpr Label taken_by_another{ "taken", "у другого игрока" };
inline constexpr Format<std::string_view> watching{ "watching {}", "наблюдает за игроком {}" };
inline constexpr Format<std::uint64_t> away_for{ "reconnecting · {} s left", "переподключается · осталось {} с" };
inline constexpr Label away{ "reconnecting", "переподключается" };
inline constexpr Label asking_to_join{ "Asking to join", "Запросы на вход" };
inline constexpr Format<std::string_view> request_friend{ "{} · on your friends list", "{} · в вашем списке друзей" };
inline constexpr Format<std::string_view> request_not_friend{ "{} · not on your friends list",
	"{} · не в вашем списке друзей" };
inline constexpr Format<std::string_view, std::string_view> request_by_ip{ "{} · {} · name not verified",
	"{} · {} · имя не проверено" };
inline constexpr Label accept{ "Accept", "Принять" };
inline constexpr Label decline{ "Decline", "Отклонить" };
inline constexpr Label session_is_full{ "The session is full", "Сессия заполнена" };

// The client's game line and the host's "Game" column (ui_logic's client_game_text, host_player_game_text)
inline constexpr Format<std::string_view> could_not_join{ "Could not join: {}.", "Не удалось присоединиться: {}." };
inline constexpr Format<std::string_view, int> receiving_game_part{ "Receiving {}'s game... {}%",
	"Получаем игру хоста {}... {}%" };
inline constexpr Format<std::string_view> receiving_game{ "Receiving {}'s game...", "Получаем игру хоста {}..." };
inline constexpr Format<std::string_view, std::string_view> waiting_for_busy{ "Waiting for {}: {}...",
	"Ждём хоста {}: {}..." };
inline constexpr Format<std::string_view> waiting_for{ "Waiting for {}...", "Ждём хоста {}..." };
inline constexpr Format<std::string_view> loading_game{ "Loading {}'s game...", "Загружаем игру хоста {}..." };
inline constexpr Label checking{ "Checking...", "Проверка..." };
inline constexpr Format<std::string_view, std::string_view> out_of_sync_with{ "Out of sync with {}: {}",
	"Расхождение с игрой хоста {}: {}" };
inline constexpr Format<std::string_view> in_game_of{ "In {}'s game", "В игре хоста {}" };
inline constexpr Format<std::string_view> could_not_join_returning{
	"Could not join: {}. Returning to the title screen...",
	"Не удалось присоединиться: {}. Возврат на титульный экран..."
};
inline constexpr Label returning_to_title{ "Returning to the title screen...", "Возврат на титульный экран..." };
inline constexpr Label player_joining{ "joining", "подключается" };
inline constexpr Format<std::string_view> joining_waiting_for_you{ "joining, waiting for you: {}",
	"подключается, ждёт вас: {}" };
inline constexpr Label loading_your_game{ "loading your game", "загружает вашу игру" };
inline constexpr Label in_your_game{ "in your game", "в вашей игре" };
inline constexpr Format<std::string_view> could_not_load{ "could not load: {}", "не удалось загрузить: {}" };
inline constexpr Format<std::string_view> out_of_sync{ "out of sync: {}", "расхождение: {}" };
// What keeps the host from sending its game (busy_text)
inline constexpr Label busy_no_game{ "no game loaded yet", "игра ещё не загружена" };
inline constexpr Label busy_battle{ "in a battle", "в бою" };
inline constexpr Label busy_map_change{ "changing map", "смена карты" };
inline constexpr Label busy_area_change{ "changing area", "смена зоны" };
inline constexpr Label busy_saving{ "saving", "сохранение" };
inline constexpr Label busy_scene{ "in a scene", "в сцене" };
inline constexpr Label busy_dialogue{ "in a dialogue", "в диалоге" };
inline constexpr Label busy_menu{ "in a menu", "в меню" };
inline constexpr Label busy_mid_air{ "in mid-air", "в воздухе" };
// Why the host's game did not load (load_failure_text)
inline constexpr Label load_bad_header{ "the host's game is from a different version of the game",
	"игра хоста из другой версии игры" };
inline constexpr Label load_rejected{ "the game could not read the host's game",
	"игра не смогла прочитать игру хоста" };
inline constexpr Label load_failed{ "loading failed", "ошибка загрузки" };
inline constexpr Label load_content_missing{ "the host's game needs content you do not have",
	"игре хоста нужен контент, которого у вас нет" };
inline constexpr Label load_timeout{ "loading took too long", "загрузка заняла слишком много времени" };
// The hashes' domains that differ (domains_text)
inline constexpr Label domain_party{ "party", "отряд" };
inline constexpr Label domain_inventory{ "inventory", "инвентарь" };
inline constexpr Label domain_world{ "world", "мир" };
inline constexpr Label domain_story{ "story", "сюжет" };

// Why a session ended (end_reason_text); a detail comes from where the end did and stays as it is
inline constexpr Label end_host_closed{ "The host closed the session.", "Сессия закрыта хостом." };
inline constexpr Label end_timeout{ "The connection was lost: nothing came from the other side for 10 seconds.",
	"Связь потеряна: от другой стороны ничего не приходило 10 секунд." };
inline constexpr Format<std::string_view> end_unreachable{
	"No answer from {}. Check the address, and that the host's UDP port is open to the internet.",
	"Нет ответа от {}. Проверьте адрес и то, что порт UDP хоста открыт для интернета."
};
inline constexpr Format<std::string_view> end_address_invalid{ "That is not an address: {}.", "Это не адрес: {}." };
inline constexpr Format<std::string_view> end_address_not_found{ "The address was not found: {}.",
	"Адрес не найден: {}." };
inline constexpr Format<std::string_view> end_bind_failed{ "Cannot host: {}.", "Не удаётся создать сессию: {}." };
inline constexpr Format<std::string_view> end_rejected_protocol{
	"The host runs another build of the mod (protocol {}). Both players need the same mod version.",
	"У хоста другая сборка мода (протокол {}). Обоим игрокам нужна одна версия мода."
};
inline constexpr Format<std::string_view> end_rejected_mod_version{
	"The host runs another version of the mod ({}). Both players need the same one.",
	"У хоста другая версия мода ({}). Обоим игрокам нужна одна и та же."
};
inline constexpr Format<std::string_view> end_rejected_game_build{
	"The host runs another version of the game ({}). Let Steam update the game on both computers.",
	"У хоста другая версия игры ({}). Дайте Steam обновить игру на обоих компьютерах."
};
inline constexpr Label end_full{ "The session is full.", "Сессия заполнена." };
inline constexpr Label end_protocol_error{ "The connection broke: the other side sent something unexpected.",
	"Соединение прервано: другая сторона прислала что-то неожиданное." };
inline constexpr Label end_receive_overflow{
	"The connection was dropped: the game could not keep up with the incoming data.",
	"Соединение разорвано: игра не успевала обрабатывать входящие данные."
};
inline constexpr Label end_declined{ "The host declined your request.", "Ваш запрос отклонён хостом." };
inline constexpr Label end_host_busy{ "The host has too many join requests waiting. Try again in a moment.",
	"У хоста слишком много ожидающих запросов на вход. Попробуйте чуть позже." };
inline constexpr Label end_no_free_character{ "No free character in the host's party.",
	"В отряде хоста нет свободного персонажа." };
inline constexpr Format<std::string_view> end_steam_unavailable{
	"Steam is not available: {}. Start the game from Steam, or join by IP.",
	"Steam недоступен: {}. Запустите игру из Steam или подключитесь по IP."
};
inline constexpr Format<std::string_view> end_lobby_create_failed{ "Could not create the Steam lobby: {}.",
	"Не удалось создать лобби Steam: {}." };
inline constexpr Format<std::string_view> end_lobby_join_failed{ "Could not join the session: {}.",
	"Не удалось присоединиться к сессии: {}." };
inline constexpr Format<std::string_view> end_reconnect_failed{
	"Lost the connection to the host and could not get back: {}.", "Связь с хостом потеряна, вернуться не удалось: {}."
};

// The bug report at the window's foot
inline constexpr Label save_bug_report{ "Save a bug report", "Сохранить отчёт об ошибке" };
inline constexpr Label saving{ "Saving...", "Сохраняем..." };
inline constexpr Format<std::string_view> report_not_saved{ "The report could not be saved: {}",
	"Не удалось сохранить отчёт: {}" };
inline constexpr Label show_in_folder{ "Show in folder", "Показать в папке" };
inline constexpr Label report_contents{
	"The report holds this game's logs and its state: they name your Steam account, the players in the session and "
	"the addresses you connected to.",
	"В отчёте журналы и состояние этой игры: в них есть ваш аккаунт Steam, игроки сессии и адреса, к которым вы "
	"подключались."
};

// The corner notices over the game (ui_logic's corner_notices and its sources). The Russian noun before a list of names
// takes the list's number, so one name and several are two texts ("игрока {}", "игроков {}").
inline constexpr Format<std::string_view, std::string_view> join_request_one{
	"'{}' wants to join your game. Press {} to answer.",
	"Игрок «{}» просит войти в вашу игру. Нажмите {}, чтобы ответить."
};
inline constexpr Format<std::string_view, std::size_t, std::string_view> join_request_more{
	"'{}' and {} more want to join your game. Press {} to answer.",
	"Игрок «{}» и ещё {} просят войти в вашу игру. Нажмите {}, чтобы ответить."
};
// The same while the accept key would accept the first request: the name, (the others,) the accept key, the menu key
inline constexpr Format<std::string_view, std::string_view, std::string_view> join_request_one_accept{
	"'{}' wants to join your game. Press {} to accept, {} to answer.",
	"Игрок «{}» просит войти в вашу игру. Нажмите {}, чтобы принять, или {}, чтобы ответить."
};
inline constexpr Format<std::string_view, std::size_t, std::string_view, std::string_view> join_request_more_accept{
	"'{0}' and {1} more want to join your game. Press {2} to accept '{0}', {3} to answer.",
	"Игрок «{0}» и ещё {1} просят войти в вашу игру. Нажмите {2}, чтобы принять игрока «{0}», или {3}, чтобы ответить."
};
inline constexpr Label someone_joining_paused{ "A player is joining · your game is paused",
	"Подключается игрок · ваша игра на паузе" };
inline constexpr Format<std::string_view> one_joining_paused{ "{} is joining · your game is paused",
	"Подключается игрок {} · ваша игра на паузе" };
inline constexpr Format<std::string_view> many_joining_paused{ "{} are joining · your game is paused",
	"Подключаются игроки {} · ваша игра на паузе" };
inline constexpr Label others_loading_paused{ "Waiting for the other players to load · your game is paused",
	"Ждём загрузки остальных игроков · ваша игра на паузе" };
inline constexpr Label travel_waiting_for_host{ "Waiting for the host to travel.", "Ждём перехода хоста." };
inline constexpr Format<std::string_view> travel_pending{ "{} is waiting to change area.",
	"Игрок {} ждёт смены зоны." };
inline constexpr Format<std::string_view> travel_led{ "{} led the party to another area.",
	"Игрок {} ведёт отряд в другую зону." };
inline constexpr Label travel_busy{ "Another area change is under way.", "Уже идёт другая смена зоны." };
inline constexpr Label travel_host_left{ "The host left this area.", "Хоста уже нет в этой зоне." };
inline constexpr Label travel_destination{ "The host's game cannot go there.", "Игра хоста не может туда перейти." };
inline constexpr Label only_host_new_game_plus{ "Only the host can start New Game Plus.",
	"«Новая игра+» доступна только хосту." };
inline constexpr Label only_host_takes_out{ "Only the host can take a character out of the party.",
	"Убрать персонажа из отряда может только хост." };
inline constexpr Label only_player_changes{ "Only this character's player can change it.",
	"Менять этого персонажа может только его игрок." };
inline constexpr Label only_host_changes_outside{ "Only the host can change a character outside the party.",
	"Персонажа вне отряда может менять только хост." };
inline constexpr Label worn_by_other{ "This item is worn by a character you do not control.",
	"Этот предмет носит персонаж, которым управляете не вы." };
inline constexpr Format<std::string_view> cutscene_pending{ "{} started a cutscene: it plays when you are free.",
	"Сцена игрока {} начнётся, когда вы освободитесь." };
inline constexpr Format<std::string_view> cutscene_waiting_one{ "Waiting for {} to watch.",
	"Ждём игрока {}, чтобы начать сцену." };
inline constexpr Format<std::string_view> cutscene_waiting_many{ "Waiting for {} to watch.",
	"Ждём игроков {}, чтобы начать сцену." };
inline constexpr Format<std::string_view> cutscene_paused_by{ "{} paused the cutscene.",
	"Сцена на паузе по просьбе игрока {}." };
inline constexpr Format<std::size_t, std::size_t> cutscene_skip_votes{ "Skip: {} of {}", "Пропуск: {} из {}" };
inline constexpr Label cutscene_alone_here{ "This cutscene plays for you alone: another one is starting.",
	"Эта сцена идёт только у вас: начинается другая." };
inline constexpr Format<std::string_view> cutscene_alone_other{ "{}'s cutscene plays for them alone.",
	"Сцена игрока {} идёт без остальных." };
inline constexpr Format<std::string_view> npc_busy{ "{} is talking to them.",
	"С этим персонажем уже говорит игрок {}." };
inline constexpr Format<std::string_view> watched_by_one{ "{} is watching your conversation.",
	"Ваш разговор смотрит игрок {}." };
inline constexpr Format<std::string_view> watched_by_many{ "{} are watching your conversation.",
	"Ваш разговор смотрят игроки {}." };
inline constexpr Format<std::string_view> story_battle_waiting{ "Waiting for {} to start the battle.",
	"Ждём, пока хост {} начнёт бой." };
inline constexpr Format<std::string_view> story_battle_held{ "{}'s battle waits until this game can start it.",
	"Бой игрока {} начнётся, когда ваша игра сможет его начать." };
inline constexpr Label chest_held{ "Another player is opening it.", "Его уже открывает другой игрок." };
inline constexpr Format<std::string_view> player_rested{ "{} rested: the party is healed.",
	"Привал игрока {}: отряд исцелён." };
inline constexpr Format<std::string_view> player_healed{ "{} healed the party.", "Отряд исцелён игроком {}." };
inline constexpr Label only_host_abandon{ "Only the host can abandon a battle.", "Покинуть бой может только хост." };
inline constexpr Label teleport_failed{ "Could not teleport to that player.",
	"Не удалось телепортироваться к игроку." };
// A client's game-over wait on the wait banner, and its leave popup drawn by the game (game_over_texts)
inline constexpr Label waiting_for_host{ "Waiting for the host...", "Ожидание хоста..." };
inline constexpr Label leave_question{ "Do you really want to leave the party?",
	"Вы действительно хотите покинуть группу?" };
inline constexpr Label yes{ "Yes", "Да" };
inline constexpr Label no{ "No", "Нет" };
inline constexpr Label reconnected{ "Reconnected", "Связь восстановлена" };
inline constexpr Format<std::string_view, std::uint64_t> player_dropped{
	"{} lost the connection · their place is kept for {} minutes",
	"Связь с игроком {} потеряна · место сохраняется {} мин"
};
inline constexpr Format<std::string_view> player_back{ "{} is back", "Игрок {} снова в игре" };
inline constexpr Format<std::string_view> player_joined{ "{} joined", "Игрок {} теперь в сессии" };
inline constexpr Format<std::string_view> player_left{ "{} left", "Игрок {} больше не в сессии" };
inline constexpr Format<std::string_view> host_connection_lost{ "Connection to {} lost · reconnecting",
	"Связь с хостом {} потеряна · переподключение" };

// Another player's dialogue on a game subtitle line at the foot of the screen (ui_logic's dialogue_panels and
// dialogue_display); the watch's way out on the game's banner
inline constexpr Format<std::string_view> dialogue_talking{ "{} is talking", "Игрок {} разговаривает" };
inline constexpr Format<std::string_view> dialogue_asked{ "{} is asked", "Игрок {} отвечает на вопрос" };
inline constexpr Format<std::string_view, std::string_view> dialogue_speaker_line{ "{}: {}", "{}: {}" };
inline constexpr Label dialogue_choosing_characters{ "choosing characters", "выбирает персонажей" };
inline constexpr Label dialogue_trading{ "trading", "торгует" };
inline constexpr Label dialogue_in_battle{ "in a battle", "в бою" };
inline constexpr Label watch_leave{ "Esc or the gamepad's pause button stops watching.",
	"Esc или кнопка паузы геймпада завершает просмотр." };

// The turn line at the top of the screen in a shared battle (ui_logic's turn_line_text)
inline constexpr Format<std::string_view, std::string_view> turn_of{ "{}'s turn: {}", "Ход игрока {}: {}" };
inline constexpr Format<std::string_view> turn_waiting_for{ "Waiting for {}", "Ждём игрока {}" };

// This player's rich presence on Discord and Steam (ui_logic's presence): a game name after a colon in Russian, so it
// never declines
inline constexpr Format<std::string_view> presence_fighting{ "Fighting {} with friends", "В бою с друзьями: {}" };
inline constexpr Label presence_battle{ "In a battle with friends", "В бою с друзьями" };
inline constexpr Label presence_cutscene{ "Watching a cutscene with friends", "Смотрит сцену с друзьями" };
inline constexpr Label presence_dialogue{ "In a conversation, with friends", "В разговоре, с друзьями" };
inline constexpr Label presence_camp{ "At the camp with friends", "В лагере с друзьями" };
inline constexpr Label presence_world_map{ "Travelling the world map with friends",
	"Путешествует по карте мира с друзьями" };
inline constexpr Format<std::string_view> presence_area{ "Exploring {} with friends", "Исследует с друзьями: {}" };
inline constexpr Label presence_default{ "Playing with friends in Clair Obscur: Expedition 33",
	"Играет с друзьями в Clair Obscur: Expedition 33" };
inline constexpr Format<std::size_t> presence_party{ "Party of {}", "Игроков в группе: {}" };

} // namespace e33::ui::text
