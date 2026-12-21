#pragma once

#include <e33/ue/call.hpp>
#include <e33/ue/fname.hpp>
#include <e33/ue/layout.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <vector>

namespace e33::tests
{

// Builds a tiny UObject world in memory, laid out exactly like UE 5.4.4 per layout.hpp, so the real ue layer
// reads it. Hand its pool() and array() to names::init / objects::init, then call the layer's functions.
class SyntheticUe
{
public:
	SyntheticUe()
	{
		m_pool = alloc(0x100);
		m_name_block = alloc(0x10000);
		put_ptr(m_pool, ue::layout::name_pool::blocks, m_name_block);
		name(L"None"); // index 0, as in the engine's pool

		m_array = alloc(0x100);
		m_chunk = alloc(0x10000 /* room for many items */);
		put_ptr(m_array, ue::layout::object_array::chunks, &m_chunk_table);
		m_chunk_table = m_chunk;
		put<std::int32_t>(m_array, ue::layout::object_array::num_chunks, 1);

		// Meta classes: the class of a UClass is "Class"; the class of a UFunction is "Function".
		m_class_meta = raw_object(L"Class");
		put_ptr(m_class_meta, ue::layout::uobject::class_private, m_class_meta); // class of Class is Class
		m_function_meta = raw_object(L"Function");
		put_ptr(m_function_meta, ue::layout::uobject::class_private, m_class_meta);
		m_package_meta = raw_object(L"Package");
		put_ptr(m_package_meta, ue::layout::uobject::class_private, m_class_meta);
	}

	SyntheticUe(const SyntheticUe&) = delete;
	SyntheticUe& operator=(const SyntheticUe&) = delete;

	[[nodiscard]] void* pool() noexcept
	{
		return m_pool;
	}
	[[nodiscard]] void* array() noexcept
	{
		return m_array;
	}

	ue::FName name(std::wstring_view text, std::int32_t number = 0)
	{
		const auto existing = m_names.find(std::wstring(text));
		if (existing != m_names.end())
		{
			return { existing->second, number };
		}
		const std::int32_t id = static_cast<std::int32_t>(m_name_cursor / 2);
		const std::uint16_t header = static_cast<std::uint16_t>((text.size() << 6) | 1); // wide
		std::memcpy(m_name_block + m_name_cursor, &header, 2);
		for (std::size_t i = 0; i < text.size(); ++i)
		{
			const auto wide = static_cast<std::uint16_t>(text[i]);
			std::memcpy(m_name_block + m_name_cursor + 2 + i * 2, &wide, 2);
		}
		m_name_cursor += 2 + text.size() * 2;
		m_name_cursor = (m_name_cursor + 1) & ~std::size_t{ 1 };
		m_names.emplace(std::wstring(text), id);
		return { id, number };
	}

	ue::UObject* package(std::wstring_view path)
	{
		std::byte* object = raw_object(path);
		put_ptr(object, ue::layout::uobject::class_private, m_package_meta);
		return reinterpret_cast<ue::UObject*>(object);
	}

	ue::UClass* make_class(std::wstring_view name_text, ue::UObject* outer, ue::UClass* super = nullptr)
	{
		std::byte* object = raw_object(name_text);
		put_ptr(object, ue::layout::uobject::class_private, m_class_meta);
		put_ptr(object, ue::layout::uobject::outer_private, outer);
		put_ptr(object, ue::layout::ustruct::super_struct, super);
		return reinterpret_cast<ue::UClass*>(object);
	}

	ue::UObject* make_function(
		ue::UClass* owner, std::wstring_view name_text, std::uint32_t flags = 0, std::uint16_t parms_size = 0)
	{
		std::byte* function = raw_object(name_text);
		put_ptr(function, ue::layout::uobject::class_private, m_function_meta);
		put_ptr(function, ue::layout::uobject::outer_private, owner);
		put<std::uint32_t>(function, ue::layout::ufunction::function_flags, flags);
		put<std::uint16_t>(function, ue::layout::ufunction::parms_size, parms_size);
		put<std::uint16_t>(function, ue::layout::ufunction::return_value_offset, 0xFFFF);
		// Append to the owner's Children list
		append_field(
			reinterpret_cast<std::byte*>(owner), ue::layout::ustruct::children, function, ue::layout::ufield::next);
		return reinterpret_cast<ue::UObject*>(function);
	}

