#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace e33::game::gvas
{

// The hash of one tagged property, tag and value, as the game means it rather than as the bytes happen to fall:
// names (FName: property, type and value names) compare without case, since each process keeps the spelling it met
// first; the entries of maps and sets count in any order, the order they were added in. Structs are walked to their
// fields. What it cannot parse it hashes as bytes. `property` is the property's slice of a GVAS file. A struct field
// named in `skipped` (without case) counts as absent wherever it is. An array property or struct field named in
// `any_order` counts its elements in any order, as a set's.
[[nodiscard]] std::uint64_t canonical_hash(std::span<const std::byte> property,
	std::span<const std::string_view> skipped = {}, std::span<const std::string_view> any_order = {});

// An entry of a map or a set: its key as text (a name in lower case, or a string), or else its hash in hex; the hash of
// its value as canonical_hash takes it, 0 in a set.
struct Keyed
{
	std::string key;
	std::uint64_t value = 0;
	friend bool operator==(const Keyed&, const Keyed&) = default;
};
// The entries of a top-level map or set property, in their order; nullopt for any other property, or one that does
// not parse.
[[nodiscard]] std::optional<std::vector<Keyed>> entries(std::span<const std::byte> property,
	std::span<const std::string_view> skipped = {}, std::span<const std::string_view> any_order = {});

} // namespace e33::game::gvas
