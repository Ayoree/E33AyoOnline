add_executable(e33_namecheck main.cpp)
set_target_properties(e33_namecheck PROPERTIES
	COMPILE_WARNING_AS_ERROR ON
	C_EXTENSIONS ON
	CXX_EXTENSIONS ON)
target_link_libraries(e33_namecheck PRIVATE e33::core e33::ue e33_options)