	// Adds an FProperty to a struct's ChildProperties list (owner is a class or a function).
	void add_property(void* owner_struct, std::wstring_view name_text, std::wstring_view property_class,
		std::uint32_t offset, std::int32_t element_size, std::uint64_t flags = 0, std::uint8_t bool_mask = 0,
		ue::UObject* inner = nullptr)
	{
		std::byte* field = alloc(0x80);
		put_ptr(field, ue::layout::ffield::class_private, field_class(property_class));
		put_name(field, ue::layout::ffield::name_private, name(name_text));
		put<std::int32_t>(field, ue::layout::fproperty::array_dim, 1);
		put<std::int32_t>(field, ue::layout::fproperty::element_size, element_size);
		put<std::uint64_t>(field, ue::layout::fproperty::property_flags, flags);
		put<std::int32_t>(field, ue::layout::fproperty::offset_internal, static_cast<std::int32_t>(offset));
		if (property_class == L"BoolProperty")
		{
			put_bool_masks(field, bool_mask);
		}
		if (inner != nullptr)
		{
			put_ptr(field, ue::layout::fstruct_property::inner_struct, inner);
		}
		append_field(static_cast<std::byte*>(owner_struct), ue::layout::ustruct::child_properties, field,
			ue::layout::ffield::next);
	}

	// An FProperty in no struct's list: a map's key or value.
	void* make_property(
		std::wstring_view property_class, std::uint32_t offset, std::int32_t element_size, ue::UObject* inner = nullptr)
	{
		std::byte* field = alloc(0x80);
		put_ptr(field, ue::layout::ffield::class_private, field_class(property_class));
		put<std::int32_t>(field, ue::layout::fproperty::array_dim, 1);
		put<std::int32_t>(field, ue::layout::fproperty::element_size, element_size);
		put<std::int32_t>(field, ue::layout::fproperty::offset_internal, static_cast<std::int32_t>(offset));
		if (property_class == L"BoolProperty")
		{
			put_bool_masks(field, 0xFF);
		}
		if (inner != nullptr)
		{
			put_ptr(field, ue::layout::fstruct_property::inner_struct, inner);
		}
		return field;
	}

	// An ArrayProperty in a struct's list, its element an FProperty from make_property.
	void add_array_property(
		void* owner_struct, std::wstring_view name_text, std::uint32_t offset, void* inner, std::uint64_t flags = 0)
	{
		std::byte* field = alloc(0x80);
		put_ptr(field, ue::layout::ffield::class_private, field_class(L"ArrayProperty"));
		put_name(field, ue::layout::ffield::name_private, name(name_text));
		put<std::int32_t>(field, ue::layout::fproperty::array_dim, 1);
		put<std::int32_t>(field, ue::layout::fproperty::element_size, 0x10); // a TArray's header
		put<std::uint64_t>(field, ue::layout::fproperty::property_flags, flags);
		put<std::int32_t>(field, ue::layout::fproperty::offset_internal, static_cast<std::int32_t>(offset));
		put_ptr(field, ue::layout::farray_property::inner, inner);
		append_field(static_cast<std::byte*>(owner_struct), ue::layout::ustruct::child_properties, field,
			ue::layout::ffield::next);
	}

