#include "save_guard.hpp"

#include <e33/core/text.hpp>

#include <algorithm>
#include <array>
#include <ctime>
#include <cwctype>
#include <system_error>
#include <vector>

namespace e33::game::save_guard
{

namespace
{

namespace fs = std::filesystem;

constexpr std::array<std::wstring_view, 2> settings{ L"SharedGameUserSettings", L"EnhancedInputUserSettings" };
constexpr std::size_t stamp_length = 19; // yyyy-mm-dd_HH-MM-SS

bool equal_ignoring_case(std::wstring_view a, std::wstring_view b) noexcept
{
	return std::ranges::equal(a, b,
		[](wchar_t x, wchar_t y)
		{
			return std::towlower(x) == std::towlower(y);
		});
}

bool is_stamp(const std::wstring& name) noexcept
{
	return name.size() >= stamp_length && std::iswdigit(name[0]) && name[4] == L'-' && name[10] == L'_';
}

std::expected<void, std::string> copy_saves(const fs::path& from, const fs::path& to)
{
	std::error_code error;
	if (!fs::is_directory(from, error))
	{
		return {};
	}
	fs::create_directories(to, error);
	if (error)
	{
		return std::unexpected("cannot create " + core::text::to_utf8(to.wstring()) + ": " + error.message());
	}
	// The error code forms throughout: a failed read is reported, not thrown
	for (fs::directory_iterator it(from, error), end; !error && it != end; it.increment(error))
	{
		const fs::path& path = it->path();
		std::error_code file_error;
		if (!it->is_regular_file(file_error) || !equal_ignoring_case(path.extension().wstring(), L".sav")
			|| !is_protected(path.stem().wstring()))
		{
			continue;
		}
		fs::copy_file(path, to / path.filename(), fs::copy_options::overwrite_existing, file_error);
		if (file_error)
		{
			return std::unexpected("cannot copy " + core::text::to_utf8(path.wstring()) + ": " + file_error.message());
		}
	}
	if (error)
	{
		return std::unexpected("cannot read " + core::text::to_utf8(from.wstring()) + ": " + error.message());
	}
	return {};
}

} // namespace

std::wstring stamp(std::chrono::system_clock::time_point now)
{
	const std::time_t time = std::chrono::system_clock::to_time_t(now);
	std::tm local{};
	localtime_s(&local, &time);
	std::array<wchar_t, 32> text{};
	const std::size_t length = std::wcsftime(text.data(), text.size(), L"%Y-%m-%d_%H-%M-%S", &local);
	return std::wstring(text.data(), length);
}

bool is_protected(std::wstring_view name) noexcept
{
	const std::size_t slash = name.find_last_of(L"/\\");
	const std::wstring_view leaf = slash == std::wstring_view::npos ? name : name.substr(slash + 1);
	if (leaf.empty())
	{
		return true;
	}
	return std::ranges::none_of(settings,
		[&](std::wstring_view setting)
		{
			return equal_ignoring_case(leaf, setting);
		});
}

std::wstring backup_key(const fs::path& save_folder)
{
	// <...>\Saved\SaveGames\<SteamID>
	const fs::path saved = save_folder.parent_path().parent_path();
	return saved.filename().wstring() + L"-" + save_folder.filename().wstring();
}

std::expected<fs::path, std::string> back_up(
	const fs::path& save_folder, const fs::path& root, std::chrono::system_clock::time_point now, std::size_t keep)
{
	std::error_code error;
	if (save_folder.empty() || !fs::is_directory(save_folder, error))
	{
		return std::unexpected("the save folder is not known");
	}
	const fs::path base = root / backup_key(save_folder);
	fs::path target = base / stamp(now);
	for (int n = 2; fs::exists(target, error); ++n)
	{
		target = base / (stamp(now) + L"_" + std::to_wstring(n));
	}
	if (auto copied = copy_saves(save_folder, target); !copied)
	{
		return std::unexpected(copied.error());
	}
	if (auto copied = copy_saves(save_folder / L"Backup", target / L"Backup"); !copied)
	{
		return std::unexpected(copied.error());
	}

	std::vector<fs::path> backups;
	for (fs::directory_iterator it(base, error), end; !error && it != end; it.increment(error))
	{
		std::error_code entry_error;
		if (it->is_directory(entry_error) && is_stamp(it->path().filename().wstring()))
		{
			backups.push_back(it->path());
		}
	}
	std::ranges::sort(backups);
	while (backups.size() > keep)
	{
		fs::remove_all(backups.front(), error);
		backups.erase(backups.begin());
	}
	return target;
}

} // namespace e33::game::save_guard
