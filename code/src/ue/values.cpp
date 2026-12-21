#include <e33/ue/values.hpp>

#include <e33/ue/layout.hpp>
#include <e33/ue/maps.hpp>
#include <e33/ue/memory.hpp>

#include <e33/core/text.hpp>

#include "mem.hpp"

#include <algorithm>
#include <cstring>
#include <format>
#include <utility>

namespace e33::ue::values
{

namespace
{

enum class Kind : std::uint8_t
{
	boolean,
	number, // its bytes as they are: a byte or an enum, an int32 or int64, a float or double
	name,
	soft, // a TSoftObjectPtr, by its path; its sub path is a string of its own
	asset, // an object reference to an asset (its outer a package), by its path
	structure,
	array,
	map,
	refused,
};

Kind kind_of(const reflection::Property& property)
{
	const std::wstring_view klass = property.class_name;
	const std::int32_t size = property.element_size;
	if (reflection::array_dim(property) != 1)
	{
		return Kind::refused;
	}
	if (klass == L"BoolProperty")
	{
		return Kind::boolean;
	}
	if ((klass == L"ByteProperty" && size == 1) || (klass == L"IntProperty" && size == 4)
		|| (klass == L"Int64Property" && size == 8) || (klass == L"FloatProperty" && size == 4)
		|| (klass == L"DoubleProperty" && size == 8)
		|| (klass == L"EnumProperty" && (size == 1 || size == 2 || size == 4 || size == 8)))
	{
		return Kind::number;
	}
	if (klass == L"NameProperty" && size == static_cast<std::int32_t>(sizeof(FName)))
	{
		return Kind::name;
	}
	if (klass == L"SoftObjectProperty" && size == static_cast<std::int32_t>(layout::soft_object_ptr::size))
	{
		return Kind::soft;
	}
	if (klass == L"ObjectProperty" && size == static_cast<std::int32_t>(sizeof(UObject*)))
	{
		return Kind::asset;
	}
	if (klass == L"StructProperty" && reflection::struct_of(property) != nullptr)
	{
		return Kind::structure;
	}
	if (klass == L"ArrayProperty" && size == static_cast<std::int32_t>(sizeof(ArrayHeader)))
	{
		return Kind::array;
	}
	if (klass == L"MapProperty" && size == static_cast<std::int32_t>(layout::script_map::size))
	{
		return Kind::map;
	}
	return Kind::refused;
}

std::string refusal(const reflection::Property& property)
{
	if (reflection::array_dim(property) != 1)
	{
		return "a fixed array is not taken";
	}
	return std::format("{} ({} bytes) is not taken", core::text::to_utf8(property.class_name), property.element_size);
}

// Its own memory or a member's: an array, a map, a soft reference's sub path or a struct holding one
bool owns_memory(const reflection::Property& property, std::size_t depth)
{
	switch (kind_of(property))
	{
		case Kind::soft:
		case Kind::array:
		case Kind::map:
			return true;
		case Kind::structure:
			if (depth >= max_depth)
			{
				return true;
			}
			for (const reflection::Property& member : reflection::properties(reflection::struct_of(property)))
			{
				if (owns_memory(member, depth + 1))
				{
					return true;
				}
			}
			return false;
		default:
			return false;
	}
}

// The map taken at its own address: a member's offset is its container's business
std::expected<maps::Map, std::string> map_at(const reflection::Property& property)
{
	reflection::Property here = property;
	here.offset = 0;
	return maps::Map::declared(here);
}

std::string within(const reflection::Property& member, const std::string& error)
{
	return core::text::to_utf8(member.name) + ": " + error;
}

void release(const reflection::Property& property, std::byte* at, std::size_t depth);

bool is_skipped(Skipped skipped, const reflection::Property& property)
{
	return !property.name.empty()
		   && std::ranges::any_of(skipped,
			   [&](std::wstring_view name)
			   {
				   return names::equal(property.name, name);
			   });
}

// Its outer is a package: a placed actor, a component or an instanced subobject has another object there
bool is_asset(const UObject* object)
{
	const UObject* outer = objects::outer_of(object);
	return outer != nullptr
		   && names::equal(objects::name_of(reinterpret_cast<const UObject*>(objects::class_of(outer))), L"Package");
}

bool is_a(const UObject* object, const UStruct* klass)
{
	for (const UStruct* at = reinterpret_cast<const UStruct*>(objects::class_of(object)); at != nullptr;
		at = objects::super_struct(at))
	{
		if (at == klass)
		{
			return true;
		}
	}
	return false;
}

class Encoder
{
public:
	Encoder(std::vector<std::byte>& out, Skipped skipped) noexcept : m_out(out), m_skipped(skipped)
	{}

