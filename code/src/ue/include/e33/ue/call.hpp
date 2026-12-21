#pragma once

#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>
#include <e33/ue/runtime.hpp>

#include <array>
#include <cstddef>
#include <cstring>
#include <expected>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace e33::ue
{

namespace call
{
// Points the caller at UObject::ProcessEvent (the ue.process_event signature). Called once at startup.
void init(void* process_event) noexcept;

// Invokes `function` on `object` with a parameter buffer; defined in call.cpp.
[[nodiscard]] std::expected<void, std::string> invoke(UObject* object, UObject* function, void* params);
} // namespace call

// A typed call to a UFunction. Resolved once; a mismatch (parameter count, type, an out parameter, or the return
// value) is reported at resolve(), not at the call. Only by-value in-parameters and a return value are
// supported; a function with out-parameters is rejected.
template<typename Signature> class Function;

template<typename Return, typename... Args> class Function<Return(Args...)>
{
public:
	[[nodiscard]] static std::expected<Function, std::string> resolve(
		std::wstring_view class_path, std::wstring_view name)
	{
		UClass* klass = reflection::find_class(class_path);
		if (klass == nullptr)
		{
			return std::unexpected("class not found: " + std::string(class_path.begin(), class_path.end()));
		}
		UObject* function = reflection::find_function(klass, name);
		if (function == nullptr)
		{
			return std::unexpected("function not found: " + std::string(name.begin(), name.end()));
		}

		const std::vector<reflection::Parameter> parameters = reflection::function_parameters(function);
		Function result;
		result.m_function = Weak::from(function);
		result.m_parms_size = reflection::parms_size(function);

		const std::array<TypeSpec, sizeof...(Args)> expected{ type_spec<Args>()... };
		std::size_t in_index = 0;
		bool has_return = false;
		for (const reflection::Parameter& parameter : parameters)
		{
			if (parameter.is_return)
			{
				has_return = true;
				if constexpr (std::is_void_v<Return>)
				{
					return std::unexpected(
						"function returns a value but Return is void: " + std::string(name.begin(), name.end()));
				}
				else if (!reflection::type_matches(parameter.property, type_spec<Return>()))
				{
					return std::unexpected("return type mismatch: " + std::string(name.begin(), name.end()));
				}
				else
				{
					result.m_return_offset = parameter.property.offset;
				}
			}
			else if (parameter.is_out)
			{
				return std::unexpected(
					"function has an out parameter, not supported yet: " + std::string(name.begin(), name.end()));
			}
			else
			{
				if (in_index >= sizeof...(Args) || !reflection::type_matches(parameter.property, expected[in_index]))
				{
					return std::unexpected("parameter type mismatch: " + std::string(name.begin(), name.end()));
				}
				result.m_in_offsets[in_index] = parameter.property.offset;
				++in_index;
			}
		}

		if (in_index != sizeof...(Args))
		{
			return std::unexpected("parameter count mismatch: " + std::string(name.begin(), name.end()));
		}
		if constexpr (!std::is_void_v<Return>)
		{
			if (!has_return)
			{
				return std::unexpected(
					"function has no return value but Return is not void: " + std::string(name.begin(), name.end()));
			}
		}
		return result;
	}

	[[nodiscard]] std::expected<Return, std::string> operator()(UObject* object, Args... args) const
	{
		if (!runtime::is_game_thread())
		{
			return std::unexpected("UFunction call off the game thread");
		}
		UObject* function = m_function.get();
		if (function == nullptr)
		{
			return std::unexpected("the function was collected");
		}
		if (object == nullptr || objects::is_garbage(object))
		{
			return std::unexpected("the object is not alive");
		}

		std::vector<std::byte> params(m_parms_size, std::byte{ 0 });
		std::size_t index = 0;
		((std::memcpy(params.data() + m_in_offsets[index++], &args, sizeof(args))), ...);

		if (const auto invoked = call::invoke(object, function, params.data()); !invoked)
		{
			return std::unexpected(invoked.error());
		}

		if constexpr (std::is_void_v<Return>)
		{
			return {};
		}
		else
		{
			Return value;
			std::memcpy(&value, params.data() + m_return_offset, sizeof(Return));
			return value;
		}
	}

private:
	Weak m_function;
	std::uint16_t m_parms_size = 0;
	std::uint32_t m_return_offset = 0;
	std::array<std::uint32_t, sizeof...(Args)> m_in_offsets{};
};

} // namespace e33::ue
