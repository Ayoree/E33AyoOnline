#pragma once

#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

namespace e33::net
{

template<typename Signature> class FunctionRef;

// A non-owning reference to a callable, as C++26 std::function_ref; the STL in use does not ship it yet.
// The callable must outlive the call it is passed to.
template<typename R, typename... Args> class FunctionRef<R(Args...)>
{
public:
	template<typename F>
		requires(!std::is_same_v<std::remove_cvref_t<F>, FunctionRef> && std::is_invocable_r_v<R, F&, Args...>)
	FunctionRef(F&& callable) noexcept
		: m_object(const_cast<void*>(static_cast<const void*>(std::addressof(callable)))),
		  m_call(
			  [](void* object, Args... args) -> R
			  {
				  return std::invoke(*static_cast<std::remove_reference_t<F>*>(object), std::forward<Args>(args)...);
			  })
	{}

	R operator()(Args... args) const
	{
		return m_call(m_object, std::forward<Args>(args)...);
	}

private:
	void* m_object;
	R (*m_call)(void*, Args...);
};

} // namespace e33::net