	std::expected<void, std::string> value(const reflection::Property& property, const std::byte* at, std::size_t depth)
	{
		if (depth > max_depth)
		{
			return std::unexpected(std::format("deeper than {} levels", max_depth));
		}
		if (is_skipped(m_skipped, property))
		{
			return {};
		}
		switch (kind_of(property))
		{
			case Kind::boolean:
			{
				const std::uint8_t mask = property.bool_mask != 0 ? property.bool_mask : 0xFF;
				put(static_cast<std::uint8_t>((mem::read<std::uint8_t>(at, 0) & mask) != 0 ? 1 : 0));
				return {};
			}
			case Kind::number:
				m_out.insert(m_out.end(), at, at + property.element_size);
				return {};
			case Kind::name:
			{
				const FName name = mem::read<FName>(at, 0);
				return put_text(name == FName{} ? std::string() : core::text::to_utf8(names::to_string(name)),
					max_name_bytes, "a name");
			}
			case Kind::soft:
				return soft(soft_text(at));
			case Kind::asset:
			{
				const auto* object = mem::read<const UObject*>(at, 0);
				if (object == nullptr)
				{
					return put_text({}, max_path_bytes, "a path");
				}
				const std::string path = core::text::to_utf8(objects::path_of(object));
				if (!is_asset(object))
				{
					return std::unexpected(path + " is not an asset");
				}
				return put_text(path, max_path_bytes, "a path");
			}
			case Kind::structure:
				for (const reflection::Property& member : reflection::properties(reflection::struct_of(property)))
				{
					if (const auto done = value(member, at + member.offset, depth + 1); !done)
					{
						return std::unexpected(within(member, done.error()));
					}
				}
				return {};
			case Kind::array:
			{
				const auto header = mem::read<ArrayHeader>(at, 0);
				const reflection::Property inner = reflection::array_inner(property);
				if (!inner)
				{
					return std::unexpected("an array with no element property");
				}
				if (header.num < 0 || header.num > max_elements)
				{
					return std::unexpected(std::format("a count of {} is over {}", header.num, max_elements));
				}
				if (header.num > 0 && header.data == nullptr)
				{
					return std::unexpected(std::format("an array of {} with no elements", header.num));
				}
				put(static_cast<std::uint32_t>(header.num));
				const auto* elements = static_cast<const std::byte*>(header.data);
				for (std::int32_t i = 0; i < header.num; ++i)
				{
					const auto done
						= value(inner, elements + static_cast<std::ptrdiff_t>(i) * inner.element_size, depth + 1);
					if (!done)
					{
						return done;
					}
				}
				return {};
			}
			case Kind::map:
			{
				const auto map = map_at(property);
				if (!map)
				{
					return std::unexpected(map.error());
				}
				const auto pairs = map->entries(at);
				if (pairs.size() > static_cast<std::size_t>(max_elements))
				{
					return std::unexpected(std::format("a count of {} is over {}", pairs.size(), max_elements));
				}
				put(static_cast<std::uint32_t>(pairs.size()));
				for (const auto& [key, pair_value] : pairs)
				{
					if (auto done = value(map->key(), key.data(), depth + 1); !done)
					{
						return done;
					}
					if (auto done = value(map->value(), static_cast<const std::byte*>(pair_value), depth + 1); !done)
					{
						return done;
					}
				}
				return {};
			}
			case Kind::refused:
				break;
		}
		return std::unexpected(refusal(property));
	}

