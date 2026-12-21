#pragma once

#include <e33/ue/fname.hpp>
#include <e33/ue/reflection.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// A reflected value as bytes and back, by its property's kind: a struct a writer of the game takes, sent to another
// machine of the same game build and built again there as that writer's parameter. Bools, bytes and enums, int32,
// int64, floats, doubles and names; soft references and references to assets, by their paths; structs, arrays and maps
// of them. Any other kind is refused with its name. Game thread only: the containers are the engine's.
namespace e33::ue::values
{

inline constexpr std::int32_t max_elements = 4096;
inline constexpr std::size_t max_depth = 8;
inline constexpr std::size_t max_name_bytes = 1024;
inline constexpr std::size_t max_path_bytes = 1024;

// The name for a text as the engine makes it (KismetStringLibrary::Conv_StringToName); nullopt when it cannot.
using NameOf = std::function<std::optional<FName>(std::wstring_view text)>;
// Loads the asset `asset` of the package `package` ("/Game/A/B", "B"): what the load gave (nullptr for nothing), or why
// it could not; build_check::load_blocking in the game.
using LoadAsset
	= std::function<std::expected<UObject*, std::string>(std::wstring_view package, std::wstring_view asset)>;
// Properties left out by their names, at any depth: encode writes nothing for them, decode reads nothing and leaves
// them zero, whatever their kind.
using Skipped = std::span<const std::wstring_view>;

// The value at `value`, laid out as `property` says.
[[nodiscard]] std::expected<std::vector<std::byte>, std::string> encode(
	const reflection::Property& property, const void* value, Skipped skipped = {});

// Builds the value `bytes` hold into `out`, zeroed memory of the property's size: its arrays' elements and strings on
// the engine heap, its maps' pairs added through the engine's own map code (ue::maps), an asset found by its path,
// else loaded through `load` (none: not loaded). A failure frees what was built and leaves `out` zeroed.
[[nodiscard]] std::expected<void, std::string> decode(const reflection::Property& property,
	std::span<const std::byte> bytes, void* out, const NameOf& name_of, const LoadAsset& load = {},
	Skipped skipped = {});

// Frees what decode built in `value` (its arrays', strings' and maps' engine memory, the elements' and pairs' first)
// and zeroes it.
void free(const reflection::Property& property, void* value);

// A soft reference's path as encode writes it: "<package>.<asset>", then ":<sub path>" when it has one; empty for none.
[[nodiscard]] std::string soft_text(const void* value);
// The bytes encode writes for a soft reference whose soft_text is `text`, for decode to build it from the text alone.
[[nodiscard]] std::expected<std::vector<std::byte>, std::string> encode_soft(std::string_view text);

} // namespace e33::ue::values
