#pragma once

#include <e33/ue/objects.hpp>

#include <e33/core/pe.hpp>
#include <e33/core/sig.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// UGameplayStatics serializes saves in memory. FGenericSaveGameSystem handles .sav files.
namespace e33::ue::save_games
{

using core::sig::make;
using core::sig::Need;

// bool UGameplayStatics::SaveGameToMemory(USaveGame*, TArray<uint8>&)
inline constexpr core::sig::Signature to_memory_function
	= make("ue.save_game_to_memory", "48 89 5C 24 10 48 89 7C 24 18 55 48 8D AC 24 30 FF FF FF", Need::optional);
// USaveGame* UGameplayStatics::LoadGameFromMemory(const TArray<uint8>&)
inline constexpr core::sig::Signature from_memory_function
	= make("ue.load_game_from_memory", "48 89 5C 24 20 55 48 8D AC 24 10 FF FF FF", Need::optional);
// FGenericSaveGameSystem::SaveGame(bool, const TCHAR* Name, int32 UserIndex, const TArray<uint8>&)
inline constexpr core::sig::Signature system_save = make("ue.save_game_system_save",
	"48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 40 49 8B D8 48 8B F9 E8 ?? ?? ?? ??", Need::optional);
// FGenericSaveGameSystem::LoadGame(bool, const TCHAR* Name, int32 UserIndex, TArray<uint8>&)
inline constexpr core::sig::Signature system_load
	= make("ue.save_game_system_load", "40 53 48 83 EC 30 48 8B 01 48 8D 54 24 20 FF 50 70", Need::optional);
// FGenericSaveGameSystem::DeleteGame(bool, const TCHAR* Name, int32 UserIndex)
inline constexpr core::sig::Signature system_delete = make("ue.save_game_system_delete",
	"48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 40 49 8B D8", Need::optional);
// FString FGenericSaveGameSystem::GetSaveGamePath(const TCHAR* Name)
inline constexpr core::sig::Signature save_game_path = make(
	"ue.save_game_path", "48 89 5C 24 08 57 48 83 EC 20 49 8B F8 48 8B DA E8 ?? ?? ?? ?? 83 78 08 00", Need::optional);

// Installs the save-system hooks; they pass everything through until a filter is set. Called once from E33Init.
// An error names what is missing; the functions below then report it.
[[nodiscard]] std::expected<void, std::string> install(const core::sig::Report& report, const core::pe::Image& image);
[[nodiscard]] bool is_ready() noexcept;

enum class Operation : std::uint8_t
{
	write,
	remove,
};

// Returns true to keep the operation off the disk; the game is told it succeeded. `name` is the slot name the game
// passes, with its "<SteamID>/" prefix. Called on the engine's worker threads.
using Filter = bool (*)(std::wstring_view name, Operation operation) noexcept;
void set_filter(Filter filter) noexcept;

// The GVAS bytes of a USaveGame. Game thread.
[[nodiscard]] std::expected<std::vector<std::byte>, std::string> to_memory(UObject* save_game);
// The USaveGame in GVAS bytes, or null if the engine rejects them. Nothing references it: use it in the same
// game-thread task. Game thread.
[[nodiscard]] UObject* from_memory(std::span<const std::byte> bytes);

// The folder the game keeps its saves in, known once the game has used its save system (it reads its containers
// at boot); empty until then. Any thread.
[[nodiscard]] std::filesystem::path folder();

} // namespace e33::ue::save_games