	std::expected<void, std::string> soft(const std::string& text)
	{
		return put_text(text, max_path_bytes, "a path");
	}

private:
	template<typename T> void put(T value)
	{
		const auto bytes = std::as_bytes(std::span(&value, 1));
		m_out.insert(m_out.end(), bytes.begin(), bytes.end());
	}

	std::expected<void, std::string> put_text(const std::string& text, std::size_t limit, std::string_view what)
	{
		if (text.size() > limit)
		{
			return std::unexpected(std::format("{} of {} bytes is over {}", what, text.size(), limit));
		}
		put(static_cast<std::uint32_t>(text.size()));
		const auto bytes = std::as_bytes(std::span(text));
		m_out.insert(m_out.end(), bytes.begin(), bytes.end());
		return {};
	}

	std::vector<std::byte>& m_out;
	Skipped m_skipped;
};

class Decoder
{
public:
	Decoder(std::span<const std::byte> bytes, const NameOf& name_of, const LoadAsset& load, Skipped skipped) noexcept
		: m_bytes(bytes), m_name_of(name_of), m_load(load), m_skipped(skipped)
	{}

	// `at` is zeroed memory of the property's size
	std::expected<void, std::string> value(const reflection::Property& property, std::byte* at, std::size_t depth)
	{
		if (depth > max_depth)
		{
			return std::unexpected(std::format("deeper than {} levels", max_depth));
		}
		if (is_skipped(m_skipped, property))
		{
			return {};
		}
		switch (kind_of(property))
		{
			case Kind::boolean:
			{
				const auto flag = take<std::uint8_t>();
				if (!flag)
				{
					return std::unexpected(flag.error());
				}
				if (*flag > 1)
				{
					return std::unexpected(std::format("a bool of {}", *flag));
				}
				// As the engine sets one: a native bool's whole byte to 1, a bit field's bit
				if (*flag != 0)
				{
					const auto set = mem::read<std::uint8_t>(property.field, layout::fbool_property::byte_mask);
					const auto byte = mem::read<std::uint8_t>(at, 0);
					mem::write(at, 0, static_cast<std::uint8_t>((byte & ~property.bool_mask) | set));
				}
				return {};
			}
			case Kind::number:
			{
				const auto bytes = take_bytes(static_cast<std::size_t>(property.element_size));
				if (!bytes)
				{
					return std::unexpected(bytes.error());
				}
				std::memcpy(at, bytes->data(), bytes->size());
				return {};
			}
			case Kind::name:
				return name(at);
			case Kind::soft:
				return soft(at);
			case Kind::asset:
				return asset(property, at);
			case Kind::structure:
				for (const reflection::Property& member : reflection::properties(reflection::struct_of(property)))
				{
					if (member.offset + static_cast<std::uint32_t>(member.element_size)
						> static_cast<std::uint32_t>(property.element_size))
					{
						return std::unexpected(within(member, "past its struct's end"));
					}
					if (const auto done = value(member, at + member.offset, depth + 1); !done)
					{
						return std::unexpected(within(member, done.error()));
					}
				}
				return {};
			case Kind::array:
				return array(property, at, depth);
			case Kind::map:
				return map(property, at, depth);
			case Kind::refused:
				break;
		}
		return std::unexpected(refusal(property));
	}

	[[nodiscard]] std::size_t left() const noexcept
	{
		return m_bytes.size() - m_at;
	}

private:
	std::expected<std::span<const std::byte>, std::string> take_bytes(std::size_t size)
	{
		if (left() < size)
		{
			return std::unexpected(std::string("the bytes end early"));
		}
		const auto out = m_bytes.subspan(m_at, size);
		m_at += size;
		return out;
	}

	template<typename T> std::expected<T, std::string> take()
	{
		const auto bytes = take_bytes(sizeof(T));
		if (!bytes)
		{
			return std::unexpected(bytes.error());
		}
		T value;
		std::memcpy(&value, bytes->data(), sizeof(T));
		return value;
	}

