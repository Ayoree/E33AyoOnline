#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <utility>
#include <vector>

// Build synthetic GVAS saves for reader tests.
namespace e33::tests
{

class GvasBuilder
{
public:
	// One node of a property's type name, depth first: the name and the count of its parameters.
	using TypeNode = std::pair<std::string, std::int32_t>;

	static constexpr std::uint8_t flag_array_index = 0x01;
	static constexpr std::uint8_t flag_guid = 0x02;
	static constexpr std::uint8_t flag_extensions = 0x04;
	static constexpr std::uint8_t flag_bool_true = 0x10;

	explicit GvasBuilder(std::string class_path = "/Game/Save/Test.Test_C")
	{
		raw("GVAS");
		i32(3);
		i32(522);
		i32(1012);
		u16(5);
		u16(4);
		u16(4);
		u32(0x80010AE2);
		string("++streams+Test-release");
		i32(3);
		i32(1);
		for (int i = 0; i < 16; ++i)
		{
			u8(static_cast<std::uint8_t>(i));
		}
		i32(7);
		string(class_path);
		u8(0); // the serialization control
	}

	GvasBuilder& property(const std::string& name, const std::vector<TypeNode>& type, std::span<const std::byte> value,
		std::uint8_t flags = 0, std::int32_t array_index = 0)
	{
		string(name);
		for (const auto& [node, parameters] : type)
		{
			string(node);
			i32(parameters);
		}
		i32(static_cast<std::int32_t>(value.size()));
		u8(flags);
		if ((flags & flag_array_index) != 0)
		{
			i32(array_index);
		}
		if ((flags & flag_guid) != 0)
		{
			for (int i = 0; i < 16; ++i)
			{
				u8(0xAB);
			}
		}
		if ((flags & flag_extensions) != 0)
		{
			u8(0);
		}
		m_out.insert(m_out.end(), value.begin(), value.end());
		return *this;
	}

	GvasBuilder& int_property(const std::string& name, std::int32_t value)
	{
		std::array<std::byte, 4> bytes{};
		std::memcpy(bytes.data(), &value, 4);
		return property(name, { { "IntProperty", 0 } }, bytes);
	}

	GvasBuilder& bool_property(const std::string& name, bool value)
	{
		return property(name, { { "BoolProperty", 0 } }, {}, value ? flag_bool_true : 0);
	}

	GvasBuilder& name_property(const std::string& name, const std::string& value)
	{
		return property(name, { { "NameProperty", 0 } }, fstring(value));
	}

	// A map of names to ints, its entries as given
	GvasBuilder& map_property(const std::string& name, const std::vector<std::pair<std::string, std::int32_t>>& entries)
	{
		std::vector<std::byte> value(8, std::byte{ 0 });
		const auto count = static_cast<std::int32_t>(entries.size());
		std::memcpy(value.data() + 4, &count, 4);
		for (const auto& [key, number] : entries)
		{
			const std::vector<std::byte> text = fstring(key);
			value.insert(value.end(), text.begin(), text.end());
			const auto at = value.size();
			value.resize(at + 4);
			std::memcpy(value.data() + at, &number, 4);
		}
		return property(name, { { "MapProperty", 2 }, { "NameProperty", 0 }, { "IntProperty", 0 } }, value);
	}

	GvasBuilder& guid_struct(const std::string& name)
	{
		std::array<std::byte, 16> guid{};
		return property(name, { { "StructProperty", 1 }, { "Guid", 1 }, { "/Script/CoreUObject", 0 } }, guid, 0x08);
	}

	[[nodiscard]] std::vector<std::byte> finish()
	{
		string("None");
		i32(0);
		return m_out;
	}

	[[nodiscard]] static std::vector<std::byte> fstring(const std::string& text)
	{
		std::vector<std::byte> out(4);
		const auto length = static_cast<std::int32_t>(text.size() + 1);
		std::memcpy(out.data(), &length, 4);
		for (const char c : text)
		{
			out.push_back(static_cast<std::byte>(c));
		}
		out.push_back(std::byte{ 0 });
		return out;
	}

	void raw(std::string_view text)
	{
		for (const char c : text)
		{
			m_out.push_back(static_cast<std::byte>(c));
		}
	}
	void u8(std::uint8_t v)
	{
		m_out.push_back(static_cast<std::byte>(v));
	}
	void u16(std::uint16_t v)
	{
		append(&v, 2);
	}
	void u32(std::uint32_t v)
	{
		append(&v, 4);
	}
	void i32(std::int32_t v)
	{
		append(&v, 4);
	}
	void string(const std::string& text)
	{
		const std::vector<std::byte> bytes = fstring(text);
		m_out.insert(m_out.end(), bytes.begin(), bytes.end());
	}

private:
	void append(const void* data, std::size_t size)
	{
		const auto at = m_out.size();
		m_out.resize(at + size);
		std::memcpy(m_out.data() + at, data, size);
	}

	std::vector<std::byte> m_out;
};

} // namespace e33::tests
