e33_module(mod SHARED
	SOURCES
		bug_report.cpp
		bug_report.hpp
		build_check.cpp
		build_check.hpp
		builds.cpp
		builds.hpp
		init.cpp
		language.cpp
		language.hpp
		names.cpp
		names.hpp
		network.cpp
		network.hpp
		overlay.cpp
		overlay.hpp
		pause_menu.cpp
		pause_menu.hpp
		perf.cpp
		perf.hpp
		player_file.cpp
		player_file.hpp
		presence.cpp
		presence.hpp
		settings.cpp
		settings.hpp
		steam_hook.cpp
		steam_hook.hpp
	PRIVATE core ue net game ui)
set_target_properties(e33_mod PROPERTIES OUTPUT_NAME E33AyoOnline)
target_link_libraries(e33_mod PRIVATE user32)
