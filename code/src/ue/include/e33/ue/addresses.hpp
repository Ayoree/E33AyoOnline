#pragma once

#include <e33/core/pe.hpp>
#include <e33/core/sig.hpp>

#include <expected>
#include <string>

// Signatures and resolved addresses of the engine globals and functions the UE layer needs. All are required:
// without them the layer cannot work, so the startup fails.
namespace e33::ue
{

namespace signatures_1b
{

using core::sig::make;
using core::sig::Need;
using core::sig::rip;

// `lea reg, GUObjectArray` followed by a store: the signature resolves the rip-relative operand to the global.
inline constexpr core::sig::Signature object_array
	= make("ue.object_array", "48 8D 05 ?? ?? ?? ?? 48 89 01 45 8B D1", Need::required, rip(3, 7));

// `lea rcx, FNamePool` near its lazy initialization.
inline constexpr core::sig::Signature name_pool = make(
	"ue.name_pool", "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? C6 05 ?? ?? ?? ?? 01 0F 10 07", Need::required, rip(3, 7));

// UObject::ProcessEvent(UFunction*, void* params): the mod only calls it.
inline constexpr core::sig::Signature process_event = make(
	"ue.process_event", "40 55 56 57 41 54 41 55 41 56 41 57 48 81 EC 10 01 00 00 48 8D 6C 24 30", Need::required);

// ProcessLocalScriptFunction: every Blueprint function runs through it; the Blueprint hook sits here.
inline constexpr core::sig::Signature process_local_script_function = make("ue.process_local_script_function",
	"48 89 5C 24 08 55 56 57 48 83 EC 70 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 60 48 8B 4A 20", Need::required);

// `lea rbp, GNatives` inside ProcessLocalScriptFunction: the opcode handler table used to walk VM parameters.
inline constexpr core::sig::Signature gnatives
	= make("ue.gnatives", "48 8D 2D ?? ?? ?? ?? 48 8B 72 10", Need::required, rip(3, 7));

// FEngineLoop::Tick: once per frame on the game thread, including menus and loading screens.
inline constexpr core::sig::Signature engine_loop_tick = make("ue.engine_loop_tick",
	"4C 8B DC 55 57 41 54 49 8D AB 08 FC FF FF 48 81 EC E0 04 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 85 B8 03 00 00",
	Need::required);

} // namespace signatures_1b

// Raw pointers into the running image, resolved once from a scan report.
struct Addresses
{
	void* object_array = nullptr;
	void* name_pool = nullptr;
	void* process_event = nullptr;
	void* gnatives = nullptr;
	void* process_local_script_function = nullptr;
	void* engine_loop_tick = nullptr;
	void* fmemory_malloc = nullptr;
	void* fmemory_free = nullptr;

	[[nodiscard]] static std::expected<Addresses, std::string> resolve(
		const core::sig::Report& report, const core::pe::Image& image);
};

} // namespace e33::ue
