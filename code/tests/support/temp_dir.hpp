#pragma once

#include <windows.h>

#include <atomic>
#include <filesystem>
#include <format>

namespace e33::tests
{

// A fresh directory under the system temp directory, removed with its contents on destruction
class TempDir
{
public:
	TempDir()
	{
		static std::atomic<unsigned> counter = 0;
		m_path = std::filesystem::temp_directory_path()
				 / std::format("e33-test-{}-{}-{}", GetCurrentProcessId(), GetTickCount64(), counter.fetch_add(1));
		std::filesystem::create_directories(m_path);
	}

	~TempDir()
	{
		std::error_code error;
		std::filesystem::remove_all(m_path, error);
	}

	TempDir(const TempDir&) = delete;
	TempDir& operator=(const TempDir&) = delete;

	[[nodiscard]] const std::filesystem::path& path() const noexcept
	{
		return m_path;
	}

private:
	std::filesystem::path m_path;
};

} // namespace e33::tests
