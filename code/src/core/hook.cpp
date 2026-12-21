#include <e33/core/hook.hpp>

#include <e33/core/log.hpp>

#include <safetyhook.hpp>

#include <memory>
#include <mutex>
#include <vector>

namespace e33::core::hook
{

namespace
{

// Never destroyed: a hook removed by a destructor at process exit would run while game threads are still inside it
struct Registry
{
	std::mutex mutex;
	std::vector<std::unique_ptr<safetyhook::InlineHook>> hooks;
};

Registry& registry() noexcept
{
	static Registry* const instance = new Registry;
	return *instance;
}

std::string describe(const safetyhook::InlineHook::Error& error)
{
	switch (error.type)
	{
		case safetyhook::InlineHook::Error::BAD_ALLOCATION:
			return "cannot allocate memory near the target";
		case safetyhook::InlineHook::Error::FAILED_TO_DECODE_INSTRUCTION:
			return std::format("cannot decode the instruction at {}", static_cast<const void*>(error.ip));
		case safetyhook::InlineHook::Error::SHORT_JUMP_IN_TRAMPOLINE:
			return std::format("short jump in the prologue at {}", static_cast<const void*>(error.ip));
		case safetyhook::InlineHook::Error::IP_RELATIVE_INSTRUCTION_OUT_OF_RANGE:
			return std::format(
				"rip-relative instruction at {} cannot be relocated", static_cast<const void*>(error.ip));
		case safetyhook::InlineHook::Error::UNSUPPORTED_INSTRUCTION_IN_TRAMPOLINE:
			return std::format("unsupported instruction in the prologue at {}", static_cast<const void*>(error.ip));
		case safetyhook::InlineHook::Error::FAILED_TO_UNPROTECT:
			return std::format("cannot make {} writable", static_cast<const void*>(error.ip));
		case safetyhook::InlineHook::Error::NOT_ENOUGH_SPACE:
			return "the function is too short to hold a jump";
	}
	return "unknown error";
}

} // namespace

std::expected<Hook, std::string> install(std::string_view name, void* target, void* detour)
{
	auto created = safetyhook::InlineHook::create(target, detour);
	if (!created)
	{
		return std::unexpected(std::format("hook {}: {}", name, describe(created.error())));
	}

	auto inline_hook = std::make_unique<safetyhook::InlineHook>(std::move(*created));
	Hook result;
	result.m_original = inline_hook->original<void*>();

	Registry& r = registry();
	std::scoped_lock lock(r.mutex);
	r.hooks.push_back(std::move(inline_hook));
	log::info("hook {}: installed at {}", name, target);
	return result;
}

void remove_all() noexcept
{
	Registry& r = registry();
	std::scoped_lock lock(r.mutex);
	while (!r.hooks.empty())
	{
		r.hooks.pop_back();
	}
}

} // namespace e33::core::hook
