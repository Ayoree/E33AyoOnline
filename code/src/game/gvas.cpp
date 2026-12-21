#include "gvas.hpp"

#include <e33/core/text.hpp>

#include <cstring>
#include <optional>

namespace e33::game::gvas
{

namespace
{

constexpr std::uint32_t magic = 0x53415647; // "GVAS"
constexpr std::int32_t file_version_ue5 = 3; // the save header carries the UE5 package version from here on
// EUnrealEngineObjectUE5Version: a control byte before an object's properties
constexpr std::int32_t ue5_overridable_serialization = 1011;
constexpr std::size_t max_type_nodes = 64;

// EPropertyTagFlags
constexpr std::uint8_t tag_has_array_index = 0x01;
constexpr std::uint8_t tag_has_property_guid = 0x02;
constexpr std::uint8_t tag_has_extensions = 0x04;
// EClassSerializationControlExtension
constexpr std::uint8_t control_overridable_information = 0x02;

class Cursor
{
public:
	explicit Cursor(std::span<const std::byte> data) noexcept : m_data(data)
	{}

	[[nodiscard]] std::size_t at() const noexcept
	{
		return m_at;
	}

	template<typename T> [[nodiscard]] std::optional<T> read() noexcept
	{
		if (m_data.size() - m_at < sizeof(T))
		{
			return std::nullopt;
		}
		T value;
		std::memcpy(&value, m_data.data() + m_at, sizeof(T));
		m_at += sizeof(T);
		return value;
	}

	[[nodiscard]] bool skip(std::size_t count) noexcept
	{
		if (m_data.size() - m_at < count)
		{
			return false;
		}
		m_at += count;
		return true;
	}

	[[nodiscard]] std::optional<std::span<const std::byte>> bytes(std::size_t count) noexcept
	{
		if (m_data.size() - m_at < count)
		{
			return std::nullopt;
		}
		const auto view = m_data.subspan(m_at, count);
		m_at += count;
		return view;
	}

