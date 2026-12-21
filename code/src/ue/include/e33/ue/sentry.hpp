#pragma once

#include <e33/core/pe.hpp>
#include <e33/core/sig.hpp>

#include <expected>
#include <string>

namespace e33::ue::sentry
{

// sentry_init(sentry_options_t*) of the sentry-native library linked into the game. It is the only place that
// starts the crash reporter process, and the game reaches it from a single call site.
inline constexpr core::sig::Signature sentry_init
	= core::sig::make("ue.sentry_init", "48 89 5C 24 18 55 48 83 EC 30 48 8B D9", core::sig::Need::optional);

// sentry_options_free(sentry_options_t*): what sentry_init itself does with the options when it fails.
inline constexpr core::sig::Signature sentry_options_free = core::sig::make("ue.sentry_options_free",
	"48 85 C9 0F 84 ?? ?? ?? ?? 57 48 83 EC 20 48 8B F9 B8 FF FF FF FF F0 0F C1 81 DC 00 00 00",
	core::sig::Need::optional);

// Makes sentry_init fail at once. The game then runs as if Sentry were not configured: no reporter process, no
// reports of crashes with the mod loaded.
[[nodiscard]] std::expected<void, std::string> disable(const core::sig::Report& report, const core::pe::Image& image);

} // namespace e33::ue::sentry
