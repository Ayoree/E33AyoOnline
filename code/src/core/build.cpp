#include <e33/core/build.hpp>

#include <algorithm>
#include <cstring>

namespace e33::core
{

std::optional<BuildId> read_build_id(const pe::Image& image)
{
	const auto code_view = image.code_view();
	if (!code_view)
	{
		return std::nullopt;
	}

	// The record stores the GUID in the in-memory layout of the Windows GUID structure
	BuildId id{};
	std::memcpy(&id.guid, code_view->guid.data(), sizeof(id.guid));
	id.age = code_view->age;
	return id;
}

const KnownBuild* find_known_build(std::span<const KnownBuild> known, const BuildId& id) noexcept
{
	const auto found = std::ranges::find(known, id, &KnownBuild::id);
	return found == known.end() ? nullptr : &*found;
}

} // namespace e33::core
