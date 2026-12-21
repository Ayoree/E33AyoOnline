e33_module(ui STATIC
	SOURCES
		include/e33/ui/overlay.hpp
		internal.hpp
		ui_logic.hpp
		ui_logic.cpp
		text.hpp
		text.cpp
		fonts.hpp
		fonts.cpp
		input.hpp
		input.cpp
		renderer_dx12.hpp
		renderer_dx12.cpp
		overlay.cpp
		windows/windows.hpp
		windows/hook_stats.cpp
		windows/network.cpp
		windows/game.cpp
		windows/replication.cpp
		windows/avatars.cpp
		windows/battle.cpp
		windows/performance.cpp
		windows/session.cpp
	PUBLIC core
	PRIVATE net game)
target_link_libraries(e33_ui PRIVATE imgui d3d12 dxgi shell32)
