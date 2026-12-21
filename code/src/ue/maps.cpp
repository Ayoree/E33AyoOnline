#include <e33/ue/maps.hpp>

#include <e33/ue/layout.hpp>

#include <e33/core/text.hpp>

#include "mem.hpp"

#include <atomic>
#include <cstring>
#include <utility>

namespace e33::ue::maps
{

namespace
{

std::atomic<detail::AddFn> g_add = nullptr;

// A float's zeroes or a bool's true have more than one byte pattern, and another struct may hold padding
bool equal_by_bytes(const TypeSpec& key) noexcept
{
	switch (key.kind)
	{
		case TypeKind::name:
		case TypeKind::integer:
		case TypeKind::enumeration:
			return true;
		case TypeKind::structure:
			return key.size == guid_key.size && key.struct_name == guid_key.struct_name;
		default:
			return false;
	}
}

bool equal_by_bytes(const reflection::Property& key)
{
	const std::wstring_view klass = key.class_name;
	return klass == L"NameProperty" || klass == L"EnumProperty" || klass == L"ByteProperty" || klass == L"Int8Property"
		   || klass == L"Int16Property" || klass == L"IntProperty" || klass == L"Int64Property"
		   || klass == L"UInt16Property" || klass == L"UInt32Property" || klass == L"UInt64Property"
		   || reflection::type_matches(key, guid_key);
}

std::span<const std::byte> bytes_of(const FName& name) noexcept
{
	return std::as_bytes(std::span(&name, 1));
}

} // namespace

std::expected<void, std::string> install(const core::sig::Report& report, const core::pe::Image& image)
{
	const auto rva = report.rva(generic_map_add);
	if (!rva)
	{
		return std::unexpected("not found: " + std::string(generic_map_add.name));
	}
	g_add.store(reinterpret_cast<detail::AddFn>(image.address(*rva)), std::memory_order_release);
	return {};
}

bool is_ready() noexcept
{
	return g_add.load(std::memory_order_acquire) != nullptr;
}

Map::Map(reflection::Property property, reflection::Property key, reflection::Property value, bool found_by_bytes,
	std::int32_t value_offset, std::int32_t element_size)
	: m_property(std::move(property)), m_key(std::move(key)), m_value(std::move(value)),
	  m_found_by_bytes(found_by_bytes), m_name_keys(m_key.class_name == L"NameProperty"),
	  m_key_size(m_key.element_size), m_value_offset(value_offset), m_element_size(element_size)
{}

std::expected<Map, std::string> Map::declared(const reflection::Property& property)
{
	const std::string name = core::text::to_utf8(property.name);
	if (property.class_name != L"MapProperty")
	{
		return std::unexpected(name + " is not a map");
	}
	if ((mem::read<std::uint8_t>(property.field, layout::fmap_property::map_flags) & layout::map_uses_memory_image)
		!= 0)
	{
		return std::unexpected(name + " is a map in a memory image");
	}
	reflection::Property key = reflection::map_key(property);
	reflection::Property value = reflection::map_value(property);
	if (!key || !value)
	{
		return std::unexpected(name + ": no key or value property");
	}
	const auto value_offset = mem::read<std::int32_t>(property.field, layout::fmap_property::value_offset);
	const auto element_size = mem::read<std::int32_t>(property.field, layout::fmap_property::element_size);
	// FScriptMapLayout must leave room for the key before the value and fit both in one element.
	if (value_offset < key.element_size || element_size < value_offset + value.element_size)
	{
		return std::unexpected(name + ": the layout is not a map's");
	}
	const bool found_by_bytes = equal_by_bytes(key);
	return Map(property, std::move(key), std::move(value), found_by_bytes, value_offset, element_size);
}

std::expected<Map, std::string> Map::of(
	const reflection::Property& property, const TypeSpec& key, const TypeSpec& value)
{
	auto map = declared(property);
	if (!map)
	{
		return map;
	}
	const std::string name = core::text::to_utf8(property.name);
	if (!equal_by_bytes(key))
	{
		return std::unexpected(name + ": keys of that type cannot be found by their bytes");
	}
	if (!reflection::type_matches(map->m_key, key))
	{
		return std::unexpected(name + ": the key is of another type");
	}
	if (!reflection::type_matches(map->m_value, value))
	{
		return std::unexpected(name + ": the value is of another type");
	}
	return map;
}

std::expected<Map, std::string> Map::of(const reflection::Property& property, const TypeSpec& value)
{
	return of(property, type_spec<FName>(), value);
}

const std::byte* Map::map_of(const void* container) const noexcept
{
	return static_cast<const std::byte*>(container) + m_property.offset;
}

template<typename Visit> void* Map::walk(const void* container, Visit&& visit) const
{
	if (container == nullptr)
	{
		return nullptr;
	}
	const std::byte* map = map_of(container);
	const auto* data = static_cast<std::byte*>(mem::ptr(map, layout::script_map::data));
	const auto slots = mem::read<std::int32_t>(map, layout::script_map::data_num);
	const auto bits_num = mem::read<std::int32_t>(map, layout::script_map::num_bits);
	const void* secondary = mem::ptr(map, layout::script_map::bits_secondary);
	const void* bits = secondary != nullptr ? secondary : map + layout::script_map::bits_inline;
	for (std::int32_t i = 0; i < slots && i < bits_num; ++i)
	{
		const auto word = mem::read<std::uint32_t>(bits, static_cast<std::uint32_t>(i >> 5) * 4);
		if ((word & (1u << (i & 31))) == 0)
		{
			continue;
		}
		const std::byte* element = data + static_cast<std::ptrdiff_t>(i) * m_element_size;
		void* value = mem::at(element, static_cast<std::uint32_t>(m_value_offset));
		if (visit(std::span(element, static_cast<std::size_t>(m_key_size)), value))
		{
			return value;
		}
	}
	return nullptr;
}

void* Map::find(const void* container, std::span<const std::byte> key) const
{
	if (!m_found_by_bytes || key.size() != static_cast<std::size_t>(m_key_size))
	{
		return nullptr;
	}
	return walk(container,
		[&](std::span<const std::byte> at, void*)
		{
			return std::memcmp(at.data(), key.data(), key.size()) == 0;
		});
}

void* Map::find(const void* container, FName key) const
{
	return m_name_keys ? find(container, bytes_of(key)) : nullptr;
}

std::vector<std::pair<std::span<const std::byte>, void*>> Map::entries(const void* container) const
{
	std::vector<std::pair<std::span<const std::byte>, void*>> out;
	walk(container,
		[&](std::span<const std::byte> key, void* value)
		{
			out.emplace_back(key, value);
			return false;
		});
	return out;
}

std::vector<std::pair<FName, void*>> Map::pairs(const void* container) const
{
	std::vector<std::pair<FName, void*>> out;
	if (!m_name_keys)
	{
		return out;
	}
	walk(container,
		[&](std::span<const std::byte> key, void* value)
		{
			out.emplace_back(mem::read<FName>(key.data(), 0), value);
			return false;
		});
	return out;
}

bool Map::add(void* container, std::span<const std::byte> key, const void* value) const
{
	const detail::AddFn add = g_add.load(std::memory_order_acquire);
	if (add == nullptr || container == nullptr || value == nullptr
		|| key.size() != static_cast<std::size_t>(m_key_size))
	{
		return false;
	}
	add(map_of(container), m_property.field, key.data(), value);
	return true;
}

bool Map::add(void* container, FName key, const void* value) const
{
	return m_name_keys && add(container, bytes_of(key), value);
}

std::int32_t Map::count(const void* container) const
{
	if (container == nullptr)
	{
		return 0;
	}
	const std::byte* map = map_of(container);
	return mem::read<std::int32_t>(map, layout::script_map::data_num)
		   - mem::read<std::int32_t>(map, layout::script_map::num_free);
}

namespace detail
{

void set_add(AddFn add) noexcept
{
	g_add.store(add, std::memory_order_release);
}

} // namespace detail

} // namespace e33::ue::maps
