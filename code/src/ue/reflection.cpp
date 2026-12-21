#include <e33/ue/reflection.hpp>

#include <e33/ue/journal.hpp>
#include <e33/ue/layout.hpp>
#include <e33/ue/memory.hpp>

#include <e33/core/text.hpp>

#include "mem.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <format>

namespace e33::ue::reflection
{

namespace
{

FName field_name(const void* field) noexcept
{
	return { mem::read<std::int32_t>(field, layout::ffield::name_private + layout::fname::comparison_index),
		mem::read<std::int32_t>(field, layout::ffield::name_private + layout::fname::number) };
}

std::wstring field_class_name(const void* field)
{
	void* field_class = mem::ptr(field, layout::ffield::class_private);
	if (field_class == nullptr)
	{
		return {};
	}
	const FName name{ mem::read<std::int32_t>(
						  field_class, layout::ffield_class::name + layout::fname::comparison_index),
		mem::read<std::int32_t>(field_class, layout::ffield_class::name + layout::fname::number) };
	return names::to_string(name);
}

Property read_property(void* field)
{
	Property property;
	property.field = field;
	property.offset = mem::read<std::int32_t>(field, layout::fproperty::offset_internal);
	property.element_size = mem::read<std::int32_t>(field, layout::fproperty::element_size);
	property.flags = mem::read<std::uint64_t>(field, layout::fproperty::property_flags);
	property.class_name = field_class_name(field);
	property.name = names::to_string(field_name(field));
	if (property.class_name == L"BoolProperty")
	{
		property.bool_mask = mem::read<std::uint8_t>(field, layout::fbool_property::field_mask);
	}
	return property;
}

// True if `object` is of class `class_name` or a subclass of it.
bool is_a(const UObject* object, std::wstring_view class_name)
{
	const UStruct* klass = reinterpret_cast<const UStruct*>(objects::class_of(object));
	while (klass != nullptr)
	{
		if (names::to_string(objects::name_of(reinterpret_cast<const UObject*>(klass))) == class_name)
		{
			return true;
		}
		klass = objects::super_struct(klass);
	}
	return false;
}

} // namespace

Property find_property(const UStruct* structure, std::wstring_view name)
{
	for (const UStruct* current = structure; current != nullptr; current = objects::super_struct(current))
	{
		void* field = mem::ptr(current, layout::ustruct::child_properties);
		while (field != nullptr)
		{
			if (names::equal(field_name(field), name))
			{
				journal::record_member(journal::Kind::property, current, name);
				return read_property(field);
			}
			field = mem::ptr(field, layout::ffield::next);
		}
	}
	return {};
}

Property find_property_prefix(const UStruct* structure, std::wstring_view prefix)
{
	for (const UStruct* current = structure; current != nullptr; current = objects::super_struct(current))
	{
		void* field = mem::ptr(current, layout::ustruct::child_properties);
		while (field != nullptr)
		{
			if (names::starts_with(names::to_string(field_name(field)), prefix))
			{
				journal::record_member(journal::Kind::prefix, current, prefix);
				return read_property(field);
			}
			field = mem::ptr(field, layout::ffield::next);
		}
	}
	return {};
}

Property array_inner(const Property& array)
{
	if (array.class_name != L"ArrayProperty")
	{
		return {};
	}
	void* inner = mem::ptr(array.field, layout::farray_property::inner);
	return inner != nullptr ? read_property(inner) : Property{};
}

Property map_key(const Property& map)
{
	if (map.class_name != L"MapProperty")
	{
		return {};
	}
	void* key = mem::ptr(map.field, layout::fmap_property::key);
	return key != nullptr ? read_property(key) : Property{};
}

Property map_value(const Property& map)
{
	if (map.class_name != L"MapProperty")
	{
		return {};
	}
	void* value = mem::ptr(map.field, layout::fmap_property::value);
	return value != nullptr ? read_property(value) : Property{};
}

const UStruct* struct_of(const Property& property)
{
	if (property.class_name != L"StructProperty")
	{
		return nullptr;
	}
	return static_cast<const UStruct*>(mem::ptr(property.field, layout::fstruct_property::inner_struct));
}

std::vector<Property> properties_of_class(const UStruct* structure, std::wstring_view property_class)
{
	std::vector<Property> out;
	for (const UStruct* current = structure; current != nullptr; current = objects::super_struct(current))
	{
		for (void* field = mem::ptr(current, layout::ustruct::child_properties); field != nullptr;
			field = mem::ptr(field, layout::ffield::next))
		{
			if (field_class_name(field) == property_class)
			{
				out.push_back(read_property(field));
			}
		}
	}
	return out;
}

std::vector<Property> properties(const UStruct* structure)
{
	std::vector<Property> out;
	for (const UStruct* current = structure; current != nullptr; current = objects::super_struct(current))
	{
		for (void* field = mem::ptr(current, layout::ustruct::child_properties); field != nullptr;
			field = mem::ptr(field, layout::ffield::next))
		{
			out.push_back(read_property(field));
		}
	}
	return out;
}

std::int32_t array_dim(const Property& property) noexcept
{
	return property ? mem::read<std::int32_t>(property.field, layout::fproperty::array_dim) : 1;
}

std::vector<UObject*> bound_objects(const UObject* object, const Property& delegate)
{
	std::vector<UObject*> out;
	if (object == nullptr || delegate.class_name != L"MulticastInlineDelegateProperty")
	{
		return out;
	}
	const auto* list = reinterpret_cast<const std::byte*>(object) + delegate.offset;
	const auto* data = static_cast<const std::byte*>(mem::ptr(list, 0));
	const auto count = mem::read<std::int32_t>(list, 8);
	for (std::int32_t i = 0; data != nullptr && i < count; ++i)
	{
		const std::byte* entry = data + static_cast<std::size_t>(i) * layout::fscript_delegate::size;
		const auto index = mem::read<std::uint32_t>(entry, layout::fscript_delegate::object);
		const auto serial = mem::read<std::uint32_t>(entry, layout::fscript_delegate::object + 4);
		if (UObject* bound = Weak::unpack((static_cast<std::uint64_t>(index) << 32) | serial).get())
		{
			out.push_back(bound);
		}
	}
	return out;
}

std::expected<void, std::string> bind(
	UObject* object, const Property& delegate, UObject* target, const UObject* function)
{
	if (object == nullptr || delegate.class_name != L"MulticastInlineDelegateProperty")
	{
		return std::unexpected("not a multicast delegate: " + core::text::to_utf8(delegate.name));
	}
	if (function == nullptr || !is_a(function, L"Function"))
	{
		return std::unexpected("no function to bind to " + core::text::to_utf8(delegate.name));
	}
	const Weak bound = Weak::from(target);
	if (!bound.valid())
	{
		return std::unexpected("no object to bind to " + core::text::to_utf8(delegate.name));
	}
	const std::uint64_t weak = bound.pack();
	std::array<std::byte, layout::fscript_delegate::size> entry{};
	const auto index = static_cast<std::uint32_t>(weak >> 32);
	const auto serial = static_cast<std::uint32_t>(weak);
	const FName name = objects::name_of(function);
	std::memcpy(entry.data() + layout::fscript_delegate::object, &index, sizeof(index));
	std::memcpy(entry.data() + layout::fscript_delegate::object + 4, &serial, sizeof(serial));
	std::memcpy(entry.data() + layout::fscript_delegate::function_name, &name, sizeof(name));

	auto& list = *reinterpret_cast<ArrayHeader*>(reinterpret_cast<std::byte*>(object) + delegate.offset);
	const auto count = static_cast<std::size_t>(std::max(list.num, 0));
	const auto* data = static_cast<const std::byte*>(list.data);
	for (std::size_t i = 0; data != nullptr && i < count; ++i)
	{
		if (std::memcmp(data + i * entry.size(), entry.data(), entry.size()) == 0)
		{
			return {};
		}
	}
	// The new list is made before the old is freed, so a failed allocation leaves the game's bindings as they were
	auto* grown = static_cast<std::byte*>(memory::alloc((count + 1) * entry.size()));
	if (grown == nullptr)
	{
		return std::unexpected("no engine memory for " + core::text::to_utf8(delegate.name));
	}
	if (count > 0)
	{
		std::memcpy(grown, data, count * entry.size());
	}
	std::memcpy(grown + count * entry.size(), entry.data(), entry.size());
	memory::free(list.data);
	list = { grown, static_cast<std::int32_t>(count + 1), static_cast<std::int32_t>(count + 1) };
	return {};
}

UObject* find_function(const UClass* klass, std::wstring_view name)
{
	for (const UStruct* current = reinterpret_cast<const UStruct*>(klass); current != nullptr;
		current = objects::super_struct(current))
	{
		void* child = mem::ptr(current, layout::ustruct::children);
		while (child != nullptr)
		{
			UObject* field = static_cast<UObject*>(child);
			if (names::equal(objects::name_of(field), name) && is_a(field, L"Function"))
			{
				journal::record_member(journal::Kind::function, current, name);
				return field;
			}
			child = mem::ptr(child, layout::ufield::next);
		}
	}
	return nullptr;
}

UClass* find_class(std::wstring_view path)
{
	return reinterpret_cast<UClass*>(objects::find_object(path));
}

std::vector<Parameter> function_parameters(const UObject* function)
{
	std::vector<Parameter> parameters;
	void* field = mem::ptr(function, layout::ustruct::child_properties);
	while (field != nullptr)
	{
		const std::uint64_t flags = mem::read<std::uint64_t>(field, layout::fproperty::property_flags);
		if ((flags & layout::cpf_parm) != 0)
		{
			Parameter parameter;
			parameter.property = read_property(field);
			parameter.is_return = (flags & layout::cpf_return_parm) != 0;
			parameter.is_out = !parameter.is_return && (flags & layout::cpf_out_parm) != 0;
			parameter.is_const = (flags & layout::cpf_const_parm) != 0;
			parameters.push_back(std::move(parameter));
		}
		field = mem::ptr(field, layout::ffield::next);
	}
	return parameters;
}

std::uint16_t parms_size(const UObject* function) noexcept
{
	return mem::read<std::uint16_t>(function, layout::ufunction::parms_size);
}

std::uint32_t function_flags(const UObject* function) noexcept
{
	return mem::read<std::uint32_t>(function, layout::ufunction::function_flags);
}

bool type_matches(const Property& property, const TypeSpec& spec)
{
	const std::wstring_view klass = property.class_name;
	switch (spec.kind)
	{
		case TypeKind::boolean:
			return klass == L"BoolProperty";
		case TypeKind::integer:
		{
			std::wstring_view expected;
			switch (spec.size)
			{
				case 1:
					expected = spec.is_signed ? L"Int8Property" : L"ByteProperty";
					break;
				case 2:
					expected = spec.is_signed ? L"Int16Property" : L"UInt16Property";
					break;
				case 4:
					expected = spec.is_signed ? L"IntProperty" : L"UInt32Property";
					break;
				case 8:
					expected = spec.is_signed ? L"Int64Property" : L"UInt64Property";
					break;
				default:
					return false;
			}
			return klass == expected && property.element_size == spec.size;
		}
		case TypeKind::floating:
			return (spec.size == 4 && klass == L"FloatProperty") || (spec.size == 8 && klass == L"DoubleProperty");
		case TypeKind::name:
			return klass == L"NameProperty";
		case TypeKind::object:
			return klass == L"ObjectProperty" && property.element_size == 8;
		case TypeKind::enumeration:
			return (klass == L"EnumProperty" || klass == L"ByteProperty") && property.element_size == spec.size;
		case TypeKind::structure:
		{
			if (klass != L"StructProperty" || property.element_size != spec.size)
			{
				return false;
			}
			void* inner = mem::ptr(property.field, layout::fstruct_property::inner_struct);
			return inner != nullptr
				   && names::to_string(objects::name_of(static_cast<const UObject*>(inner))) == spec.struct_name;
		}
	}
	return false;
}

std::string value_text(const Property& property, const void* address)
{
	if (!property || address == nullptr)
	{
		return "?";
	}
	const auto* bytes = static_cast<const std::byte*>(address);
	const auto read = [&]<typename T>()
	{
		T value;
		std::memcpy(&value, bytes, sizeof(T));
		return value;
	};
	const std::wstring& type = property.class_name;
	const std::int32_t size = property.element_size;
	if (type == L"BoolProperty")
	{
		const std::uint8_t mask = property.bool_mask != 0 ? property.bool_mask : 0xFF;
		return (std::to_integer<std::uint8_t>(bytes[0]) & mask) != 0 ? "true" : "false";
	}
	const bool is_signed
		= type == L"Int8Property" || type == L"Int16Property" || type == L"IntProperty" || type == L"Int64Property";
	if (is_signed || type == L"ByteProperty" || type == L"EnumProperty" || type == L"UInt16Property"
		|| type == L"UInt32Property" || type == L"UInt64Property")
	{
		switch (size)
		{
			case 1:
				return is_signed ? std::format("{}", read.operator()<std::int8_t>())
								 : std::format("{}", read.operator()<std::uint8_t>());
			case 2:
				return is_signed ? std::format("{}", read.operator()<std::int16_t>())
								 : std::format("{}", read.operator()<std::uint16_t>());
			case 4:
				return is_signed ? std::format("{}", read.operator()<std::int32_t>())
								 : std::format("{}", read.operator()<std::uint32_t>());
			case 8:
				return is_signed ? std::format("{}", read.operator()<std::int64_t>())
								 : std::format("{}", read.operator()<std::uint64_t>());
			default:
				break;
		}
	}
	if (type == L"FloatProperty" && size == 4)
	{
		return std::format("{:g}", read.operator()<float>());
	}
	if (type == L"DoubleProperty" && size == 8)
	{
		return std::format("{:g}", read.operator()<double>());
	}
	if (type == L"NameProperty" && size == 8)
	{
		return core::text::to_utf8(names::to_string(read.operator()<FName>()));
	}
	if (type == L"StrProperty" && size == static_cast<std::int32_t>(sizeof(ArrayHeader)))
	{
		constexpr std::size_t shown = 64;
		std::wstring text = read_string(read.operator()<ArrayHeader>());
		if (text.size() > shown)
		{
			text = text.substr(0, shown) + L"...";
		}
		return "\"" + core::text::to_utf8(text) + "\"";
	}
	if ((type == L"ObjectProperty" || type == L"ClassProperty" || type == L"InterfaceProperty") && size >= 8)
	{
		const auto* object = read.operator()<UObject*>();
		return object != nullptr ? core::text::to_utf8(names::to_string(objects::name_of(object))) : "None";
	}
	if (type == L"ArrayProperty" && size == static_cast<std::int32_t>(sizeof(ArrayHeader)))
	{
		return std::format("[{} element(s)]", read.operator()<ArrayHeader>().num);
	}
	if (type == L"StructProperty")
	{
		const UStruct* structure = struct_of(property);
		const std::wstring name = structure != nullptr
									  ? names::to_string(objects::name_of(reinterpret_cast<const UObject*>(structure)))
									  : L"";
		if ((name == L"Vector" || name == L"Rotator") && size == 24)
		{
			const auto values = read.operator()<std::array<double, 3>>();
			return std::format("({:g}, {:g}, {:g})", values[0], values[1], values[2]);
		}
		return "{" + core::text::to_utf8(name) + "}";
	}
	return "<" + core::text::to_utf8(type) + ">";
}

} // namespace e33::ue::reflection
