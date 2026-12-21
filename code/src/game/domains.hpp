#pragma once

#include "gvas.hpp"

#include <e33/game/coop.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace e33::game
{

// The domain of a top-level save property; nullopt for a property that is not hashed.
[[nodiscard]] std::optional<Domain> domain_of(std::string_view property) noexcept;
// True for a property in a domain or on the list of the ones left out on purpose.
[[nodiscard]] bool is_known(std::string_view property) noexcept;

struct Digest
{
	Hashes hashes{};
	std::vector<std::string> unknown; // properties on neither list
};

// XXH64 over each domain's properties in name order, each by gvas::canonical_hash: names without case, the entries
// of maps and sets in any order, without the struct fields a load resets. `data` is what `file` was read from; the
// properties in `left_out` are not hashed.
[[nodiscard]] Digest digest(
	const gvas::File& file, std::span<const std::byte> data, std::span<const std::string_view> left_out = {});

// World properties excluded from post-battle checks.
inline constexpr std::array<std::string_view, 2> left_out_after_battle{ "InteractedObjects",
	"TransientInteractedObjects" };

// A hashed top-level property whose bytes differ between two snapshots; a size of 0: not in that file. A map or a set
// in both names its entries that differ, by key.
struct Difference
{
	std::string property;
	Domain domain = Domain::party;
	std::size_t host = 0;
	std::size_t here = 0;
	std::vector<std::string> only_host;
	std::vector<std::string> only_here;
	std::vector<std::string> changed; // another value
};

// The hashed properties that differ, compared as digest() hashes them, with the same `left_out`.
[[nodiscard]] std::vector<Difference> differences(const gvas::File& host, std::span<const std::byte> host_data,
	const gvas::File& here, std::span<const std::byte> here_data, std::span<const std::string_view> left_out = {});

// Bit d set: domain d differs.
[[nodiscard]] std::uint8_t differing(const Hashes& a, const Hashes& b) noexcept;

} // namespace e33::game
