#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

// Read the GVAS header and locate each top-level property without decoding its value.
namespace e33::game::gvas
{

inline constexpr std::size_t max_string = 1024;
inline constexpr std::size_t max_properties = 4096;

struct Header
{
	std::int32_t file_version = 0;
	std::int32_t ue4_version = 0;
	std::int32_t ue5_version = 0;
	std::uint16_t engine_major = 0;
	std::uint16_t engine_minor = 0;
	std::uint16_t engine_patch = 0;
	std::uint32_t engine_changelist = 0;
	std::string engine_branch;
	std::int32_t custom_version_format = 0;
	std::vector<std::byte> custom_versions; // the entries as stored: a GUID and a version each
	std::string class_path;

	friend bool operator==(const Header&, const Header&) = default;
};

// A property's type as the tag writes it: a name and its parameters, such as a map's key and value types or a
// struct's name.
struct TypeName
{
	std::string name;
	std::vector<TypeName> parameters;
};

// One top-level property: its tag and value occupy [begin, end) of the file.
struct Property
{
	std::string name;
	std::string type; // the outer type: "MapProperty", "IntProperty", ...
	TypeName type_name;
	std::size_t begin = 0;
	std::size_t value = 0; // where the value starts
	std::size_t end = 0;
};

struct File
{
	Header header;
	std::vector<Property> properties;
};

// Every length is checked against the data; nothing is trusted.
[[nodiscard]] std::expected<File, std::string> read(std::span<const std::byte> data);

// The value of a string or name property of `data`.
[[nodiscard]] std::optional<std::string> string_value(std::span<const std::byte> data, const Property& property);

} // namespace e33::game::gvas