	std::expected<std::int32_t, std::string> count()
	{
		const auto count = take<std::uint32_t>();
		if (!count)
		{
			return std::unexpected(count.error());
		}
		if (*count > static_cast<std::uint32_t>(max_elements))
		{
			return std::unexpected(std::format("a count of {} is over {}", *count, max_elements));
		}
		return static_cast<std::int32_t>(*count);
	}

	std::expected<std::string, std::string> text(std::size_t limit, std::string_view what)
	{
		const auto size = take<std::uint32_t>();
		if (!size)
		{
			return std::unexpected(size.error());
		}
		if (*size > limit)
		{
			return std::unexpected(std::format("{} of {} bytes is over {}", what, *size, limit));
		}
		const auto bytes = take_bytes(*size);
		if (!bytes)
		{
			return std::unexpected(bytes.error());
		}
		return std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size());
	}

	std::expected<FName, std::string> made_name(std::wstring_view text)
	{
		const std::optional<FName> made = m_name_of ? m_name_of(text) : std::nullopt;
		if (!made)
		{
			return std::unexpected("no name for \"" + core::text::to_utf8(text) + "\"");
		}
		return *made;
	}

	std::expected<void, std::string> name(std::byte* at)
	{
		const auto text = this->text(max_name_bytes, "a name");
		if (!text)
		{
			return std::unexpected(text.error());
		}
		if (text->empty())
		{
			return {}; // None, as the zeroed memory already is
		}
		const auto made = made_name(core::text::to_wide(*text));
		if (!made)
		{
			return std::unexpected(made.error());
		}
		mem::write(at, 0, *made);
		return {};
	}

	// soft_text's form; the weak pointer stays zero, so the engine resolves the path as it would its own
	std::expected<void, std::string> soft(std::byte* at)
	{
		const auto text = this->text(max_path_bytes, "a path");
		if (!text)
		{
			return std::unexpected(text.error());
		}
		if (text->empty())
		{
			return {}; // none
		}
		const std::wstring path = core::text::to_wide(*text);
		const std::size_t colon = path.find(L':');
		const std::wstring_view head = std::wstring_view(path).substr(0, colon);
		const std::size_t dot = head.find(L'.');
		const std::wstring_view package = head.substr(0, dot);
		const std::wstring_view asset = dot != std::wstring_view::npos ? head.substr(dot + 1) : std::wstring_view();
		if (package.empty())
		{
			return std::unexpected("no package in \"" + *text + "\"");
		}
		const auto package_name = made_name(package);
		if (!package_name)
		{
			return std::unexpected(package_name.error());
		}
		mem::write(at, layout::soft_object_ptr::package, *package_name);
		if (!asset.empty())
		{
			const auto asset_name = made_name(asset);
			if (!asset_name)
			{
				return std::unexpected(asset_name.error());
			}
			mem::write(at, layout::soft_object_ptr::asset, *asset_name);
		}
		if (colon != std::wstring::npos && colon + 1 < path.size())
		{
			String sub_path(std::wstring_view(path).substr(colon + 1));
			if (sub_path.header().data == nullptr)
			{
				return std::unexpected("no engine memory");
			}
			mem::write(at, layout::soft_object_ptr::sub_path, sub_path.release());
		}
		return {};
	}

