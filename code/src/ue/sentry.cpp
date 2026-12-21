#include <e33/ue/sentry.hpp>

#include <e33/core/hook.hpp>
#include <e33/core/log.hpp>

#include <atomic>

namespace e33::ue::sentry
{

namespace
{

using OptionsFreeFn = void (*)(void*);

OptionsFreeFn g_options_free = nullptr;
std::atomic<bool> g_logged = false;

// sentry_init returns 0 on success and 1 on failure, and on failure it releases the options it was given
int sentry_init_detour(void* options)
{
	if (g_options_free != nullptr)
	{
		g_options_free(options);
	}
	if (!g_logged.exchange(true))
	{
		core::log::info("sentry: sentry_init refused, the game's crash reports are off while the mod is loaded");
	}
	return 1;
}

} // namespace

std::expected<void, std::string> disable(const core::sig::Report& report, const core::pe::Image& image)
{
	const auto init_rva = report.rva(sentry_init);
	if (!init_rva)
	{
		return std::unexpected("sentry_init was not found; the game's crash reports stay on");
	}

	const auto free_rva = report.rva(sentry_options_free);
	if (free_rva)
	{
		g_options_free = reinterpret_cast<OptionsFreeFn>(image.address(*free_rva));
	}
	else
	{
		core::log::warn("sentry_options_free was not found; the options handed to sentry_init will leak");
	}

	const auto installed
		= core::hook::install("ue.sentry_init", image.address(*init_rva), reinterpret_cast<void*>(&sentry_init_detour));
	if (!installed)
	{
		return std::unexpected(installed.error());
	}
	return {};
}

} // namespace e33::ue::sentry
