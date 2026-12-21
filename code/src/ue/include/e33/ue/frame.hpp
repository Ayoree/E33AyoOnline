#pragma once

#include <e33/ue/memory.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>
#include <e33/ue/values.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace e33::ue
{

// One FFormatArgumentData of KismetTextLibrary::Format's InArgs.
struct FormatArgument
{
	std::wstring name;
	std::uint8_t type = 0; // EFormatArgumentType: 4 a text, 5 a gender
	Text text; // ArgumentValue, which the engine copies whatever the type: never empty
	std::uint8_t gender = 0; // ETextGender, for a gender argument
};

// A call of a UFunction built by parameter name: in, out and in-out parameters and the return value
// ("ReturnValue"). Values are bool, integers, floats, FName, UObject* (object and class parameters), FString, and
// structs as raw bytes checked by size and struct name; strings inside a struct are the caller's to manage. Any
// other parameter goes as raw bytes checked by size (enums, soft references). Array outputs of plain values, names,
// objects or strings are read as copies; a function with a map, set or other array output is refused: the frame could
// not free it. A const reference is an input, though the engine flags it as an out parameter. The frame frees every
// FString and array parameter it holds (an array's FTexts and an array of structs' FStrings and FTexts too) and
// releases every FText, the ones the callee wrote included, and what it decoded or built. A frame can be invoked again.
// Game thread only, like Function<>.
class Frame
{
public:
	[[nodiscard]] static std::expected<Frame, std::string> resolve(UObject* function);
	[[nodiscard]] static std::expected<Frame, std::string> resolve(const UClass* klass, std::wstring_view name);

	Frame(Frame&& other) noexcept;
	Frame& operator=(Frame&& other) noexcept;
	~Frame();
	Frame(const Frame&) = delete;
	Frame& operator=(const Frame&) = delete;

	// A wrong name or type is kept and fails invoke() with it.
	template<typename T> Frame& set(std::wstring_view name, const T& value)
	{
		const Slot slot = typed(name, type_spec<T>());
		if (slot.field != nullptr)
		{
			if constexpr (std::is_same_v<std::remove_cv_t<T>, bool>)
			{
				const auto mask = static_cast<std::byte>(slot.bool_mask);
				*slot.field = value ? (*slot.field | mask) : (*slot.field & ~mask);
			}
			else
			{
				std::memcpy(slot.field, &value, sizeof(T));
			}
		}
		return *this;
	}
	Frame& set_string(std::wstring_view name, std::wstring_view text);
	// A text parameter takes a reference of the frame's own to `text`'s data; an empty one leaves the parameter empty.
	Frame& set_text(std::wstring_view name, const Text& text);
	Frame& set_struct(std::wstring_view name, std::wstring_view struct_name, std::span<const std::byte> bytes);
	// A parameter of any type by its size alone; not for strings, arrays or anything else that owns memory.
	Frame& set_raw(std::wstring_view name, std::span<const std::byte> bytes);
	// An array parameter of objects, its elements on the engine heap; the frame frees them.
	Frame& set_objects(std::wstring_view name, std::span<UObject* const> objects);
	// The same for an array of plain values: integers, enums.
	template<typename T> Frame& set_values(std::wstring_view name, std::span<const T> values)
	{
		static_assert(std::is_integral_v<T> || std::is_enum_v<T>);
		return set_array(name, type_spec<T>(), std::as_bytes(values));
	}
	// The same for an array of names.
	Frame& set_names(std::wstring_view name, std::span<const FName> names);
	// An array parameter of FFormatArgumentData, each built from the struct's reflected members, the others zero.
	Frame& set_format_arguments(std::wstring_view name, std::span<const FormatArgument> arguments);
	// An array parameter of texts, each element a reference of the frame's own; an empty text is refused.
	Frame& set_texts(std::wstring_view name, std::span<const Text> texts);
	// A map parameter whose pairs own no memory, a key ue::maps finds by its bytes to a value that is no struct, each
	// pair added through the engine's map code; the frame frees it. `keys` and `values` hold one key and one value per
	// pair, laid out as the map's key and value properties.
	Frame& set_map(std::wstring_view name, const TypeSpec& key, const TypeSpec& value, std::span<const std::byte> keys,
		std::span<const std::byte> values);
	// A parameter built from another machine's ue::values bytes, with the same properties left out; the frame frees
	// what was built. Not a string or an array parameter, which the frame frees its own way.
	Frame& set_decoded(std::wstring_view name, std::span<const std::byte> bytes, const values::NameOf& name_of,
		const values::LoadAsset& load = {}, values::Skipped skipped = {});
	// A struct parameter's field by its reflected name, checked by size; not a bool (a bit field's byte is not the
	// field's own) and nothing that owns memory.
	Frame& set_field(std::wstring_view name, std::wstring_view field, std::span<const std::byte> bytes);
	// Zeroes a parameter that owns no memory: a struct to be set field by field.
	Frame& clear(std::wstring_view name);

	[[nodiscard]] std::expected<void, std::string> invoke(UObject* object);
	// A static function: called on the default object of the class that declares it.
	[[nodiscard]] std::expected<void, std::string> invoke_static();

	template<typename T> [[nodiscard]] std::expected<T, std::string> get(std::wstring_view name) const
	{
		const Slot slot = typed(name, type_spec<T>());
		if (slot.field == nullptr)
		{
			return std::unexpected(m_error);
		}
		if constexpr (std::is_same_v<std::remove_cv_t<T>, bool>)
		{
			return (*slot.field & static_cast<std::byte>(slot.bool_mask)) != std::byte{ 0 };
		}
		else
		{
			T value;
			std::memcpy(&value, slot.field, sizeof(T));
			return value;
		}
	}
	[[nodiscard]] std::expected<std::wstring, std::string> get_string(std::wstring_view name) const;
	// A text parameter (a text output, the return value) as a reference of the caller's own; empty if the callee wrote
	// none.
	[[nodiscard]] std::expected<Text, std::string> get_text(std::wstring_view name) const;
	[[nodiscard]] std::expected<std::span<const std::byte>, std::string> get_struct(
		std::wstring_view name, std::wstring_view struct_name) const;
	[[nodiscard]] std::expected<std::span<const std::byte>, std::string> get_raw(std::wstring_view name) const;
	// An array of names, or of strings, copied out.
	[[nodiscard]] std::expected<std::vector<FName>, std::string> get_names(std::wstring_view name) const;
	[[nodiscard]] std::expected<std::vector<std::wstring>, std::string> get_strings(std::wstring_view name) const;

private:
	struct Slot
	{
		std::byte* field = nullptr;
		std::uint8_t bool_mask = 0;
	};
	// An array parameter, its elements' FStrings freed and FTexts released one by one before the array itself
	struct OwnedArray
	{
		std::uint32_t offset = 0;
		std::uint32_t element_size = 0;
		std::vector<std::uint32_t> strings; // their offsets in an element
		std::vector<std::uint32_t> texts;
	};
	// A parameter set_decoded or set_map built, freed through ue::values by its property
	struct Built
	{
		std::uint32_t offset = 0;
		reflection::Property property;
	};

	Frame() = default;

	// The parameter's bytes if it exists and has the type; otherwise null, and the error is kept.
	[[nodiscard]] Slot typed(std::wstring_view name, const TypeSpec& spec) const;
	[[nodiscard]] Slot parameter(std::wstring_view name, reflection::Property& property) const;
	Frame& set_array(std::wstring_view name, const TypeSpec& element, std::span<const std::byte> bytes);
	// What the array parameter at `offset` holds, freed and the parameter emptied.
	void free_array(std::uint32_t offset) noexcept;
	static void free_array(const OwnedArray& owned, ArrayHeader& header) noexcept;
	// Frees what was built in the parameter at `field` before and zeroes it, to be built again.
	void rebuild(const reflection::Property& property, std::byte* field);
	// An array output's header and its element property, if it is one.
	[[nodiscard]] std::expected<const ArrayHeader*, std::string> array(
		std::wstring_view name, std::wstring_view element_class) const;
	void free_strings() noexcept;

	Weak m_function;
	std::string m_name;
	std::unique_ptr<std::byte[]> m_buffer;
	std::uint16_t m_size = 0;
	std::vector<std::uint32_t> m_string_offsets;
	std::vector<std::uint32_t> m_text_offsets;
	std::vector<OwnedArray> m_arrays;
	std::vector<Built> m_built;
	mutable std::string m_error;
};

} // namespace e33::ue
