cmake_minimum_required(VERSION 4.1)

function(read_credits output source)
	file(STRINGS "${source}" lines REGEX "Copyright [(]c[)]" ENCODING UTF-8)
	if(NOT lines)
		message(FATAL_ERROR "No copyright notice found in ${source}")
	endif()
	list(TRANSFORM lines REPLACE "^.*Copyright " "Copyright ")
	list(JOIN lines "\n" text)
	set(${output} "${text}" PARENT_SCOPE)
endfunction()

# Use stb's public domain option. SafetyHook's Boost license exempts object-only distribution.
read_credits(imgui "${IMGUI_DIR}/LICENSE.txt")
read_credits(font "${IMGUI_DIR}/imgui_draw.cpp")
read_credits(toml "${TOML_DIR}/toml.hpp")

# These components share the MIT terms shipped with Dear ImGui.
file(READ "${IMGUI_DIR}/LICENSE.txt" license)
string(REGEX MATCH "Permission is hereby granted.*" mit "${license}")
if(NOT mit)
	message(FATAL_ERROR "Expected the MIT license in ${IMGUI_DIR}/LICENSE.txt")
endif()
string(STRIP "${mit}" mit)

file(CONFIGURE OUTPUT "${OUTPUT}" CONTENT [=[E33AyoOnline third-party notices
================================

MIT License
-----------

Dear ImGui, including the Win32 and DirectX 12 backends
@imgui@
https://github.com/ocornut/imgui

ProggyClean, the fallback font embedded in Dear ImGui
@font@
https://github.com/bluescan/proggyfonts

toml++ and its UTF-8 decoder
@toml@
https://github.com/marzer/tomlplusplus
https://bjoern.hoehrmann.de/utf-8/decoder/dfa/

Zydis 4.0.0
Copyright (c) 2014-2021 Florian Bernd
Copyright (c) 2014-2021 Joel Höner
https://github.com/zyantific/zydis/tree/v4.0.0

Zycore-C 1.4.1 (bundled with Zydis)
Copyright (c) 2018-2020 Florian Bernd
Copyright (c) 2018-2020 Joel Höner
https://github.com/zyantific/zycore-c/tree/v1.4.1

The following terms apply to each component listed above.

@mit@
]=] @ONLY NEWLINE_STYLE LF)
