#pragma once

#include <e33/core/sig.hpp>

#include <span>

namespace e33::ue
{

// Every signature of this module, for the scan done once at startup
[[nodiscard]] std::span<const core::sig::Signature* const> signatures() noexcept;

} // namespace e33::ue
