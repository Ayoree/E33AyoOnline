// Stands in for E33AyoOnline.dll in proxy_tests.cpp. E33Init leaves a marker next to the game executable and
// returns what the environment variable E33_FAKE_INIT_RESULT says ("false" to refuse, anything else to accept).
#include <windows.h>

#include <cstring>
#include <filesystem>
#include <fstream>

extern "C" __declspec(dllexport) bool E33Init()
{
	wchar_t path[MAX_PATH];
	const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
	if (length > 0 && length < MAX_PATH)
	{
		std::ofstream(std::filesystem::path(path).parent_path() / "init.marker") << "called";
	}

	char result[16]{};
	GetEnvironmentVariableA("E33_FAKE_INIT_RESULT", result, sizeof(result));
	return std::strcmp(result, "false") != 0;
}
