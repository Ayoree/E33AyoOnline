add_library(e33_options INTERFACE)

target_compile_features(e33_options INTERFACE cxx_std_26 c_std_23)
target_compile_options(e33_options INTERFACE /W4 /utf-8 /EHsc)
target_compile_definitions(e33_options INTERFACE
	NOMINMAX
	WIN32_LEAN_AND_MEAN
	UNICODE
	_UNICODE
	_WIN32_WINNT=0x0A00)
