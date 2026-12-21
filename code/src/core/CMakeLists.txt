configure_file(version_config.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/version_config.hpp" @ONLY)

e33_module(core STATIC
	SOURCES
		include/e33/core/build.hpp
		include/e33/core/config.hpp
		include/e33/core/crash.hpp
		include/e33/core/files.hpp
		include/e33/core/hook.hpp
		include/e33/core/log.hpp
		include/e33/core/pe.hpp
		include/e33/core/perf.hpp
		include/e33/core/sig.hpp
		include/e33/core/text.hpp
		include/e33/core/version.hpp
		include/e33/core/zip.hpp
		build.cpp
		config.cpp
		crash.cpp
		files.cpp
		hook.cpp
		log.cpp
		pe.cpp
		perf.cpp
		sig.cpp
		text.cpp
		version.cpp
		zip.cpp)
target_include_directories(e33_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(e33_core PRIVATE safetyhook tomlplusplus)
