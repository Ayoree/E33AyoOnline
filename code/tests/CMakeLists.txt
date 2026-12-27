# Catch2 enables its C++17 StringMaker specializations by the standard it is compiled with;
# build it with ours so tests never see declarations the library does not define
set(CMAKE_CXX_STANDARD 26)
FetchContent_MakeAvailable(Catch2)
list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
include(Catch)

# e33_module_tests(<module> SOURCES <files>... [NO_LINK]) — one test executable per module, linked only to that module
# (NO_LINK: for a module that is a stand-in for a system DLL and must not be linked into the test)
function(e33_module_tests module)
	cmake_parse_arguments(PARSE_ARGV 1 arg "NO_LINK" "" "SOURCES")
	set(target e33_${module}_tests)
	add_executable(${target} ${arg_SOURCES})
	set_target_properties(${target} PROPERTIES
		COMPILE_WARNING_AS_ERROR ON
		C_EXTENSIONS ON
		CXX_EXTENSIONS ON)
	target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/support")
	target_link_libraries(${target} PRIVATE e33_options Catch2::Catch2WithMain)
	if(NOT arg_NO_LINK)
		target_link_libraries(${target} PRIVATE e33::${module})
	endif()
	# POST_BUILD shares one test list across configurations.
	catch_discover_tests(${target} DISCOVERY_MODE PRE_TEST)
endfunction()

e33_module_tests(core
	SOURCES
		core/build_tests.cpp
		core/config_tests.cpp
		core/crash_tests.cpp
		core/files_tests.cpp
		core/hook_tests.cpp
		core/log_tests.cpp
		core/pe_tests.cpp
		core/perf_tests.cpp
		core/sig_tests.cpp
		core/task_queue_tests.cpp
		core/text_tests.cpp
		core/version_tests.cpp
		core/zip_tests.cpp)
target_compile_definitions(e33_core_tests PRIVATE
	E33_EXPECTED_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
	E33_EXPECTED_VERSION_MINOR=${PROJECT_VERSION_MINOR}
	E33_EXPECTED_VERSION_PATCH=${PROJECT_VERSION_PATCH})

target_link_libraries(e33_core_tests PRIVATE dbghelp)

e33_module_tests(ue
	SOURCES
		ue/ue_tests.cpp
		ue/build_check_tests.cpp
		ue/crash_tests.cpp
		ue/decision_table_tests.cpp
		ue/dispatch_bench_tests.cpp
		ue/dump_index_tests.cpp
		ue/journal_tests.cpp
		ue/maps_tests.cpp
		ue/script_tests.cpp
		ue/values_tests.cpp)