	// A MapProperty in a struct's list, with its key and value and the FScriptMapLayout the engine gave it.
	void* add_map_property(void* owner_struct, std::wstring_view name_text, std::uint32_t offset, void* key,
		void* value, std::int32_t value_offset, std::int32_t element_size, std::uint8_t map_flags = 0,
		std::uint64_t flags = 0)
	{
		std::byte* field = alloc(0xA0);
		put_ptr(field, ue::layout::ffield::class_private, field_class(L"MapProperty"));
		put_name(field, ue::layout::ffield::name_private, name(name_text));
		put<std::int32_t>(field, ue::layout::fproperty::array_dim, 1);
		put<std::int32_t>(field, ue::layout::fproperty::element_size, ue::layout::script_map::size);
		put<std::uint64_t>(field, ue::layout::fproperty::property_flags, flags);
		put<std::int32_t>(field, ue::layout::fproperty::offset_internal, static_cast<std::int32_t>(offset));
		put_ptr(field, ue::layout::fmap_property::key, key);
		put_ptr(field, ue::layout::fmap_property::value, value);
		put<std::int32_t>(field, ue::layout::fmap_property::value_offset, value_offset);
		put<std::int32_t>(field, ue::layout::fmap_property::element_size, element_size);
		put<std::uint8_t>(field, ue::layout::fmap_property::map_flags, map_flags);
		append_field(static_cast<std::byte*>(owner_struct), ue::layout::ustruct::child_properties, field,
			ue::layout::ffield::next);
		return field;
	}

	void set_return_offset(ue::UObject* function, std::uint16_t offset)
	{
		put<std::uint16_t>(reinterpret_cast<std::byte*>(function), ue::layout::ufunction::return_value_offset, offset);
	}

	// An instance object of `klass`, for reading and writing its properties; in `outer` when given (a package for an
	// asset).
	ue::UObject* instance(ue::UClass* klass, std::wstring_view name_text, ue::UObject* outer = nullptr)
	{
		std::byte* object = raw_object(name_text);
		put_ptr(object, ue::layout::uobject::class_private, klass);
		put_ptr(object, ue::layout::uobject::outer_private, outer);
		return reinterpret_cast<ue::UObject*>(object);
	}

	void set_name(ue::UObject* object, ue::FName name_value)
	{
		put_name(object, ue::layout::uobject::name_private, name_value);
	}

	// Marks an object as garbage, as the engine does when it is pending destruction.
	void mark_garbage(ue::UObject* object)
	{
		auto* bytes = reinterpret_cast<std::byte*>(object);
		std::uint32_t flags = 0;
		std::memcpy(&flags, bytes + ue::layout::uobject::object_flags, sizeof(flags));
		flags |= ue::layout::object_flag_garbage;
		std::memcpy(bytes + ue::layout::uobject::object_flags, &flags, sizeof(flags));
	}

	void add_flags(ue::UObject* object, std::uint32_t added)
	{
		auto* bytes = reinterpret_cast<std::byte*>(object);
		std::uint32_t flags = 0;
		std::memcpy(&flags, bytes + ue::layout::uobject::object_flags, sizeof(flags));
		flags |= added;
		std::memcpy(bytes + ue::layout::uobject::object_flags, &flags, sizeof(flags));
	}

	// Sets EInternalObjectFlags on an object's array item, as the collector marks it.
	void add_item_flags(ue::UObject* object, std::int32_t added)
	{
		std::int32_t index = 0;
		std::memcpy(&index, reinterpret_cast<std::byte*>(object) + ue::layout::uobject::internal_index, sizeof(index));
		std::byte* item = m_chunk + static_cast<std::size_t>(index) * ue::layout::object_item::size;
		std::int32_t flags = 0;
		std::memcpy(&flags, item + ue::layout::object_item::flags, sizeof(flags));
		flags |= added;
		std::memcpy(item + ue::layout::object_item::flags, &flags, sizeof(flags));
	}

	// Clears an array slot, as the engine does after collecting an object.
	void clear_slot(std::int32_t index)
	{
		std::byte* item = m_chunk + static_cast<std::size_t>(index) * ue::layout::object_item::size;
		void* null = nullptr;
		std::memcpy(item + ue::layout::object_item::object, &null, sizeof(null));
	}

	void bump_serial(std::int32_t index)
	{
		std::byte* item = m_chunk + static_cast<std::size_t>(index) * ue::layout::object_item::size;
		std::int32_t serial = 0;
		std::memcpy(&serial, item + ue::layout::object_item::serial_number, sizeof(serial));
		serial += 1;
		std::memcpy(item + ue::layout::object_item::serial_number, &serial, sizeof(serial));
	}

