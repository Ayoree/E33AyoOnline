#pragma once

#include <expected>
#include <string>
#include <string_view>

namespace e33::core::hook
{

// Result of a successful install: the way to call the function that was replaced.
class Hook
{
public:
	// Call through this pointer from the detour. The hook library's own call() holds a mutex for the whole
	// duration of the original function, which would serialize every thread entering a hot function.
	template<typename Fn> [[nodiscard]] Fn original() const noexcept
	{
		return reinterpret_cast<Fn>(m_original);
	}

private:
	friend std::expected<Hook, std::string> install(std::string_view name, void* target, void* detour);

	void* m_original = nullptr;
};

// Installs an inline hook on `target`. The hook lives until remove_all() or the end of the process.
[[nodiscard]] std::expected<Hook, std::string> install(std::string_view name, void* target, void* detour);

// Removes all hooks in reverse order of installation. For the failure path of initialization only: once the game
// runs, threads may be inside a detour or the original function.
void remove_all() noexcept;

} // namespace e33::core::hook
