#pragma once

#include <e33/core/build.hpp>

#include <span>

namespace e33::mod
{

// Builds of the game this mod was developed against. A build not in the list still gets a start (the
// signatures decide whether it works), but is logged as unknown.
[[nodiscard]] std::span<const core::KnownBuild> known_builds() noexcept;

} // namespace e33::mod
