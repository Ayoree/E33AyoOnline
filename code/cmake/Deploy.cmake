# cmake -DPACKAGE_DIR=<build>/<config> -DDEPLOY_DIR=<game>/Sandfall/Binaries/Win64 -P Deploy.cmake
# Copies each game-ready file that differs into the game, but the config: once there is one, it is the player's
file(GLOB_RECURSE files RELATIVE "${PACKAGE_DIR}" "${PACKAGE_DIR}/*")
foreach(file IN LISTS files)
	set(target "${DEPLOY_DIR}/${file}")
	if(file STREQUAL "E33AyoOnline/Config.toml" AND EXISTS "${target}")
		message(STATUS "Kept ${target}")
		continue()
	endif()
	get_filename_component(directory "${target}" DIRECTORY)
	file(MAKE_DIRECTORY "${directory}")
	file(COPY_FILE "${PACKAGE_DIR}/${file}" "${target}" ONLY_IF_DIFFERENT)
endforeach()
