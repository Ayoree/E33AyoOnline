#pragma once

#include <e33/ue/fname.hpp>
#include <e33/ue/reflection.hpp>

#include <e33/core/pe.hpp>
#include <e33/core/sig.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <utility>
#include <vector>

// A reflected TMap: its pairs are read in place, and added through the engine's own map code, which hashes the key and
// grows the map as the engine does. Its keys are found by their bytes.
namespace e33::ue::maps
{

using core::sig::make;
using core::sig::Need;

// An FGuid key, four uint32s
inline constexpr TypeSpec guid_key{ TypeKind::structure, 16, false, L"Guid" };
// A one-byte enum key: a ByteProperty with its enum, or an EnumProperty over a byte
inline constexpr TypeSpec byte_enum_key{ TypeKind::enumeration, 1, false, {} };

// void UBlueprintMapLibrary::GenericMap_Add(const void* TargetMap, const FMapProperty*, const void* KeyPtr,
// const void* ValuePtr): adds the pair, or replaces the value of a key already there
inline constexpr core::sig::Signature generic_map_add
	= make("ue.generic_map_add", "48 85 C9 0F 84 ?? ?? ?? ?? 48 89 7C 24 20 55 48 8D 6C 24 80", Need::optional);

// Resolves the engine's map function. An error names what is missing; add() then refuses.
[[nodiscard]] std::expected<void, std::string> install(const core::sig::Report& report, const core::pe::Image& image);
[[nodiscard]] bool is_ready() noexcept;

// One MapProperty, checked once against the key and value types its caller lays out. Game thread only: the engine
// changes its maps there.
class Map
{
public:
	// `property` must be a MapProperty with keys of `key`'s type and values of `value`'s type. Equal keys must have
	// equal bytes: a name, an integer, an enum or a GUID.
	[[nodiscard]] static std::expected<Map, std::string> of(
		const reflection::Property& property, const TypeSpec& key, const TypeSpec& value);
	// A map with FName keys.
	[[nodiscard]] static std::expected<Map, std::string> of(
		const reflection::Property& property, const TypeSpec& value);
	template<typename V> [[nodiscard]] static std::expected<Map, std::string> of(const reflection::Property& property)
	{
		return of(property, type_spec<V>());
	}
	template<typename K, typename V>
	[[nodiscard]] static std::expected<Map, std::string> of(const reflection::Property& property)
	{
		return of(property, type_spec<K>(), type_spec<V>());
	}
	// The map with the key and value types its property declares, for a caller that walks them itself (ue::values).
	// Its keys are found only where of() would take them; find() gives null for any other key (a struct with padding,
	// which the engine hashes field by field).
	[[nodiscard]] static std::expected<Map, std::string> declared(const reflection::Property& property);

	// The value of `key` (laid out as the key property) in the map of `container` (the object or struct holding the
	// property), in place; null when the key is not there, is not the key's size or cannot be found by its bytes.
	[[nodiscard]] void* find(const void* container, std::span<const std::byte> key) const;
	// The same for a map with FName keys; null for any other.
	[[nodiscard]] void* find(const void* container, FName key) const;
	// Every pair in the map of `container`, in its slots' order: the key's bytes and the value, in place.
	[[nodiscard]] std::vector<std::pair<std::span<const std::byte>, void*>> entries(const void* container) const;
	// The same for a map with FName keys; empty for any other.
	[[nodiscard]] std::vector<std::pair<FName, void*>> pairs(const void* container) const;
	// Adds the pair, or replaces its value; `key` and `value` are laid out as the key and value properties. The engine
	// copies them, so a value holding engine memory (an array) stays the caller's to free. False without the engine's
	// function, or with a key not the key's size.
	bool add(void* container, std::span<const std::byte> key, const void* value) const;
	// The same for a map with FName keys; false for any other.
	bool add(void* container, FName key, const void* value) const;
	[[nodiscard]] std::int32_t count(const void* container) const;

	// The key and value properties, for the members of a struct key or value.
	[[nodiscard]] const reflection::Property& key() const noexcept
	{
		return m_key;
	}
	[[nodiscard]] const reflection::Property& value() const noexcept
	{
		return m_value;
	}

private:
	Map(reflection::Property property, reflection::Property key, reflection::Property value, bool found_by_bytes,
		std::int32_t value_offset, std::int32_t element_size);

	[[nodiscard]] const std::byte* map_of(const void* container) const noexcept;
	// Calls `visit(key, value)` for each allocated pair until it returns true; that pair's value, or null.
	template<typename Visit> void* walk(const void* container, Visit&& visit) const;

	reflection::Property m_property;
	reflection::Property m_key;
	reflection::Property m_value;
	bool m_found_by_bytes = false;
	bool m_name_keys = false;
	std::int32_t m_key_size = 0;
	std::int32_t m_value_offset = 0;
	std::int32_t m_element_size = 0;
};

namespace detail
{
using AddFn = void(__fastcall*)(const void* map, const void* property, const void* key, const void* value);
// The engine's function in place of the one install() resolves; for tests.
void set_add(AddFn add) noexcept;
} // namespace detail

} // namespace e33::ue::maps
