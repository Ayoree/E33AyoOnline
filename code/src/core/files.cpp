#include <e33/core/files.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace e33::core::files
{

std::size_t remove_oldest(const std::filesystem::path& directory, std::wstring_view prefix, std::wstring_view extension,
	std::size_t keep) noexcept
{
	try
	{
		std::error_code error;
		std::vector<std::filesystem::path> matching;
		for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
		{
			const std::wstring name = it->path().filename().wstring();
			if (name.starts_with(prefix) && name.ends_with(extension) && it->is_regular_file(error))
			{
				matching.push_back(it->path());
			}
		}
		if (matching.size() <= keep)
		{
			return 0;
		}

		std::ranges::sort(matching);
		std::size_t removed = 0;
		for (std::size_t i = 0; i < matching.size() - keep; ++i)
		{
			removed += std::filesystem::remove(matching[i], error) ? 1 : 0;
		}
		return removed;
	}
	catch (...)
	{
		return 0;
	}
}

} // namespace e33::core::files
