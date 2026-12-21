#include <e33/ue/call.hpp>

#include <atomic>

namespace e33::ue::call
{

namespace
{

// UObject::ProcessEvent(UFunction* function, void* params); __fastcall passes `this` in rcx.
using ProcessEventFn = void(__fastcall*)(void* object, void* function, void* params);
std::atomic<ProcessEventFn> g_process_event = nullptr;

} // namespace

void init(void* process_event) noexcept
{
	g_process_event.store(reinterpret_cast<ProcessEventFn>(process_event), std::memory_order_release);
}

std::expected<void, std::string> invoke(UObject* object, UObject* function, void* params)
{
	ProcessEventFn process_event = g_process_event.load(std::memory_order_acquire);
	if (process_event == nullptr)
	{
		return std::unexpected("ProcessEvent is not available");
	}
	process_event(object, function, params);
	return {};
}

} // namespace e33::ue::call
