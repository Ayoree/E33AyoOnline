#pragma once

#include <e33/core/pe.hpp>
#include <e33/core/sig.hpp>

#include <expected>
#include <string>

// The game's own Steam rich presence: every write of it goes through OSS Steam's FOnlinePresenceSteam::SetPresence,
// which clears all the user's keys first.
namespace e33::ue::online_presence
{

using core::sig::make;
using core::sig::Need;

// void FOnlinePresenceSteam::SetPresence(const FUniqueNetId&, const FOnlineUserPresenceStatus&,
// const FOnPresenceTaskCompleteDelegate&)
inline constexpr core::sig::Signature set_presence
	= make("ue.online_presence_set", "40 55 53 56 57 41 55 41 56 48 8D AC 24 78 FA FF FF", Need::optional);

// `written` is called on the game's thread right after each SetPresence has returned.
[[nodiscard]] std::expected<void, std::string> install(
	const core::sig::Report& report, const core::pe::Image& image, void (*written)() noexcept);

} // namespace e33::ue::online_presence
