#include <e33/ue/frame.hpp>

#include <e33/ue/call.hpp>
#include <e33/ue/layout.hpp>
#include <e33/ue/maps.hpp>
#include <e33/ue/memory.hpp>
#include <e33/ue/runtime.hpp>

#include <e33/core/text.hpp>

#include "mem.hpp"

#include <algorithm>
#include <utility>

namespace e33::ue
{

namespace
{

// The element types an array parameter may have: plain values, or strings the frame frees one by one.
bool plain_element(std::wstring_view klass)
{
	return klass == L"NameProperty" || klass == L"ObjectProperty" || klass == L"ClassProperty"
		   || klass == L"BoolProperty" || klass == L"ByteProperty" || klass == L"EnumProperty"
		   || klass == L"IntProperty" || klass == L"Int64Property" || klass == L"FloatProperty"
		   || klass == L"DoubleProperty";
}

bool owns_unsupported(const reflection::Parameter& parameter)
{
	if ((!parameter.is_out || parameter.is_const) && !parameter.is_return)
	{
		return false;
	}
	const std::wstring_view klass = parameter.property.class_name;
	if (klass == L"ArrayProperty")
	{
		const std::wstring element = reflection::array_inner(parameter.property).class_name;
		return !plain_element(element) && element != L"StrProperty";
	}
	return klass == L"MapProperty" || klass == L"SetProperty";
}

// Parameters the frame frees or releases its own way, which set_raw and clear leave alone
bool owns_memory(std::wstring_view klass)
{
	return klass == L"StrProperty" || klass == L"ArrayProperty" || klass == L"TextProperty";
}

} // namespace

std::expected<Frame, std::string> Frame::resolve(UObject* function)
{
	if (function == nullptr)
	{
		return std::unexpected("no function");
	}
	Frame frame;
	frame.m_function = Weak::from(function);
	frame.m_name = core::text::to_utf8(names::to_string(objects::name_of(function)));
	frame.m_size = reflection::parms_size(function);
	for (const reflection::Parameter& parameter : reflection::function_parameters(function))
	{
		if (owns_unsupported(parameter))
		{
			return std::unexpected(frame.m_name + ": an output of type "
								   + core::text::to_utf8(parameter.property.class_name) + " is not supported");
		}
		if (parameter.property.class_name == L"StrProperty")
		{
			frame.m_string_offsets.push_back(parameter.property.offset);
		}
		else if (parameter.property.class_name == L"TextProperty")
		{
			frame.m_text_offsets.push_back(parameter.property.offset);
		}
		else if (parameter.property.class_name == L"ArrayProperty")
		{
			const reflection::Property inner = reflection::array_inner(parameter.property);
			OwnedArray owned{ parameter.property.offset, static_cast<std::uint32_t>(inner.element_size), {}, {} };
			if (inner.class_name == L"StrProperty")
			{
				owned.strings.push_back(0);
			}
			else if (inner.class_name == L"TextProperty")
			{
				owned.texts.push_back(0);
			}
			else if (const UStruct* element = reflection::struct_of(inner))
			{
				// An argument struct's own members: set_format_arguments builds no deeper
				for (const reflection::Property& member : reflection::properties(element))
				{
					if (member.class_name == L"StrProperty")
					{
						owned.strings.push_back(member.offset);
					}
					else if (member.class_name == L"TextProperty")
					{
						owned.texts.push_back(member.offset);
					}
				}
			}
			frame.m_arrays.push_back(std::move(owned));
		}
	}
	if (frame.m_size > 0)
	{
		frame.m_buffer = std::make_unique<std::byte[]>(frame.m_size);
	}
	return frame;
}

std::expected<Frame, std::string> Frame::resolve(const UClass* klass, std::wstring_view name)
{
	if (klass == nullptr)
	{
		return std::unexpected("no class for " + core::text::to_utf8(name));
	}
	UObject* function = reflection::find_function(klass, name);
	if (function == nullptr)
	{
		return std::unexpected("function not found: " + core::text::to_utf8(name));
	}
	return resolve(function);
}

Frame::Frame(Frame&& other) noexcept
	: m_function(other.m_function), m_name(std::move(other.m_name)), m_buffer(std::move(other.m_buffer)),
	  m_size(std::exchange(other.m_size, 0)), m_string_offsets(std::move(other.m_string_offsets)),
	  m_text_offsets(std::move(other.m_text_offsets)), m_arrays(std::move(other.m_arrays)),
	  m_built(std::move(other.m_built)), m_error(std::move(other.m_error))
{}

Frame& Frame::operator=(Frame&& other) noexcept
{
	if (this != &other)
	{
		free_strings();
		m_function = other.m_function;
		m_name = std::move(other.m_name);
		m_buffer = std::move(other.m_buffer);
		m_size = std::exchange(other.m_size, 0);
		m_string_offsets = std::move(other.m_string_offsets);
		m_text_offsets = std::move(other.m_text_offsets);
		m_arrays = std::move(other.m_arrays);
		m_built = std::move(other.m_built);
		m_error = std::move(other.m_error);
	}
	return *this;
}

Frame::~Frame()
{
	free_strings();
}

void Frame::free_strings() noexcept
{
	if (m_buffer == nullptr)
	{
		return;
	}
	for (const std::uint32_t offset : m_string_offsets)
	{
		auto& header = *reinterpret_cast<ArrayHeader*>(m_buffer.get() + offset);
		memory::free(header.data);
		header = {};
	}
	for (const std::uint32_t offset : m_text_offsets)
	{
		auto& header = *reinterpret_cast<TextHeader*>(m_buffer.get() + offset);
		const Text released = Text::adopt(std::exchange(header, {}));
	}
	for (const OwnedArray& owned : m_arrays)
	{
		free_array(owned, *reinterpret_cast<ArrayHeader*>(m_buffer.get() + owned.offset));
	}
	for (const Built& built : m_built)
	{
		values::free(built.property, m_buffer.get() + built.offset);
	}
	m_built.clear();
}

void Frame::free_array(const OwnedArray& owned, ArrayHeader& header) noexcept
{
	auto* elements = static_cast<std::byte*>(header.data);
	for (std::int32_t i = 0; elements != nullptr && i < header.num; ++i)
	{
		std::byte* element = elements + static_cast<std::size_t>(i) * owned.element_size;
		for (const std::uint32_t at : owned.strings)
		{
			memory::free(reinterpret_cast<ArrayHeader*>(element + at)->data);
		}
		for (const std::uint32_t at : owned.texts)
		{
			const Text released = Text::adopt(std::exchange(*reinterpret_cast<TextHeader*>(element + at), {}));
		}
	}
	memory::free(header.data);
	header = {};
}

void Frame::free_array(std::uint32_t offset) noexcept
{
	const auto owned = std::ranges::find(m_arrays, offset, &OwnedArray::offset);
	if (owned != m_arrays.end())
	{
		free_array(*owned, *reinterpret_cast<ArrayHeader*>(m_buffer.get() + offset));
	}
}

void Frame::rebuild(const reflection::Property& property, std::byte* field)
{
	const auto earlier = std::ranges::find(m_built, property.offset, &Built::offset);
	if (earlier != m_built.end())
	{
		values::free(earlier->property, field);
		m_built.erase(earlier);
	}
	std::memset(field, 0, static_cast<std::size_t>(property.element_size));
}

Frame::Slot Frame::parameter(std::wstring_view name, reflection::Property& property) const
{
	UObject* function = m_function.get();
	if (function == nullptr)
	{
		m_error = m_name + ": the function was collected";
		return {};
	}
	property = reflection::find_property(reinterpret_cast<const UStruct*>(function), name);
	if (!property || (property.flags & layout::cpf_parm) == 0 || m_buffer == nullptr
		|| property.offset + static_cast<std::uint32_t>(property.element_size) > m_size)
	{
		m_error = m_name + ": no parameter " + core::text::to_utf8(name);
		return {};
	}
	return { m_buffer.get() + property.offset, property.bool_mask };
}

Frame::Slot Frame::typed(std::wstring_view name, const TypeSpec& spec) const
{
	reflection::Property property;
	const Slot slot = parameter(name, property);
	if (slot.field == nullptr)
	{
		return {};
	}
	const bool class_as_object
		= spec.kind == TypeKind::object && property.class_name == L"ClassProperty" && property.element_size == 8;
	if (!class_as_object && !reflection::type_matches(property, spec))
	{
		m_error
			= m_name + ": parameter " + core::text::to_utf8(name) + " is a " + core::text::to_utf8(property.class_name);
		return {};
	}
	return slot;
}

Frame& Frame::set_string(std::wstring_view name, std::wstring_view text)
{
	reflection::Property property;
	const Slot slot = parameter(name, property);
	if (slot.field == nullptr)
	{
		return *this;
	}
	if (property.class_name != L"StrProperty")
	{
		m_error = m_name + ": parameter " + core::text::to_utf8(name) + " is not a string";
		return *this;
	}
	auto& header = *reinterpret_cast<ArrayHeader*>(slot.field);
	memory::free(header.data);
	header = String(text).release();
	return *this;
}

Frame& Frame::set_text(std::wstring_view name, const Text& text)
{
	reflection::Property property;
	const Slot slot = parameter(name, property);
	if (slot.field == nullptr)
	{
		return *this;
	}
	if (property.class_name != L"TextProperty")
	{
		m_error = m_name + ": parameter " + core::text::to_utf8(name) + " is not a text";
		return *this;
	}
	auto& header = *reinterpret_cast<TextHeader*>(slot.field);
	const Text earlier = Text::adopt(std::exchange(header, Text(text).release()));
	return *this;
}

Frame& Frame::set_objects(std::wstring_view name, std::span<UObject* const> objects)
{
	return set_array(name, type_spec<UObject*>(), std::as_bytes(objects));
}

Frame& Frame::set_names(std::wstring_view name, std::span<const FName> names)
{
	return set_array(name, type_spec<FName>(), std::as_bytes(names));
}

Frame& Frame::set_format_arguments(std::wstring_view name, std::span<const FormatArgument> arguments)
{
	reflection::Property property;
	const Slot slot = parameter(name, property);
	if (slot.field == nullptr)
	{
		return *this;
	}
	const reflection::Property inner = reflection::array_inner(property);
	const UStruct* element = reflection::struct_of(inner);
	const auto member = [&](std::wstring_view field)
	{
		return element != nullptr ? reflection::find_property(element, field) : reflection::Property{};
	};
	const auto one_byte = [](const reflection::Property& found)
	{
		return found.element_size == 1 && (found.class_name == L"ByteProperty" || found.class_name == L"EnumProperty");
	};
	const reflection::Property argument_name = member(L"ArgumentName");
	const reflection::Property type = member(L"ArgumentValueType");
	const reflection::Property value = member(L"ArgumentValue");
	const reflection::Property gender = member(L"ArgumentValueGender");
	if (argument_name.class_name != L"StrProperty" || value.class_name != L"TextProperty" || !one_byte(type)
		|| !one_byte(gender))
	{
		m_error = m_name + ": parameter " + core::text::to_utf8(name) + " is not an array of FFormatArgumentData";
		return *this;
	}
	free_array(property.offset);
	if (arguments.empty())
	{
		return *this;
	}
	const auto size = static_cast<std::size_t>(inner.element_size);
	auto* elements = static_cast<std::byte*>(memory::alloc(size * arguments.size()));
	if (elements == nullptr)
	{
		m_error = m_name + ": no engine memory for " + core::text::to_utf8(name);
		return *this;
	}
	std::memset(elements, 0, size * arguments.size());
	for (std::size_t i = 0; i < arguments.size(); ++i)
	{
		std::byte* at = elements + i * size;
		*reinterpret_cast<ArrayHeader*>(at + argument_name.offset) = String(arguments[i].name).release();
		std::memcpy(at + type.offset, &arguments[i].type, 1);
		*reinterpret_cast<TextHeader*>(at + value.offset) = Text(arguments[i].text).release();
		std::memcpy(at + gender.offset, &arguments[i].gender, 1);
	}
	const auto count = static_cast<std::int32_t>(arguments.size());
	*reinterpret_cast<ArrayHeader*>(slot.field) = { elements, count, count };
	return *this;
}

Frame& Frame::set_texts(std::wstring_view name, std::span<const Text> texts)
{
	reflection::Property property;
	const Slot slot = parameter(name, property);
	if (slot.field == nullptr)
	{
		return *this;
	}
	const reflection::Property inner = reflection::array_inner(property);
	if (property.class_name != L"ArrayProperty" || inner.class_name != L"TextProperty"
		|| inner.element_size != static_cast<std::int32_t>(sizeof(TextHeader)))
	{
		m_error = m_name + ": parameter " + core::text::to_utf8(name) + " is not an array of texts";
		return *this;
	}
	// An empty element would hand the callee a text with no data
	if (std::ranges::any_of(texts,
			[](const Text& text)
			{
				return !text;
			}))
	{
		m_error = m_name + ": parameter " + core::text::to_utf8(name) + " is given an empty text";
		return *this;
	}
	free_array(property.offset);
	if (texts.empty())
	{
		return *this;
	}
	auto* elements = static_cast<TextHeader*>(memory::alloc(sizeof(TextHeader) * texts.size()));
	if (elements == nullptr)
	{
		m_error = m_name + ": no engine memory for " + core::text::to_utf8(name);
		return *this;
	}
	for (std::size_t i = 0; i < texts.size(); ++i)
	{
		elements[i] = Text(texts[i]).release();
	}
	const auto count = static_cast<std::int32_t>(texts.size());
	*reinterpret_cast<ArrayHeader*>(slot.field) = { elements, count, count };
	return *this;
}

Frame& Frame::set_decoded(std::wstring_view name, std::span<const std::byte> bytes, const values::NameOf& name_of,
	const values::LoadAsset& load, values::Skipped skipped)
{
	reflection::Property property;
	const Slot slot = parameter(name, property);
	if (slot.field == nullptr)
	{
		return *this;
	}
	if (property.class_name == L"StrProperty" || property.class_name == L"ArrayProperty")
	{
		m_error = m_name + ": parameter " + core::text::to_utf8(name) + " is a string or an array";
		return *this;
	}
	rebuild(property, slot.field);
	if (const auto decoded = values::decode(property, bytes, slot.field, name_of, load, skipped); !decoded)
	{
		m_error = m_name + ": parameter " + core::text::to_utf8(name) + ": " + decoded.error();
		return *this;
	}
	const std::uint32_t offset = property.offset;
	m_built.push_back({ offset, std::move(property) });
	return *this;
}

Frame& Frame::set_map(std::wstring_view name, const TypeSpec& key, const TypeSpec& value,
	std::span<const std::byte> keys, std::span<const std::byte> values)
{
	reflection::Property property;
	const Slot slot = parameter(name, property);
	if (slot.field == nullptr)
	{
		return *this;
	}
	const std::string what = m_name + ": parameter " + core::text::to_utf8(name);
	// The engine copies a pair into its own slots: a struct value's strings or arrays would stay the caller's
	if (value.kind == TypeKind::structure)
	{
		m_error = what + ": a map of structs is not supported";
		return *this;
	}
	const auto map = maps::Map::of(property, key, value);
	if (!map)
	{
		m_error = m_name + ": " + map.error();
		return *this;
	}
	const auto key_size = static_cast<std::size_t>(map->key().element_size);
	const auto value_size = static_cast<std::size_t>(map->value().element_size);
	if (key_size == 0 || keys.size() % key_size != 0 || values.size() != keys.size() / key_size * value_size)
	{
		m_error = what + ": the keys and values do not pair";
		return *this;
	}
	rebuild(property, slot.field);
	m_built.push_back({ property.offset, property });
	for (std::size_t at = 0; at * key_size < keys.size(); ++at)
	{
		if (!map->add(m_buffer.get(), keys.subspan(at * key_size, key_size), values.data() + at * value_size))
		{
			m_error = what + ": the engine's map function is missing";
			return *this;
		}
	}
	return *this;
}

Frame& Frame::set_array(std::wstring_view name, const TypeSpec& element, std::span<const std::byte> bytes)
{
	reflection::Property property;
	const Slot slot = parameter(name, property);
	if (slot.field == nullptr)
	{
		return *this;
	}
	if (property.class_name != L"ArrayProperty"
		|| !reflection::type_matches(reflection::array_inner(property), element))
	{
		m_error = m_name + ": parameter " + core::text::to_utf8(name) + " is not an array of that type";
		return *this;
	}
	if (!assign(*reinterpret_cast<ArrayHeader*>(slot.field), bytes, static_cast<std::size_t>(element.size)))
	{
		m_error = m_name + ": no engine memory for " + core::text::to_utf8(name);
	}
	return *this;
}

Frame& Frame::set_struct(std::wstring_view name, std::wstring_view struct_name, std::span<const std::byte> bytes)
{
	const Slot slot = typed(name, TypeSpec{ .kind = TypeKind::structure,
									  .size = static_cast<std::int32_t>(bytes.size()),
									  .is_signed = false,
									  .struct_name = struct_name });
	if (slot.field != nullptr)
	{
		std::memcpy(slot.field, bytes.data(), bytes.size());
	}
	return *this;
}

Frame& Frame::set_field(std::wstring_view name, std::wstring_view field, std::span<const std::byte> bytes)
{
	reflection::Property property;
	const Slot slot = parameter(name, property);
	if (slot.field == nullptr)
	{
		return *this;
	}
	const UStruct* structure = reflection::struct_of(property);
	const reflection::Property member
		= structure != nullptr ? reflection::find_property(structure, field) : reflection::Property{};
	if (!member || member.class_name == L"BoolProperty" || member.class_name == L"StrProperty"
		|| member.class_name == L"ArrayProperty" || member.element_size != static_cast<std::int32_t>(bytes.size())
		|| member.offset + bytes.size() > static_cast<std::size_t>(property.element_size))
	{
		m_error = m_name + ": parameter " + core::text::to_utf8(name) + " has no field " + core::text::to_utf8(field)
				  + " of " + std::to_string(bytes.size()) + " bytes";
		return *this;
	}
	std::memcpy(slot.field + member.offset, bytes.data(), bytes.size());
	return *this;
}

Frame& Frame::clear(std::wstring_view name)
{
	reflection::Property property;
	const Slot slot = parameter(name, property);
	if (slot.field == nullptr)
	{
		return *this;
	}
	if (owns_memory(property.class_name))
	{
		m_error = m_name + ": parameter " + core::text::to_utf8(name) + " owns memory";
		return *this;
	}
	std::memset(slot.field, 0, static_cast<std::size_t>(property.element_size));
	return *this;
}

Frame& Frame::set_raw(std::wstring_view name, std::span<const std::byte> bytes)
{
	reflection::Property property;
	const Slot slot = parameter(name, property);
	if (slot.field == nullptr)
	{
		return *this;
	}
	if (property.element_size != static_cast<std::int32_t>(bytes.size()) || owns_memory(property.class_name))
	{
		m_error = m_name + ": parameter " + core::text::to_utf8(name) + " does not take " + std::to_string(bytes.size())
				  + " bytes";
		return *this;
	}
	std::memcpy(slot.field, bytes.data(), bytes.size());
	return *this;
}

std::expected<void, std::string> Frame::invoke(UObject* object)
{
	if (!m_error.empty())
	{
		return std::unexpected(m_error);
	}
	if (!runtime::is_game_thread())
	{
		return std::unexpected(m_name + ": called off the game thread");
	}
	UObject* function = m_function.get();
	if (function == nullptr)
	{
		return std::unexpected(m_name + ": the function was collected");
	}
	if (object == nullptr || objects::is_garbage(object))
	{
		return std::unexpected(m_name + ": the object is not alive");
	}
	return call::invoke(object, function, m_buffer.get());
}

std::expected<void, std::string> Frame::invoke_static()
{
	UObject* function = m_function.get();
	if (function == nullptr)
	{
		return std::unexpected(m_name + ": the function was collected");
	}
	UObject* klass = objects::outer_of(function);
	UObject* default_object
		= klass != nullptr ? static_cast<UObject*>(mem::ptr(klass, layout::uclass::class_default_object)) : nullptr;
	if (default_object == nullptr)
	{
		return std::unexpected(m_name + ": no class default object");
	}
	return invoke(default_object);
}

std::expected<std::wstring, std::string> Frame::get_string(std::wstring_view name) const
{
	reflection::Property property;
	const Slot slot = parameter(name, property);
	if (slot.field == nullptr)
	{
		return std::unexpected(m_error);
	}
	if (property.class_name != L"StrProperty")
	{
		return std::unexpected(m_name + ": parameter " + core::text::to_utf8(name) + " is not a string");
	}
	return read_string(*reinterpret_cast<const ArrayHeader*>(slot.field));
}

std::expected<Text, std::string> Frame::get_text(std::wstring_view name) const
{
	reflection::Property property;
	const Slot slot = parameter(name, property);
	if (slot.field == nullptr)
	{
		return std::unexpected(m_error);
	}
	if (property.class_name != L"TextProperty")
	{
		return std::unexpected(m_name + ": parameter " + core::text::to_utf8(name) + " is not a text");
	}
	return Text::copy_of(*reinterpret_cast<const TextHeader*>(slot.field));
}

std::expected<std::span<const std::byte>, std::string> Frame::get_raw(std::wstring_view name) const
{
	reflection::Property property;
	const Slot slot = parameter(name, property);
	if (slot.field == nullptr)
	{
		return std::unexpected(m_error);
	}
	return std::span<const std::byte>(slot.field, static_cast<std::size_t>(property.element_size));
}

std::expected<const ArrayHeader*, std::string> Frame::array(
	std::wstring_view name, std::wstring_view element_class) const
{
	reflection::Property property;
	const Slot slot = parameter(name, property);
	if (slot.field == nullptr)
	{
		return std::unexpected(m_error);
	}
	if (reflection::array_inner(property).class_name != element_class)
	{
		return std::unexpected(m_name + ": parameter " + core::text::to_utf8(name) + " is not an array of "
							   + core::text::to_utf8(element_class));
	}
	return reinterpret_cast<const ArrayHeader*>(slot.field);
}

std::expected<std::vector<FName>, std::string> Frame::get_names(std::wstring_view name) const
{
	const auto header = array(name, L"NameProperty");
	if (!header)
	{
		return std::unexpected(header.error());
	}
	std::vector<FName> out(static_cast<std::size_t>((*header)->num));
	if (!out.empty())
	{
		std::memcpy(out.data(), (*header)->data, out.size() * sizeof(FName));
	}
	return out;
}

std::expected<std::vector<std::wstring>, std::string> Frame::get_strings(std::wstring_view name) const
{
	const auto header = array(name, L"StrProperty");
	if (!header)
	{
		return std::unexpected(header.error());
	}
	std::vector<std::wstring> out;
	const auto* strings = static_cast<const ArrayHeader*>((*header)->data);
	for (std::int32_t i = 0; i < (*header)->num; ++i)
	{
		out.push_back(read_string(strings[i]));
	}
	return out;
}

std::expected<std::span<const std::byte>, std::string> Frame::get_struct(
	std::wstring_view name, std::wstring_view struct_name) const
{
	reflection::Property property;
	const Slot slot = parameter(name, property);
	if (slot.field == nullptr)
	{
		return std::unexpected(m_error);
	}
	const TypeSpec spec{
		.kind = TypeKind::structure, .size = property.element_size, .is_signed = false, .struct_name = struct_name
	};
	if (!reflection::type_matches(property, spec))
	{
		return std::unexpected(
			m_name + ": parameter " + core::text::to_utf8(name) + " is not a " + core::text::to_utf8(struct_name));
	}
	return std::span<const std::byte>(slot.field, static_cast<std::size_t>(property.element_size));
}

} // namespace e33::ue
