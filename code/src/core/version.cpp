#include <e33/core/version.hpp>

#include "version_config.hpp"

namespace e33::core
{

Version mod_version() noexcept
{
	return { detail::version_major, detail::version_minor, detail::version_patch };
}

} // namespace e33::core
