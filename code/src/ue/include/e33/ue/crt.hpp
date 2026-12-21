#pragma once

#include <cstdint>

// The game's own C runtime (the UCRT, ucrtbase.dll), which the Kismet random functions draw from through FMath. The
// mod links the static runtime, so its own srand would seed another generator.
namespace e33::ue::crt
{

// Seeds the calling thread's generator in the game's runtime; false when ucrtbase.dll or its srand is missing.
bool seed(std::uint32_t value) noexcept;

} // namespace e33::ue::crt
