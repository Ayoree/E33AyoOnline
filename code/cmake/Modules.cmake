# Modules each module may see, including transitively through PUBLIC links.
# The whole graph is declared up front; modules are created with their first code.
set(E33_MODULES core ue net game ui mod proxy)
set(E33_ALLOWED_core "")
set(E33_ALLOWED_ue core)
set(E33_ALLOWED_net core)
set(E33_ALLOWED_game core ue net)
set(E33_ALLOWED_ui core net game)
set(E33_ALLOWED_mod core ue net game ui)
set(E33_ALLOWED_proxy "")

# e33_module(<name> <STATIC|SHARED> SOURCES <files>... [PUBLIC <modules>...] [PRIVATE <modules>...])
function(e33_module name type)
	cmake_parse_arguments(PARSE_ARGV 2 arg "" "" "SOURCES;PUBLIC;PRIVATE")

	if(arg_UNPARSED_ARGUMENTS)
		message(FATAL_ERROR "e33_module(${name}): unexpected arguments: ${arg_UNPARSED_ARGUMENTS}")
	endif()
	if(NOT name IN_LIST E33_MODULES)
		message(FATAL_ERROR "e33_module(${name}): '${name}' is not in the module table (cmake/Modules.cmake)")
	endif()
	if(NOT type STREQUAL "STATIC" AND NOT type STREQUAL "SHARED")
		message(FATAL_ERROR "e33_module(${name}): type must be STATIC or SHARED, got '${type}'")
	endif()
	if(NOT arg_SOURCES)
		message(FATAL_ERROR "e33_module(${name}): SOURCES is empty")
	endif()

	set(visible ${name})
	foreach(dep IN LISTS arg_PUBLIC arg_PRIVATE)
		if(NOT TARGET e33_${dep})
			message(FATAL_ERROR "e33_module(${name}): module '${dep}' does not exist yet; add its directory before '${name}'")
		endif()
		get_target_property(dep_visible e33_${dep} E33_VISIBLE_MODULES)
		foreach(seen IN LISTS dep_visible)
			if(NOT seen IN_LIST E33_ALLOWED_${name})
				if(seen STREQUAL dep)
					message(FATAL_ERROR "e33_module(${name}): '${name}' must not depend on '${dep}' (allowed: ${E33_ALLOWED_${name}})")
				else()
					message(FATAL_ERROR "e33_module(${name}): '${name}' must not see '${seen}', which '${dep}' exposes through a PUBLIC link (allowed: ${E33_ALLOWED_${name}})")
				endif()
			endif()
		endforeach()
	endforeach()
	foreach(dep IN LISTS arg_PUBLIC)
		get_target_property(dep_visible e33_${dep} E33_VISIBLE_MODULES)
		list(APPEND visible ${dep_visible})
	endforeach()
	list(REMOVE_DUPLICATES visible)

	add_library(e33_${name} ${type} ${arg_SOURCES})
	add_library(e33::${name} ALIAS e33_${name})
	set_target_properties(e33_${name} PROPERTIES
		E33_VISIBLE_MODULES "${visible}"
		COMPILE_WARNING_AS_ERROR ON
		C_EXTENSIONS ON
		CXX_EXTENSIONS ON)
	target_include_directories(e33_${name} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")

	list(TRANSFORM arg_PUBLIC PREPEND "e33::" OUTPUT_VARIABLE public_targets)
	list(TRANSFORM arg_PRIVATE PREPEND "e33::" OUTPUT_VARIABLE private_targets)
	target_link_libraries(e33_${name}
		PUBLIC ${public_targets}
		PRIVATE e33_options ${private_targets})
endfunction()
