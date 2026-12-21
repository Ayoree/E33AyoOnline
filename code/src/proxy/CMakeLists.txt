e33_module(proxy SHARED SOURCES proxy.cpp)
# The import library would be called version.lib, like the one in the Windows SDK
set_target_properties(e33_proxy PROPERTIES
	OUTPUT_NAME version
	ARCHIVE_OUTPUT_NAME e33_proxy)
