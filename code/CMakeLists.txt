# 4.1 is the first CMake that knows the C++26 flag for clang-cl
cmake_minimum_required(VERSION 4.1)

project(Expedition33AyoOnline VERSION 0.1.0 LANGUAGES C CXX)

foreach(lang C CXX)
	if(NOT CMAKE_${lang}_COMPILER_ID STREQUAL "Clang" OR NOT CMAKE_${lang}_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
		message(FATAL_ERROR "${lang} compiler must be clang-cl (see CMakePresets.json), got ${CMAKE_${lang}_COMPILER}")
	endif()
	# 22 is the first clang-cl verified with the C++26 features the project uses
	if(CMAKE_${lang}_COMPILER_VERSION VERSION_LESS 22)
		message(FATAL_ERROR "${lang} compiler must be clang-cl 22 or newer, got ${CMAKE_${lang}_COMPILER_VERSION}")
	endif()
endforeach()

# No C++ modules are imported. Avoid scanning MSVC's std.ixx with clang-cl.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# Global on purpose: FetchContent dependencies must share the CRT and debug info format with our code
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded)
# /O2 already splits functions. Split data too so the linker can drop unused tables.
add_compile_options("$<$<CONFIG:Release>:/Gw>")
add_link_options("$<$<CONFIG:Release>:/DEBUG;/OPT:REF;/OPT:ICF;/PDBALTPATH:%_PDB%>")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(Options)
include(Modules)

include(Dependencies)

add_subdirectory(src/core)
add_subdirectory(src/proxy)
add_subdirectory(src/ue)
add_subdirectory(src/net)
add_subdirectory(src/game)
add_subdirectory(src/ui)
add_subdirectory(src/mod)
add_subdirectory(tools/sigcheck)
add_subdirectory(tools/namecheck)

# Keep Release symbols for crash analysis outside the game-ready directory.
set_target_properties(e33_proxy e33_mod PROPERTIES PDB_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/symbols/Release")
set(E33_PACKAGE_DIR "${CMAKE_BINARY_DIR}/$<CONFIG>")
set(notices_file "${E33_PACKAGE_DIR}/E33AyoOnline/THIRD_PARTY_NOTICES.txt")
set(notices_command "${CMAKE_COMMAND}" "-DOUTPUT=${notices_file}"
	"-DIMGUI_DIR=${imgui_SOURCE_DIR}" "-DTOML_DIR=${tomlplusplus_SOURCE_DIR}"
	-P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ThirdPartyNotices.cmake")
set(old_symbols "${E33_PACKAGE_DIR}/$<TARGET_PDB_FILE_NAME:e33_proxy>"
	"${E33_PACKAGE_DIR}/E33AyoOnline/$<TARGET_PDB_FILE_NAME:e33_mod>")
add_custom_target(e33_package ALL
	BYPRODUCTS "$<$<CONFIG:Release>:${notices_file}>"
	COMMAND "${CMAKE_COMMAND}" -E make_directory "${E33_PACKAGE_DIR}/E33AyoOnline"
	COMMAND "${CMAKE_COMMAND}" -E copy_if_different $<TARGET_FILE:e33_proxy>
		"$<$<CONFIG:Debug>:$<TARGET_PDB_FILE:e33_proxy>>" "${E33_PACKAGE_DIR}"
	COMMAND "${CMAKE_COMMAND}" -E copy_if_different $<TARGET_FILE:e33_mod>
		"$<$<CONFIG:Debug>:$<TARGET_PDB_FILE:e33_mod>>" "$<$<CONFIG:Release>:${CMAKE_CURRENT_SOURCE_DIR}/../LICENSE>"
		"${E33_PACKAGE_DIR}/E33AyoOnline"
	COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/Config.example.toml"
		"${E33_PACKAGE_DIR}/E33AyoOnline/Config.toml"
	COMMAND "$<$<CONFIG:Release>:${notices_command}>"
	COMMAND "$<$<CONFIG:Release>:${CMAKE_COMMAND};-E;rm;-f;${old_symbols}>"
	COMMENT "Gathering the mod's files in ${CMAKE_BINARY_DIR}/$<CONFIG>"
	COMMAND_EXPAND_LISTS
	VERBATIM)
add_dependencies(e33_package e33_proxy e33_mod)

# Set E33_DEPLOY_DIR to enable the optional e33_deploy target.
set(E33_DEPLOY_DIR "" CACHE PATH "Sandfall/Binaries/Win64 directory of the game for the e33_deploy target")
if(E33_DEPLOY_DIR)
	add_custom_target(e33_deploy
		COMMAND "${CMAKE_COMMAND}" "-DPACKAGE_DIR=${E33_PACKAGE_DIR}" "-DDEPLOY_DIR=${E33_DEPLOY_DIR}" -P
			"${CMAKE_CURRENT_SOURCE_DIR}/cmake/Deploy.cmake"
		COMMENT "Copying the mod into ${E33_DEPLOY_DIR}"
		VERBATIM)
	add_dependencies(e33_deploy e33_package)
endif()

option(E33_BUILD_TESTS "Build unit tests" ON)
if(E33_BUILD_TESTS)
	enable_testing()
	add_subdirectory(tests)
endif()