	// An FString: a length counting the terminator, positive for 8-bit characters, negative for UTF-16.
	[[nodiscard]] std::optional<std::string> string() noexcept
	{
		const auto length = read<std::int32_t>();
		if (!length)
		{
			return std::nullopt;
		}
		if (*length == 0)
		{
			return std::string();
		}
		if (*length > 0)
		{
			const auto count = static_cast<std::size_t>(*length);
			const auto text = count <= max_string + 1 ? bytes(count) : std::nullopt;
			if (!text || text->back() != std::byte{ 0 })
			{
				return std::nullopt;
			}
			return std::string(reinterpret_cast<const char*>(text->data()), count - 1);
		}
		if (*length < -static_cast<std::int32_t>(max_string + 1))
		{
			return std::nullopt;
		}
		const auto count = static_cast<std::size_t>(-*length);
		const auto text = bytes(count * 2);
		if (!text)
		{
			return std::nullopt;
		}
		std::wstring wide(count, L'\0');
		std::memcpy(wide.data(), text->data(), count * 2);
		if (wide.back() != L'\0')
		{
			return std::nullopt;
		}
		wide.pop_back();
		return core::text::to_utf8(wide);
	}

private:
	std::span<const std::byte> m_data;
	std::size_t m_at = 0;
};

// FPropertyTypeName: a tree of names written depth first, each with the count of its parameters.
bool read_type_name(Cursor& cursor, std::size_t& nodes, TypeName& out)
{
	if (++nodes > max_type_nodes)
	{
		return false;
	}
	auto name = cursor.string();
	const auto parameters = cursor.read<std::int32_t>();
	if (!name || !parameters || *parameters < 0 || *parameters > static_cast<std::int32_t>(max_type_nodes))
	{
		return false;
	}
	out.name = std::move(*name);
	out.parameters.resize(static_cast<std::size_t>(*parameters));
	for (TypeName& parameter : out.parameters)
	{
		if (!read_type_name(cursor, nodes, parameter))
		{
			return false;
		}
	}
	return true;
}

std::expected<Header, std::string> read_header(Cursor& cursor)
{
	Header header;
	const auto found = cursor.read<std::uint32_t>();
	if (!found || *found != magic)
	{
		return std::unexpected("not a GVAS file");
	}
	const auto file_version = cursor.read<std::int32_t>();
	const auto ue4_version = cursor.read<std::int32_t>();
	if (!file_version || !ue4_version)
	{
		return std::unexpected("the header is cut short");
	}
	header.file_version = *file_version;
	header.ue4_version = *ue4_version;
	if (header.file_version >= file_version_ue5)
	{
		const auto ue5_version = cursor.read<std::int32_t>();
		if (!ue5_version)
		{
			return std::unexpected("the header is cut short");
		}
		header.ue5_version = *ue5_version;
	}
	const auto major = cursor.read<std::uint16_t>();
	const auto minor = cursor.read<std::uint16_t>();
	const auto patch = cursor.read<std::uint16_t>();
	const auto changelist = cursor.read<std::uint32_t>();
	auto branch = cursor.string();
	const auto format = cursor.read<std::int32_t>();
	const auto count = cursor.read<std::int32_t>();
	if (!major || !minor || !patch || !changelist || !branch || !format || !count || *count < 0
		|| *count > static_cast<std::int32_t>(max_properties))
	{
		return std::unexpected("the engine version or the custom versions are malformed");
	}
	header.engine_major = *major;
	header.engine_minor = *minor;
	header.engine_patch = *patch;
	header.engine_changelist = *changelist;
	header.engine_branch = std::move(*branch);
	header.custom_version_format = *format;
	const auto versions = cursor.bytes(static_cast<std::size_t>(*count) * 20);
	auto class_path = cursor.string();
	if (!versions || !class_path)
	{
		return std::unexpected("the custom versions or the class path are malformed");
	}
	header.custom_versions.assign(versions->begin(), versions->end());
	header.class_path = std::move(*class_path);
	return header;
}

} // namespace

std::expected<File, std::string> read(std::span<const std::byte> data)
{
	Cursor cursor(data);
	auto header = read_header(cursor);
	if (!header)
	{
		return std::unexpected(header.error());
	}
	File file;
	file.header = std::move(*header);

	if (file.header.ue5_version >= ue5_overridable_serialization)
	{
		const auto control = cursor.read<std::uint8_t>();
		if (!control || ((*control & control_overridable_information) != 0 && !cursor.skip(1)))
		{
			return std::unexpected("the serialization control is cut short");
		}
	}

	while (true)
	{
		const std::size_t begin = cursor.at();
		auto name = cursor.string();
		if (!name)
		{
			return std::unexpected("a property name is malformed");
		}
		if (*name == "None")
		{
			return file;
		}
		if (file.properties.size() == max_properties)
		{
			return std::unexpected("too many properties");
		}
		Property property;
		property.name = std::move(*name);
		std::size_t nodes = 0;
		if (!read_type_name(cursor, nodes, property.type_name))
		{
			return std::unexpected("the type of " + property.name + " is malformed");
		}
		property.type = property.type_name.name;
		const auto size = cursor.read<std::int32_t>();
		const auto flags = cursor.read<std::uint8_t>();
		if (!size || *size < 0 || !flags)
		{
			return std::unexpected("the tag of " + property.name + " is malformed");
		}
		if (((*flags & tag_has_array_index) != 0 && !cursor.skip(4))
			|| ((*flags & tag_has_property_guid) != 0 && !cursor.skip(16)))
		{
			return std::unexpected("the tag of " + property.name + " is cut short");
		}
		if ((*flags & tag_has_extensions) != 0)
		{
			const auto extensions = cursor.read<std::uint8_t>();
			if (!extensions || *extensions != 0)
			{
				return std::unexpected("the tag of " + property.name + " has extensions this reader does not know");
			}
		}
		property.value = cursor.at();
		if (!cursor.skip(static_cast<std::size_t>(*size)))
		{
			return std::unexpected("the value of " + property.name + " runs past the end");
		}
		property.begin = begin;
		property.end = cursor.at();
		file.properties.push_back(std::move(property));
	}
}

std::optional<std::string> string_value(std::span<const std::byte> data, const Property& property)
{
	if (property.value > property.end || property.end > data.size())
	{
		return std::nullopt;
	}
	Cursor cursor(data.subspan(property.value, property.end - property.value));
	return cursor.string();
}

} // namespace e33::game::gvas
