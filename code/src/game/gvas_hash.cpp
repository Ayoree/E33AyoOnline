#include "gvas_hash.hpp"

#include "gvas.hpp"

#include <e33/core/text.hpp>
#include <e33/net/hash.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <cwctype>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace e33::game::gvas
{

namespace
{

constexpr std::size_t max_depth = 16;
constexpr std::size_t max_type_nodes = 64;
constexpr std::int32_t max_count = 1 << 20;
constexpr std::int32_t max_string = 1 << 16;

// EPropertyTagFlags
constexpr std::uint8_t tag_has_array_index = 0x01;
constexpr std::uint8_t tag_has_property_guid = 0x02;
constexpr std::uint8_t tag_has_extensions = 0x04;
constexpr std::uint8_t tag_bool_true = 0x10;

// Names compared without case: struct fields that count as absent, and arrays whose elements count in any order.
struct Names
{
	std::span<const std::string_view> skipped;
	std::span<const std::string_view> any_order;
};

struct NativeStruct
{
	std::string_view name;
	std::size_t size = 0;
};

// Read these structs as fixed-size bytes and all others as tagged property lists.
constexpr std::array native_structs{ NativeStruct{ "Guid", 16 }, NativeStruct{ "Vector", 24 },
	NativeStruct{ "Vector2D", 16 }, NativeStruct{ "Vector4", 32 }, NativeStruct{ "Rotator", 24 },
	NativeStruct{ "Quat", 32 }, NativeStruct{ "LinearColor", 16 }, NativeStruct{ "Color", 4 },
	NativeStruct{ "IntPoint", 8 }, NativeStruct{ "IntVector", 12 }, NativeStruct{ "DateTime", 8 },
	NativeStruct{ "Timespan", 8 } };

class Reader
{
public:
	explicit Reader(std::span<const std::byte> data) noexcept : m_data(data)
	{}

	[[nodiscard]] bool at_end() const noexcept
	{
		return m_at == m_data.size();
	}

	std::optional<std::span<const std::byte>> bytes(std::size_t count) noexcept
	{
		if (m_data.size() - m_at < count)
		{
			return std::nullopt;
		}
		const auto view = m_data.subspan(m_at, count);
		m_at += count;
		return view;
	}

	std::span<const std::byte> rest() noexcept
	{
		const auto view = m_data.subspan(m_at);
		m_at = m_data.size();
		return view;
	}

	template<typename T> std::optional<T> read() noexcept
	{
		const auto view = bytes(sizeof(T));
		if (!view)
		{
			return std::nullopt;
		}
		T value;
		std::memcpy(&value, view->data(), sizeof(T));
		return value;
	}

	// An FString as UTF-16 code units, its terminator dropped. The length counts the terminator: positive for 8-bit
	// characters, negative for UTF-16.
	std::optional<std::wstring> string()
	{
		const auto length = read<std::int32_t>();
		if (!length || *length < -max_string || *length > max_string)
		{
			return std::nullopt;
		}
		if (*length == 0)
		{
			return std::wstring();
		}
		const bool wide = *length < 0;
		const auto count = static_cast<std::size_t>(wide ? -*length : *length);
		const auto view = bytes(wide ? count * 2 : count);
		if (!view)
		{
			return std::nullopt;
		}
		std::wstring text(count, L'\0');
		if (wide)
		{
			std::memcpy(text.data(), view->data(), count * 2);
		}
		else
		{
			std::ranges::transform(*view, text.begin(),
				[](std::byte c)
				{
					return static_cast<wchar_t>(std::to_integer<unsigned char>(c));
				});
		}
		if (text.back() != L'\0')
		{
			return std::nullopt;
		}
		text.pop_back();
		return text;
	}

private:
	std::span<const std::byte> m_data;
	std::size_t m_at = 0;
};

void hash_text(net::Hasher& hasher, std::wstring text, bool fold)
{
	if (fold)
	{
		std::ranges::transform(text, text.begin(),
			[](wchar_t c)
			{
				return static_cast<wchar_t>(std::towlower(c));
			});
	}
	hasher.value(static_cast<std::uint64_t>(text.size()));
	hasher.update(std::as_bytes(std::span(text.data(), text.size())));
}

void hash_type(net::Hasher& hasher, const TypeName& type)
{
	std::wstring name(type.name.begin(), type.name.end());
	hash_text(hasher, std::move(name), true);
	hasher.value(static_cast<std::uint64_t>(type.parameters.size()));
	for (const TypeName& parameter : type.parameters)
	{
		hash_type(hasher, parameter);
	}
}

bool is_named(std::wstring_view name, std::span<const std::string_view> names)
{
	return std::ranges::any_of(names,
		[&](std::string_view field)
		{
			return std::ranges::equal(name, field,
				[](wchar_t a, char b)
				{
					return std::towlower(a) == std::towlower(static_cast<unsigned char>(b));
				});
		});
}

bool read_type(Reader& reader, TypeName& out, std::size_t& nodes)
{
	if (++nodes > max_type_nodes)
	{
		return false;
	}
	const auto name = reader.string();
	const auto parameters = reader.read<std::int32_t>();
	if (!name || !parameters || *parameters < 0 || static_cast<std::size_t>(*parameters) > max_type_nodes)
	{
		return false;
	}
	out.name.assign(name->begin(), name->end());
	out.parameters.resize(static_cast<std::size_t>(*parameters));
	for (TypeName& parameter : out.parameters)
	{
		if (!read_type(reader, parameter, nodes))
		{
			return false;
		}
	}
	return true;
}

std::optional<std::size_t> native_size(const TypeName& type)
{
	if (type.name != "StructProperty" || type.parameters.empty())
	{
		return std::nullopt;
	}
	for (const NativeStruct& native : native_structs)
	{
		if (native.name == type.parameters.front().name)
		{
			return native.size;
		}
	}
	return std::nullopt;
}

// The size of a container's element of this type, when it has one.
std::optional<std::size_t> fixed_size(const TypeName& type)
{
	const std::string& name = type.name;
	if (name == "BoolProperty" || name == "Int8Property" || (name == "ByteProperty" && type.parameters.empty()))
	{
		return 1;
	}
	if (name == "Int16Property" || name == "UInt16Property")
	{
		return 2;
	}
	if (name == "IntProperty" || name == "UInt32Property" || name == "FloatProperty")
	{
		return 4;
	}
	if (name == "Int64Property" || name == "UInt64Property" || name == "DoubleProperty")
	{
		return 8;
	}
	return native_size(type);
}

// Names, and enum values, which go as their names.
bool is_name(const TypeName& type)
{
	return type.name == "NameProperty" || type.name == "EnumProperty"
		   || (type.name == "ByteProperty" && !type.parameters.empty());
}

bool tagged_list(Reader& reader, net::Hasher& hasher, std::size_t depth, Names names);

// One element of an array, a set or a map: it carries no size of its own.
bool element(Reader& reader, const TypeName& type, net::Hasher& hasher, std::size_t depth, Names names)
{
	if (const auto size = fixed_size(type))
	{
		const auto view = reader.bytes(*size);
		if (view)
		{
			hasher.update(*view);
		}
		return view.has_value();
	}
	if (is_name(type) || type.name == "StrProperty")
	{
		auto text = reader.string();
		if (text)
		{
			hash_text(hasher, std::move(*text), type.name != "StrProperty");
		}
		return text.has_value();
	}
	if (type.name == "StructProperty")
	{
		return tagged_list(reader, hasher, depth + 1, names);
	}
	return false;
}

bool container(
	Reader& reader, const TypeName& type, net::Hasher& hasher, std::size_t depth, Names names, bool any_order)
{
	if (type.name == "ArrayProperty" && type.parameters.size() == 1)
	{
		const auto count = reader.read<std::int32_t>();
		if (!count || *count < 0 || *count > max_count)
		{
			return false;
		}
		hasher.value(static_cast<std::uint64_t>(*count));
		if (!any_order)
		{
			for (std::int32_t i = 0; i < *count; ++i)
			{
				if (!element(reader, type.parameters[0], hasher, depth, names))
				{
					return false;
				}
			}
			return true;
		}
		std::vector<std::uint64_t> elements;
		elements.reserve(static_cast<std::size_t>(*count));
		for (std::int32_t i = 0; i < *count; ++i)
		{
			net::Hasher one;
			if (!element(reader, type.parameters[0], one, depth, names))
			{
				return false;
			}
			elements.push_back(one.digest());
		}
		std::ranges::sort(elements);
		for (const std::uint64_t one : elements)
		{
			hasher.value(one);
		}
		return true;
	}
	const bool map = type.name == "MapProperty" && type.parameters.size() == 2;
	if (!map && !(type.name == "SetProperty" && type.parameters.size() == 1))
	{
		return false;
	}
	const auto removed = reader.read<std::int32_t>();
	if (!removed || *removed < 0 || *removed > max_count)
	{
		return false;
	}
	hasher.value(static_cast<std::uint64_t>(*removed));
	for (std::int32_t i = 0; i < *removed; ++i)
	{
		if (!element(reader, type.parameters[0], hasher, depth, names))
		{
			return false;
		}
	}
	const auto count = reader.read<std::int32_t>();
	if (!count || *count < 0 || *count > max_count)
	{
		return false;
	}
	std::vector<std::uint64_t> entries;
	entries.reserve(static_cast<std::size_t>(*count));
	for (std::int32_t i = 0; i < *count; ++i)
	{
		net::Hasher entry;
		if (!element(reader, type.parameters[0], entry, depth, names)
			|| (map && !element(reader, type.parameters[1], entry, depth, names)))
		{
			return false;
		}
		entries.push_back(entry.digest());
	}
	std::ranges::sort(entries);
	hasher.value(static_cast<std::uint64_t>(entries.size()));
	for (const std::uint64_t entry : entries)
	{
		hasher.value(entry);
	}
	return true;
}

// A value whose size the tag gave: the reader holds exactly it.
bool sized_value(
	Reader& reader, const TypeName& type, net::Hasher& hasher, std::size_t depth, Names names, bool any_order)
{
	if (type.name == "StructProperty" && !native_size(type))
	{
		return tagged_list(reader, hasher, depth + 1, names);
	}
	if (type.name == "ArrayProperty" || type.name == "SetProperty" || type.name == "MapProperty")
	{
		return container(reader, type, hasher, depth, names, any_order);
	}
	if (is_name(type))
	{
		auto text = reader.string();
		if (text)
		{
			hash_text(hasher, std::move(*text), true);
		}
		return text.has_value();
	}
	hasher.update(reader.rest());
	return true;
}

std::uint64_t value_hash(
	std::span<const std::byte> value, const TypeName& type, std::size_t depth, Names names, bool any_order)
{
	if (depth < max_depth)
	{
		Reader reader(value);
		net::Hasher hasher;
		if (sized_value(reader, type, hasher, depth, names, any_order) && reader.at_end())
		{
			return hasher.digest();
		}
	}
	return net::xxh64(value);
}

struct Tag
{
	std::wstring name;
	TypeName type;
	std::int32_t index = 0;
	std::uint8_t flags = 0;
	std::span<const std::byte> value;
};

// One property's tag and its value, or the "None" that ends a list.
bool read_tag(Reader& reader, Tag& tag, bool& none)
{
	auto name = reader.string();
	if (!name)
	{
		return false;
	}
	if (*name == L"None")
	{
		none = true;
		return true;
	}
	tag.name = std::move(*name);
	std::size_t nodes = 0;
	if (!read_type(reader, tag.type, nodes))
	{
		return false;
	}
	const auto size = reader.read<std::int32_t>();
	const auto flags = reader.read<std::uint8_t>();
	if (!size || *size < 0 || !flags)
	{
		return false;
	}
	tag.flags = *flags;
	if ((tag.flags & tag_has_array_index) != 0)
	{
		const auto read = reader.read<std::int32_t>();
		if (!read)
		{
			return false;
		}
		tag.index = *read;
	}
	if ((tag.flags & tag_has_property_guid) != 0 && !reader.bytes(16))
	{
		return false;
	}
	if ((tag.flags & tag_has_extensions) != 0)
	{
		const auto extensions = reader.read<std::uint8_t>();
		if (!extensions || *extensions != 0)
		{
			return false;
		}
	}
	const auto value = reader.bytes(static_cast<std::size_t>(*size));
	if (!value)
	{
		return false;
	}
	tag.value = *value;
	return true;
}

// One tagged property, or the "None" that ends a list.
bool tagged(Reader& reader, net::Hasher& hasher, std::size_t depth, Names names, bool& none)
{
	Tag tag;
	if (!read_tag(reader, tag, none))
	{
		return false;
	}
	if (none || (depth > 0 && is_named(tag.name, names.skipped)))
	{
		return true;
	}
	const bool unordered = is_named(tag.name, names.any_order);
	hash_text(hasher, std::move(tag.name), true);
	hash_type(hasher, tag.type);
	hasher.value(tag.index);
	hasher.value(static_cast<std::uint8_t>((tag.flags & tag_bool_true) != 0 ? 1 : 0));
	hasher.value(value_hash(tag.value, tag.type, depth, names, unordered));
	return true;
}

bool tagged_list(Reader& reader, net::Hasher& hasher, std::size_t depth, Names names)
{
	if (depth >= max_depth)
	{
		return false;
	}
	for (;;)
	{
		bool none = false;
		if (!tagged(reader, hasher, depth, names, none))
		{
			return false;
		}
		if (none)
		{
			return true;
		}
	}
}

} // namespace

std::optional<std::vector<Keyed>> entries(std::span<const std::byte> property,
	std::span<const std::string_view> skipped, std::span<const std::string_view> any_order)
{
	Reader reader(property);
	Tag tag;
	bool none = false;
	if (!read_tag(reader, tag, none) || none || !reader.at_end())
	{
		return std::nullopt;
	}
	const TypeName& type = tag.type;
	const bool map = type.name == "MapProperty" && type.parameters.size() == 2;
	if (!map && !(type.name == "SetProperty" && type.parameters.size() == 1))
	{
		return std::nullopt;
	}
	Reader value(tag.value);
	const auto removed = value.read<std::int32_t>();
	if (!removed || *removed < 0 || *removed > max_count)
	{
		return std::nullopt;
	}
	const Names names{ .skipped = skipped, .any_order = any_order };
	for (std::int32_t i = 0; i < *removed; ++i)
	{
		net::Hasher ignored;
		if (!element(value, type.parameters[0], ignored, 0, names))
		{
			return std::nullopt;
		}
	}
	const auto count = value.read<std::int32_t>();
	if (!count || *count < 0 || *count > max_count)
	{
		return std::nullopt;
	}
	const TypeName& key_type = type.parameters[0];
	std::vector<Keyed> out;
	out.reserve(static_cast<std::size_t>(*count));
	for (std::int32_t i = 0; i < *count; ++i)
	{
		Keyed entry;
		if (is_name(key_type) || key_type.name == "StrProperty")
		{
			auto text = value.string();
			if (!text)
			{
				return std::nullopt;
			}
			if (key_type.name != "StrProperty")
			{
				std::ranges::transform(*text, text->begin(),
					[](wchar_t c)
					{
						return static_cast<wchar_t>(std::towlower(c));
					});
			}
			entry.key = core::text::to_utf8(*text);
		}
		else
		{
			net::Hasher key;
			if (!element(value, key_type, key, 0, names))
			{
				return std::nullopt;
			}
			entry.key = std::format("{:016x}", key.digest());
		}
		if (map)
		{
			net::Hasher hashed;
			if (!element(value, type.parameters[1], hashed, 0, names))
			{
				return std::nullopt;
			}
			entry.value = hashed.digest();
		}
		out.push_back(std::move(entry));
	}
	if (!value.at_end())
	{
		return std::nullopt;
	}
	return out;
}

std::uint64_t canonical_hash(std::span<const std::byte> property, std::span<const std::string_view> skipped,
	std::span<const std::string_view> any_order)
{
	Reader reader(property);
	net::Hasher hasher;
	bool none = false;
	if (tagged(reader, hasher, 0, { .skipped = skipped, .any_order = any_order }, none) && !none && reader.at_end())
	{
		return hasher.digest();
	}
	return net::xxh64(property);
}

} // namespace e33::game::gvas