# decision_table_tests.cpp includes the module's private header
target_include_directories(e33_ue_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src/ue")

e33_module_tests(net
	SOURCES
		net/memory_transport.cpp
		net/memory_transport.hpp
		net/net_harness.hpp
		net/simulator.cpp
		net/simulator.hpp
		net/approval_tests.cpp
		net/codec_tests.cpp
		net/connection_tests.cpp
		net/discord_tests.cpp
		net/player_name_tests.cpp
		net/reconnect_tests.cpp
		net/session_tests.cpp
		net/steam_tests.cpp
		net/udp_tests.cpp)
# The tests exercise the private connection and session code.
target_include_directories(e33_net_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src/net")

e33_module_tests(game
	SOURCES
		game/gvas_builder.hpp
		game/probes.cpp
		game/probes.hpp
		game/replication_harness.hpp
		game/avatars_tests.cpp
		game/battle_tests.cpp
		game/cinematics_tests.cpp
		game/dialogue_native_tests.cpp
		game/dialogue_views_tests.cpp
		game/domains_tests.cpp
		game/flow_tests.cpp
		game/game_over_tests.cpp
		game/gvas_tests.cpp
		game/inventory_tests.cpp
		game/motion_tests.cpp
		game/progression_tests.cpp
		game/replication_tests.cpp
		game/roster_state_tests.cpp
		game/save_guard_tests.cpp
		game/story_state_tests.cpp
		game/systems_tests.cpp
		game/transitions_tests.cpp
		game/ue_access_tests.cpp
		game/world_enemies_tests.cpp
		game/world_hits_tests.cpp
		game/world_state_tests.cpp)
# The tests drive the module's private parts: the flows, the GVAS reader, the messages, the replication; the
# reflection helpers over the synthetic UE
target_include_directories(e33_game_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src/game")
target_link_libraries(e33_game_tests PRIVATE e33::net e33::ue)

# The ui logic and the texts are tested as pure functions, compiled straight in; the DX12/ImGui glue is verified in
# game.
e33_module_tests(ui NO_LINK
	SOURCES
		ui/ui_tests.cpp
		../src/ui/ui_logic.cpp
		../src/ui/text.cpp)
target_include_directories(e33_ui_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui"
	"${CMAKE_CURRENT_SOURCE_DIR}/../src/ui/include")
target_link_libraries(e33_ui_tests PRIVATE e33::net e33::game)

# The crash tests run this executable and let it die; it sits next to the test executable
add_executable(e33_crash_helper core/crash_helper.cpp)
set_target_properties(e33_crash_helper PROPERTIES
	COMPILE_WARNING_AS_ERROR ON
	C_EXTENSIONS ON
	CXX_EXTENSIONS ON)
target_link_libraries(e33_crash_helper PRIVATE e33::core e33_options)
add_dependencies(e33_core_tests e33_crash_helper)

# The proxy is tested as the game meets it: a stand-in game executable that imports version.dll runs next to a copy of
# the proxy and a stand-in mod. The paths of the built files reach the test through a generated header.
add_executable(e33_fake_game proxy/fake_game.cpp)
target_link_libraries(e33_fake_game PRIVATE e33_options version)
add_library(e33_fake_mod SHARED proxy/fake_mod.cpp)
target_link_libraries(e33_fake_mod PRIVATE e33_options)
set_target_properties(e33_fake_game e33_fake_mod PROPERTIES
	COMPILE_WARNING_AS_ERROR ON
	C_EXTENSIONS ON
	CXX_EXTENSIONS ON)

e33_module_tests(proxy NO_LINK SOURCES proxy/proxy_tests.cpp ../src/proxy/proxy.cpp)
target_compile_definitions(e33_proxy_tests PRIVATE E33_PROXY_TEST)
# The real mod runs in a stand-in game; its parts that need no game (the name journal's file, the build check's
# reference and report, the bug report's files and summary, Player.toml, Config.toml's keys) are compiled straight in.
e33_module_tests(mod NO_LINK
	SOURCES
		mod/bug_report_tests.cpp
		mod/build_check_tests.cpp
		mod/mod_tests.cpp
		mod/names_tests.cpp
		mod/perf_tests.cpp
		mod/player_file_tests.cpp
		mod/presence_tests.cpp
		mod/settings_tests.cpp
		../src/mod/bug_report.cpp
		../src/mod/build_check.cpp
		../src/mod/names.cpp
		../src/mod/perf.cpp
		../src/mod/player_file.cpp
		../src/mod/settings.cpp)
target_include_directories(e33_mod_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src/mod"
	"${CMAKE_CURRENT_SOURCE_DIR}/../src/ui/include")
target_link_libraries(e33_mod_tests PRIVATE e33::ue e33::net e33::game)
add_dependencies(e33_proxy_tests e33_proxy e33_fake_game e33_fake_mod)
add_dependencies(e33_mod_tests e33_proxy e33_fake_game e33_mod)
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>/built_files.hpp" CONTENT [=[
#pragma once

namespace e33::tests
{

inline constexpr wchar_t proxy_path[] = LR"($<TARGET_FILE:e33_proxy>)";
inline constexpr wchar_t fake_game_path[] = LR"($<TARGET_FILE:e33_fake_game>)";
inline constexpr wchar_t fake_mod_path[] = LR"($<TARGET_FILE:e33_fake_mod>)";
inline constexpr wchar_t mod_path[] = LR"($<TARGET_FILE:e33_mod>)";

} // namespace e33::tests
]=])
target_include_directories(e33_proxy_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>")
target_include_directories(e33_mod_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>")
