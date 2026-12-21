include(FetchContent)

# Catch2 3.16.1, BSL-1.0
FetchContent_Declare(Catch2
	URL https://github.com/catchorg/Catch2/archive/refs/tags/v3.16.1.tar.gz
	URL_HASH SHA256=d16bd1b8b2364918bd472cb216394acb93bde6784890df0d91bccfb3f28d777d
	SYSTEM
	EXCLUDE_FROM_ALL)

# SafetyHook 0.7.0 (BSL-1.0) amalgamated with Zydis and Zycore (MIT)
FetchContent_Declare(safetyhook
	URL https://github.com/cursey/safetyhook/releases/download/v0.7.0/safetyhook-amalgamated-zydis.zip
	URL_HASH SHA256=505d4c07ec1c5b94a17f3906ca86afbe1264e738d8becaa244866694c6200c2c
	SYSTEM
	EXCLUDE_FROM_ALL)

# toml++ 3.4.0, MIT; single-header release
FetchContent_Declare(tomlplusplus
	URL https://raw.githubusercontent.com/marzer/tomlplusplus/v3.4.0/toml.hpp
	URL_HASH SHA256=6b5172ad4dd6519aec67b919181fa7a38a2234131e5b2afa232dfe444819783e
	DOWNLOAD_NO_EXTRACT TRUE
	SYSTEM
	EXCLUDE_FROM_ALL)

# Dear ImGui 1.91.5, MIT; the overlay and its Win32/DX12 backends
FetchContent_Declare(imgui
	URL https://github.com/ocornut/imgui/archive/refs/tags/v1.91.5.tar.gz
	URL_HASH SHA256=2aa2d169c569368439e5d5667e0796d09ca5cc6432965ce082e516937d7db254
	SYSTEM
	EXCLUDE_FROM_ALL)

FetchContent_MakeAvailable(safetyhook tomlplusplus imgui)

# Both archives carry no CMake project, so their targets are declared here
add_library(safetyhook STATIC "${safetyhook_SOURCE_DIR}/safetyhook.cpp" "${safetyhook_SOURCE_DIR}/Zydis.c")
target_include_directories(safetyhook SYSTEM PUBLIC "${safetyhook_SOURCE_DIR}")
target_compile_features(safetyhook PUBLIC cxx_std_23)
target_compile_definitions(safetyhook PRIVATE WIN32_LEAN_AND_MEAN)

# Out of <build>/<config>, which holds the mod's game-ready files
set_target_properties(safetyhook PROPERTIES ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/_deps/lib")

add_library(tomlplusplus INTERFACE)
target_include_directories(tomlplusplus SYSTEM INTERFACE "${tomlplusplus_SOURCE_DIR}")
target_compile_definitions(tomlplusplus INTERFACE TOML_EXCEPTIONS=0 "$<$<CONFIG:Release>:TOML_ENABLE_FORMATTERS=0>")

# ImGui ships no CMake project, so its target and the chosen sources are declared here
add_library(imgui STATIC
	"${imgui_SOURCE_DIR}/imgui.cpp"
	"${imgui_SOURCE_DIR}/imgui_draw.cpp"
	"${imgui_SOURCE_DIR}/imgui_tables.cpp"
	"${imgui_SOURCE_DIR}/imgui_widgets.cpp"
	"${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp"
	"${imgui_SOURCE_DIR}/backends/imgui_impl_dx12.cpp")
target_include_directories(imgui SYSTEM PUBLIC "${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/backends")
target_compile_features(imgui PUBLIC cxx_std_23)
# The overlay is keyboard and mouse only; keep the backend's gamepad read off so ImGui does not link XInput.
target_compile_definitions(imgui
	PRIVATE WIN32_LEAN_AND_MEAN IMGUI_IMPL_WIN32_DISABLE_GAMEPAD
	PUBLIC "$<$<CONFIG:Release>:IMGUI_DISABLE_DEBUG_TOOLS;IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS>")
target_link_libraries(imgui PRIVATE d3dcompiler)
set_target_properties(imgui PROPERTIES ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/_deps/lib")