	// "<package>.<asset>", found or loaded, of the property's class
	std::expected<void, std::string> asset(const reflection::Property& property, std::byte* at)
	{
		const auto text = this->text(max_path_bytes, "a path");
		if (!text)
		{
			return std::unexpected(text.error());
		}
		if (text->empty())
		{
			return {}; // none
		}
		const std::wstring path = core::text::to_wide(*text);
		const std::size_t dot = path.find(L'.');
		if (dot == 0 || dot == std::wstring::npos || dot + 1 == path.size()
			|| path.find_first_of(L".:", dot + 1) != std::wstring::npos)
		{
			return std::unexpected("\"" + *text + "\" is not an asset's path");
		}
		UObject* object = objects::find_object(path);
		if (object == nullptr && m_load)
		{
			const auto loaded = m_load(std::wstring_view(path).substr(0, dot), std::wstring_view(path).substr(dot + 1));
			if (!loaded)
			{
				return std::unexpected(*text + ": " + loaded.error());
			}
			object = *loaded;
		}
		if (object == nullptr)
		{
			return std::unexpected(*text + " is not found");
		}
		const auto* klass
			= static_cast<const UStruct*>(mem::ptr(property.field, layout::fobject_property::property_class));
		if (klass != nullptr && !is_a(object, klass))
		{
			return std::unexpected(
				*text + " is not a "
				+ core::text::to_utf8(names::to_string(objects::name_of(reinterpret_cast<const UObject*>(klass)))));
		}
		mem::write(at, 0, object);
		return {};
	}

	std::expected<void, std::string> array(const reflection::Property& property, std::byte* at, std::size_t depth)
	{
		const reflection::Property inner = reflection::array_inner(property);
		if (!inner)
		{
			return std::unexpected("an array with no element property");
		}
		const auto num = count();
		if (!num)
		{
			return std::unexpected(num.error());
		}
		if (*num == 0)
		{
			return {};
		}
		const std::size_t size = static_cast<std::size_t>(*num) * static_cast<std::size_t>(inner.element_size);
		auto* elements = static_cast<std::byte*>(memory::alloc(size));
		if (elements == nullptr)
		{
			return std::unexpected("no engine memory");
		}
		// The whole array is in place before its elements, so a failure frees the ones built so far
		std::memset(elements, 0, size);
		mem::write(at, 0, ArrayHeader{ elements, *num, *num });
		for (std::int32_t i = 0; i < *num; ++i)
		{
			const auto done = value(inner, elements + static_cast<std::ptrdiff_t>(i) * inner.element_size, depth + 1);
			if (!done)
			{
				return done;
			}
		}
		return {};
	}

	std::expected<void, std::string> map(const reflection::Property& property, std::byte* at, std::size_t depth)
	{
		const auto target = map_at(property);
		if (!target)
		{
			return std::unexpected(target.error());
		}
		const auto num = count();
		if (!num)
		{
			return std::unexpected(num.error());
		}
		// The engine copies each pair by its properties, so the buffers are reused, what a pair held freed after it
		std::vector<std::byte> key(static_cast<std::size_t>(target->key().element_size));
		std::vector<std::byte> pair_value(static_cast<std::size_t>(target->value().element_size));
		for (std::int32_t i = 0; i < *num; ++i)
		{
			std::ranges::fill(key, std::byte{ 0 });
			std::ranges::fill(pair_value, std::byte{ 0 });
			const auto done = [&]() -> std::expected<void, std::string>
			{
				if (auto key_done = value(target->key(), key.data(), depth + 1); !key_done)
				{
					return key_done;
				}
				if (auto value_done = value(target->value(), pair_value.data(), depth + 1); !value_done)
				{
					return value_done;
				}
				if (!target->add(at, key, pair_value.data()))
				{
					return std::unexpected(std::string("the engine's map function is missing"));
				}
				return {};
			}();
			release(target->key(), key.data(), depth + 1);
			release(target->value(), pair_value.data(), depth + 1);
			if (!done)
			{
				return done;
			}
		}
		return {};
	}

