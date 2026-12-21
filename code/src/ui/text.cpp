#include "text.hpp"

#include <atomic>

namespace e33::ui
{

namespace
{
std::atomic<bool> g_russian = false;
} // namespace

void set_russian_in_force(bool russian) noexcept
{
	g_russian.store(russian, std::memory_order_relaxed);
}

bool russian_in_force() noexcept
{
	return g_russian.load(std::memory_order_relaxed);
}

std::string with_id(std::string_view text, std::string_view id)
{
	return std::format("{}###{}", text, id);
}

} // namespace e33::ui
