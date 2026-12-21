// Which saves are protected and the host's backups.
#include "save_guard.hpp"

#include "temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <fstream>
#include <string>

using namespace e33::game;
namespace fs = std::filesystem;

namespace
{

void write(const fs::path& path, const std::string& text)
{
	fs::create_directories(path.parent_path());
	std::ofstream(path, std::ios::binary) << text;
}

std::string read(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return std::string(std::istreambuf_iterator<char>(in), {});
}

// Populate a temporary Steam save folder with saves, settings and a backup.
fs::path make_save_folder(const fs::path& root)
{
	const fs::path folder = root / L"Saved" / L"SaveGames" / L"76561198000000001";
	write(folder / L"EXPEDITION_0.sav", "slot 0");
	write(folder / L"SavesContainer.sav", "slots");
	write(folder / L"PlatformSaveData.sav", "latest");
	write(folder / L"SharedGameUserSettings.sav", "settings");
	write(folder / L"EnhancedInputUserSettings.sav", "keys");
	write(folder / L"steam_autocloud.vdf", "cloud");
	write(folder / L"Backup" / L"EXPEDITION_0_2026_10_14_16_17_45.sav", "old slot 0");
	return folder;
}

} // namespace

TEST_CASE("every save-system name is protected except the player's settings", "[game][saves]")
{
	CHECK(save_guard::is_protected(L"76561198000000001/EXPEDITION_0"));
	CHECK(save_guard::is_protected(L"76561198000000001/SavesContainer"));
	CHECK(save_guard::is_protected(L"PlatformSaveData"));
	CHECK(save_guard::is_protected(L"76561198000000001\\Backup\\EXPEDITION_0_2026_10_14"));
	CHECK(save_guard::is_protected(L"SomethingTheGameAddsLater"));
	CHECK_FALSE(save_guard::is_protected(L"76561198000000001/SharedGameUserSettings"));
	CHECK_FALSE(save_guard::is_protected(L"enhancedinputusersettings"));
	CHECK(save_guard::is_protected(L""));
}

TEST_CASE("the backup key keeps two instances' saves apart", "[game][saves]")
{
	CHECK(save_guard::backup_key(fs::path(L"C:\\Users\\A\\AppData\\Local\\Sandfall\\Saved\\SaveGames\\765"))
		  == L"Saved-765");
	CHECK(save_guard::backup_key(fs::path(L"C:\\Users\\A\\AppData\\Local\\Sandfall\\Saved_B\\SaveGames\\765"))
		  == L"Saved_B-765");
}

TEST_CASE("a backup copies the game saves only and keeps the ten newest", "[game][saves]")
{
	const e33::tests::TempDir temp;
	const fs::path folder = make_save_folder(temp.path() / L"game");
	const fs::path root = temp.path() / L"SaveBackups";
	const auto start = std::chrono::system_clock::now();

	const auto first = save_guard::back_up(folder, root, start);
	REQUIRE(first);
	CHECK(first->parent_path() == root / L"Saved-76561198000000001");
	CHECK(read(*first / L"EXPEDITION_0.sav") == "slot 0");
	CHECK(fs::exists(*first / L"SavesContainer.sav"));
	CHECK(fs::exists(*first / L"PlatformSaveData.sav"));
	CHECK(read(*first / L"Backup" / L"EXPEDITION_0_2026_10_14_16_17_45.sav") == "old slot 0");
	CHECK_FALSE(fs::exists(*first / L"SharedGameUserSettings.sav"));
	CHECK_FALSE(fs::exists(*first / L"EnhancedInputUserSettings.sav"));
	CHECK_FALSE(fs::exists(*first / L"steam_autocloud.vdf"));

	// The same second gets its own folder
	const auto again = save_guard::back_up(folder, root, start);
	REQUIRE(again);
	CHECK(*again != *first);

	for (int i = 1; i <= 12; ++i)
	{
		REQUIRE(save_guard::back_up(folder, root, start + std::chrono::hours(i)));
	}
	std::size_t count = 0;
	for (const auto& entry : fs::directory_iterator(root / L"Saved-76561198000000001"))
	{
		CHECK(entry.is_directory());
		++count;
	}
	CHECK(count == save_guard::kept_backups);
	CHECK_FALSE(fs::exists(*first));
}

TEST_CASE("a backup without a known save folder fails and writes nothing", "[game][saves]")
{
	const e33::tests::TempDir temp;
	CHECK_FALSE(save_guard::back_up({}, temp.path() / L"SaveBackups", std::chrono::system_clock::now()));
	CHECK_FALSE(
		save_guard::back_up(temp.path() / L"missing", temp.path() / L"SaveBackups", std::chrono::system_clock::now()));
	CHECK_FALSE(fs::exists(temp.path() / L"SaveBackups"));
}