	// An array item's serial number, 0 until a weak reference first names the object.
	[[nodiscard]] std::int32_t serial(std::int32_t index) const
	{
		const std::byte* item = m_chunk + static_cast<std::size_t>(index) * ue::layout::object_item::size;
		std::int32_t serial = 0;
		std::memcpy(&serial, item + ue::layout::object_item::serial_number, sizeof(serial));
		return serial;
	}

private:
	std::byte* alloc(std::size_t size)
	{
		m_arena.emplace_back(size, std::byte{ 0 });
		return m_arena.back().data();
	}

	template<typename T> void put(void* base, std::uint32_t offset, const T& value)
	{
		std::memcpy(static_cast<std::byte*>(base) + offset, &value, sizeof(T));
	}

	void put_ptr(void* base, std::uint32_t offset, const void* value)
	{
		std::memcpy(static_cast<std::byte*>(base) + offset, &value, sizeof(value));
	}

	// As the engine gives a bool: a native one (its field the whole byte) sets 1, a bit field its bit
	void put_bool_masks(void* field, std::uint8_t field_mask)
	{
		put<std::uint8_t>(field, ue::layout::fbool_property::field_mask, field_mask);
		put<std::uint8_t>(field, ue::layout::fbool_property::byte_mask, field_mask == 0xFF ? 1 : field_mask);
	}

	void put_name(void* base, std::uint32_t offset, ue::FName name_value)
	{
		put<std::int32_t>(base, offset + ue::layout::fname::comparison_index, name_value.comparison_index);
		put<std::int32_t>(base, offset + ue::layout::fname::number, name_value.number);
	}

	// A bare UObject blob registered in the array, with its name set.
	std::byte* raw_object(std::wstring_view name_text)
	{
		std::byte* object = alloc(0x200);
		const std::int32_t index = m_count;
		put<std::int32_t>(object, ue::layout::uobject::internal_index, index);
		put_name(object, ue::layout::uobject::name_private, name(name_text));

		std::byte* item = m_chunk + static_cast<std::size_t>(index) * ue::layout::object_item::size;
		put_ptr(item, ue::layout::object_item::object, object);
		++m_count;
		put<std::int32_t>(m_array, ue::layout::object_array::num_elements, m_count);
		return object;
	}

	std::byte* field_class(std::wstring_view property_class)
	{
		const auto existing = m_field_classes.find(std::wstring(property_class));
		if (existing != m_field_classes.end())
		{
			return existing->second;
		}
		std::byte* fc = alloc(0x20);
		put_name(fc, ue::layout::ffield_class::name, name(property_class));
		m_field_classes.emplace(std::wstring(property_class), fc);
		return fc;
	}

	void append_field(std::byte* owner, std::uint32_t head_offset, void* field, std::uint32_t next_offset)
	{
		void* head = nullptr;
		std::memcpy(&head, owner + head_offset, sizeof(head));
		if (head == nullptr)
		{
			put_ptr(owner, head_offset, field);
			return;
		}
		std::byte* current = static_cast<std::byte*>(head);
		for (;;)
		{
			void* next = nullptr;
			std::memcpy(&next, current + next_offset, sizeof(next));
			if (next == nullptr)
			{
				break;
			}
			current = static_cast<std::byte*>(next);
		}
		put_ptr(current, next_offset, field);
	}

	std::deque<std::vector<std::byte>> m_arena;
	std::byte* m_pool = nullptr;
	std::byte* m_name_block = nullptr;
	std::size_t m_name_cursor = 0;
	std::byte* m_array = nullptr;
	std::byte* m_chunk = nullptr;
	void* m_chunk_table = nullptr;
	std::int32_t m_count = 0;
	std::byte* m_class_meta = nullptr;
	std::byte* m_function_meta = nullptr;
	std::byte* m_package_meta = nullptr;
	std::map<std::wstring, std::int32_t> m_names;
	std::map<std::wstring, std::byte*> m_field_classes;
};

} // namespace e33::tests
