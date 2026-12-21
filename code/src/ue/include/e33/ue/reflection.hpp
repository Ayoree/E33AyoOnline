#pragma once

#include <e33/ue/fname.hpp>
#include <e33/ue/objects.hpp>

#include <concepts>
#include <cstdint>
#include <cstring>
#include <expected>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace e33::ue
{

// Traits the consumer specializes to use a struct or enum with Property<T> / Function<>. Example:
//   template<> struct struct_name<FVector> { static constexpr std::wstring_view value = L"Vector"; };
template<typename T> struct struct_name;
template<typename T> struct enum_name;

template<typename T>
concept HasStructName = requires {
	{ struct_name<T>::value } -> std::convertible_to<std::wstring_view>;
};
template<typename T>
concept HasEnumName = std::is_enum_v<T> && requires {
	{ enum_name<T>::value } -> std::convertible_to<std::wstring_view>;
};

// What a C++ type requires of a property, resolved at compile time and checked against reflection at run time.
enum class TypeKind : std::uint8_t
{
	boolean,
	integer,
	floating,
	name,
	object,
	enumeration,
	structure,
};

struct TypeSpec
{
	TypeKind kind;
	std::int32_t size;
	bool is_signed;
	std::wstring_view struct_name;
};

template<typename T> consteval TypeSpec type_spec()
{
	using U = std::remove_cv_t<T>;
	if constexpr (std::is_same_v<U, bool>)
	{
		return { TypeKind::boolean, 1, false, {} };
	}
	else if constexpr (HasEnumName<U>)
	{
		return { TypeKind::enumeration, sizeof(U), false, enum_name<U>::value };
	}
	else if constexpr (std::is_integral_v<U>)
	{
		return { TypeKind::integer, sizeof(U), std::is_signed_v<U>, {} };
	}
	else if constexpr (std::is_floating_point_v<U>)
	{
		return { TypeKind::floating, sizeof(U), true, {} };
	}
	else if constexpr (std::is_same_v<U, FName>)
	{
		return { TypeKind::name, 8, false, {} };
	}
	else if constexpr (std::is_same_v<U, UObject*>)
	{
		return { TypeKind::object, 8, false, {} };
	}
	else if constexpr (HasStructName<U>)
	{
		return { TypeKind::structure, static_cast<std::int32_t>(sizeof(U)), false, struct_name<U>::value };
	}
	else
	{
		static_assert(sizeof(T) == 0, "type is not supported by the UE reflection layer");
	}
}

namespace reflection
{

// A located property: where it sits in its container and enough to check its type.
struct Property
{
	void* field = nullptr; // FProperty*
	std::uint32_t offset = 0; // byte offset in the container
	std::uint8_t bool_mask = 0; // for a BoolProperty, the bit it occupies
	std::int32_t element_size = 0;
	std::uint64_t flags = 0; // EPropertyFlags
	std::wstring class_name; // "IntProperty", "StructProperty", ...
	std::wstring name;

	[[nodiscard]] explicit operator bool() const noexcept
	{
		return field != nullptr;
	}
};

// One parameter of a UFunction, in declaration order.
struct Parameter
{
	Property property;
	bool is_return = false; // the return value
	bool is_out = false; // an out parameter (passed back to the caller)
	bool is_const = false; // a const reference is an out parameter too, which the callee never writes
};

// Walks the property list of `structure` and its super chain. Names compare without case (names::equal), here and
// in the lookups below.
[[nodiscard]] Property find_property(const UStruct* structure, std::wstring_view name);
// The first property whose name starts with `prefix`: a Blueprint struct's member names end in a GUID
// ("CharacterHardcodedName_2_2A63D4C5433428900D69748563F50580").
[[nodiscard]] Property find_property_prefix(const UStruct* structure, std::wstring_view prefix);
// The element property of an ArrayProperty; empty for anything else.
[[nodiscard]] Property array_inner(const Property& array);
// The key and value properties of a MapProperty; empty for anything else.
[[nodiscard]] Property map_key(const Property& map);
[[nodiscard]] Property map_value(const Property& map);
// The struct of a StructProperty; nullptr for anything else.
[[nodiscard]] const UStruct* struct_of(const Property& property);
// Walks the functions of `klass` and its super chain. Returns the UFunction, or nullptr.
[[nodiscard]] UObject* find_function(const UClass* klass, std::wstring_view name);
// The properties of `structure` and its super chain of one property class ("MulticastInlineDelegateProperty").
[[nodiscard]] std::vector<Property> properties_of_class(const UStruct* structure, std::wstring_view property_class);
// Every property of `structure` and its super chain, the struct's own first, each list in its declared order.
[[nodiscard]] std::vector<Property> properties(const UStruct* structure);
// The number of elements of a fixed-size array member (`int32 Slots[4]`); 1 for any other property.
[[nodiscard]] std::int32_t array_dim(const Property& property) noexcept;
// The objects bound to a MulticastInlineDelegateProperty of `object`, the ones still alive.
[[nodiscard]] std::vector<UObject*> bound_objects(const UObject* object, const Property& delegate);
// Adds `target`'s `function` (a UFunction of its class taking the delegate's parameters) to a
// MulticastInlineDelegateProperty of `object`, as the engine's AddUnique does: once, at the end of the invocation
// list, which moves to an allocation of its own on the engine heap. Game thread only.
[[nodiscard]] std::expected<void, std::string> bind(
	UObject* object, const Property& delegate, UObject* target, const UObject* function);

[[nodiscard]] UClass* find_class(std::wstring_view path);

// Parameters of a UFunction in declaration order (both in and out, and the return value).
[[nodiscard]] std::vector<Parameter> function_parameters(const UObject* function);
[[nodiscard]] std::uint16_t parms_size(const UObject* function) noexcept;
[[nodiscard]] std::uint32_t function_flags(const UObject* function) noexcept;

// True if the property matches the type the caller expects (class, size, and for a struct the inner struct name).
[[nodiscard]] bool type_matches(const Property& property, const TypeSpec& spec);

// A property's value at `address` as text for a log line: numbers, bools, names, strings, objects by name, vectors and
// rotators; the struct's or the type's name for the rest, an array's count.
[[nodiscard]] std::string value_text(const Property& property, const void* address);

} // namespace reflection

// Typed access to one property of one class. Resolved once; a type mismatch is reported then, not at get()/set().
template<typename T> class Property
{
public:
	[[nodiscard]] static std::expected<Property, std::string> resolve(
		std::wstring_view class_path, std::wstring_view name)
	{
		UClass* klass = reflection::find_class(class_path);
		if (klass == nullptr)
		{
			return std::unexpected("class not found: " + std::string(class_path.begin(), class_path.end()));
		}
		const reflection::Property found = reflection::find_property(reinterpret_cast<const UStruct*>(klass), name);
		if (!found)
		{
			return std::unexpected("property not found: " + std::string(name.begin(), name.end()));
		}
		if (!reflection::type_matches(found, type_spec<T>()))
		{
			return std::unexpected("property type mismatch for " + std::string(name.begin(), name.end()));
		}
		return Property(found);
	}

	[[nodiscard]] T get(const UObject* object) const
	{
		if constexpr (std::is_same_v<std::remove_cv_t<T>, bool>)
		{
			const auto byte = *reinterpret_cast<const std::uint8_t*>(address(object));
			return (byte & m_property.bool_mask) != 0;
		}
		else
		{
			T value;
			std::memcpy(&value, address(object), sizeof(T));
			return value;
		}
	}

	void set(UObject* object, const T& value) const
	{
		if constexpr (std::is_same_v<std::remove_cv_t<T>, bool>)
		{
			auto* byte = reinterpret_cast<std::uint8_t*>(address(object));
			*byte = static_cast<std::uint8_t>(value ? (*byte | m_property.bool_mask) : (*byte & ~m_property.bool_mask));
		}
		else
		{
			std::memcpy(address(object), &value, sizeof(T));
		}
	}

	[[nodiscard]] std::uint32_t offset() const noexcept
	{
		return m_property.offset;
	}

private:
	explicit Property(reflection::Property property) : m_property(std::move(property))
	{}

	[[nodiscard]] void* address(const UObject* object) const noexcept
	{
		return const_cast<std::byte*>(reinterpret_cast<const std::byte*>(object)) + m_property.offset;
	}

	reflection::Property m_property;
};

} // namespace e33::ue