	std::span<const std::byte> m_bytes;
	std::size_t m_at = 0;
	const NameOf& m_name_of;
	const LoadAsset& m_load;
	Skipped m_skipped;
};

void release(const reflection::Property& property, std::byte* at, std::size_t depth)
{
	if (depth > max_depth)
	{
		return;
	}
	switch (kind_of(property))
	{
		case Kind::structure:
			for (const reflection::Property& member : reflection::properties(reflection::struct_of(property)))
			{
				if (member.offset + static_cast<std::uint32_t>(member.element_size)
					<= static_cast<std::uint32_t>(property.element_size))
				{
					release(member, at + member.offset, depth + 1);
				}
			}
			return;
		case Kind::array:
		{
			const auto header = mem::read<ArrayHeader>(at, 0);
			const reflection::Property inner = reflection::array_inner(property);
			auto* elements = static_cast<std::byte*>(header.data);
			if (elements != nullptr && inner && owns_memory(inner, depth + 1))
			{
				for (std::int32_t i = 0; i < header.num; ++i)
				{
					release(inner, elements + static_cast<std::ptrdiff_t>(i) * inner.element_size, depth + 1);
				}
			}
			memory::free(elements);
			mem::write(at, 0, ArrayHeader{});
			return;
		}
		case Kind::soft:
			memory::free(mem::ptr(at, layout::soft_object_ptr::sub_path));
			std::memset(at, 0, layout::soft_object_ptr::size);
			return;
		case Kind::map:
		{
			// What each live pair holds, then the slots and the bits' and the hash's own buffers: all the engine memory
			// it holds
			const auto map = map_at(property);
			if (map && (owns_memory(map->key(), depth + 1) || owns_memory(map->value(), depth + 1)))
			{
				for (const auto& [key, value] : map->entries(at))
				{
					// The slot is this map's own memory, freed below
					release(map->key(), const_cast<std::byte*>(key.data()), depth + 1);
					release(map->value(), static_cast<std::byte*>(value), depth + 1);
				}
			}
			memory::free(mem::ptr(at, layout::script_map::data));
			memory::free(mem::ptr(at, layout::script_map::bits_secondary));
			memory::free(mem::ptr(at, layout::script_map::hash_secondary));
			std::memset(at, 0, layout::script_map::size);
			return;
		}
		default:
			return;
	}
}

} // namespace

std::expected<std::vector<std::byte>, std::string> encode(
	const reflection::Property& property, const void* value, Skipped skipped)
{
	std::vector<std::byte> out;
	Encoder encoder(out, skipped);
	if (const auto done = encoder.value(property, static_cast<const std::byte*>(value), 0); !done)
	{
		return std::unexpected(within(property, done.error()));
	}
	return out;
}

std::expected<void, std::string> decode(const reflection::Property& property, std::span<const std::byte> bytes,
	void* out, const NameOf& name_of, const LoadAsset& load, Skipped skipped)
{
	auto* at = static_cast<std::byte*>(out);
	Decoder decoder(bytes, name_of, load, skipped);
	auto done = decoder.value(property, at, 0);
	if (done && decoder.left() != 0)
	{
		done = std::unexpected(std::format("{} byte(s) left over", decoder.left()));
	}
	if (!done)
	{
		release(property, at, 0);
		std::memset(at, 0, static_cast<std::size_t>(property.element_size));
		return std::unexpected(within(property, done.error()));
	}
	return {};
}

void free(const reflection::Property& property, void* value)
{
	auto* at = static_cast<std::byte*>(value);
	release(property, at, 0);
	std::memset(at, 0, static_cast<std::size_t>(property.element_size));
}

std::string soft_text(const void* value)
{
	const FName package = mem::read<FName>(value, layout::soft_object_ptr::package);
	const FName asset = mem::read<FName>(value, layout::soft_object_ptr::asset);
	const std::wstring sub_path = read_string(mem::read<ArrayHeader>(value, layout::soft_object_ptr::sub_path));
	std::wstring text = package != FName{} ? names::to_string(package) : std::wstring();
	if (asset != FName{})
	{
		text += L"." + names::to_string(asset);
	}
	if (!sub_path.empty())
	{
		text += L":" + sub_path;
	}
	return core::text::to_utf8(text);
}

std::expected<std::vector<std::byte>, std::string> encode_soft(std::string_view text)
{
	std::vector<std::byte> out;
	Encoder encoder(out, {});
	if (const auto done = encoder.soft(std::string(text)); !done)
	{
		return std::unexpected(done.error());
	}
	return out;
}

} // namespace e33::ue::values
