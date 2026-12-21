#pragma once

#include <e33/core/pe.hpp>
#include <e33/core/sig.hpp>

#include <expected>
#include <optional>
#include <string>

struct _EXCEPTION_RECORD;

namespace e33::ue::crash
{

// ReportCrash(LPEXCEPTION_POINTERS): the engine calls it from the __except filter of the main thread and of every
// thread it starts. Threads that crash in engine code never reach the unhandled exception filter, so this is
// where the mod gets to write its own dump.
inline constexpr core::sig::Signature report_crash = core::sig::make(
	"ue.report_crash", "40 53 48 83 EC 30 80 3D ?? ?? ?? ?? 00 48 8B D9 0F 84 ?? ?? ?? ??", core::sig::Need::optional);

// Writes our dump before the engine handles the crash its own way.
[[nodiscard]] std::expected<void, std::string> install_hook(
	const core::sig::Report& report, const core::pe::Image& image);

// The engine raises its own reports as exceptions whose one parameter points to { const TCHAR* message; void* program
// counter }: 0x4000 for a failed check or a fatal error, 0x8000 for a GPU crash, 0xC000 for a fatal error after running
// out of memory. The log line naming such a report, where it came from and its message, read without trusting the
// memory; nothing for any other exception.
[[nodiscard]] std::optional<std::string> describe_report(const _EXCEPTION_RECORD& record);

} // namespace e33::ue::crash
