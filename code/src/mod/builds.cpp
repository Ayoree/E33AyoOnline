#include "builds.hpp"

#include <array>

namespace e33::mod
{

std::span<const core::KnownBuild> known_builds() noexcept
{
	static constexpr std::array builds{
		// Match each Steam build to the CodeView ID of SandFall-Win64-Shipping.exe.
		core::KnownBuild{
			23765773, { { 0x93f4a7c3, 0x19c3, 0x0a31, { 0x38, 0x24, 0x1e, 0x46, 0x8a, 0x81, 0x0e, 0xec } }, 1 } },
	};
	return builds;
}

} // namespace e33::mod
