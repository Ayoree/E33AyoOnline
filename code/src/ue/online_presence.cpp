#include <e33/ue/online_presence.hpp>

#include <e33/core/hook.hpp>

#include <atomic>

namespace e33::ue::online_presence
{

namespace
{

using SetPresenceFn = void(__fastcall*)(void* presence, const void* user, const void* status, const void* delegate);

core::hook::Hook g_set_presence;
std::atomic<void (*)() noexcept> g_written = nullptr;

void __fastcall set_presence_detour(void* presence, const void* user, const void* status, const void* delegate)
{
	g_set_presence.original<SetPresenceFn>()(presence, user, status, delegate);
	if (const auto written = g_written.load(std::memory_order_acquire))
	{
		written();
	}
}

} // namespace

std::expected<void, std::string> install(
	const core::sig::Report& report, const core::pe::Image& image, void (*written)() noexcept)
{
	const auto rva = report.rva(set_presence);
	if (!rva)
	{
		return std::unexpected(std::string("not found: ") + std::string(set_presence.name));
	}
	g_written.store(written, std::memory_order_release);
	auto hook
		= core::hook::install(set_presence.name, image.address(*rva), reinterpret_cast<void*>(&set_presence_detour));
	if (!hook)
	{
		return std::unexpected(hook.error());
	}
	g_set_presence = *hook;
	return {};
}

} // namespace e33::ue::online_presence
