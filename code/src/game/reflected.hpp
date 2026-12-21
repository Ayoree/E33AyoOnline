#pragma once

#include <e33/ue/fname.hpp>
#include <e33/ue/frame.hpp>
#include <e33/ue/memory.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// Cached UFunction calls and properties of the game's objects, by the object's class, for the adapters. A missing
// function or property is warned about once. Game thread only.
namespace e33::game
{

class Reflected
{
public:
	[[nodiscard]] ue::Frame* frame(const ue::UObject* object, std::wstring_view function);
	[[nodiscard]] ue::Frame* static_frame(std::wstring_view klass, std::wstring_view function);
	[[nodiscard]] const ue::reflection::Property* field(const ue::UObject* object, std::wstring_view name);

	template<typename T> [[nodiscard]] std::optional<T> read(const ue::UObject* object, std::wstring_view name)
	{
		const ue::reflection::Property* property = field(object, name);
		if (property == nullptr || property->element_size != static_cast<std::int32_t>(sizeof(T)))
		{
			return std::nullopt;
		}
		T value;
		std::memcpy(&value, reinterpret_cast<const std::byte*>(object) + property->offset, sizeof(T));
		return value;
	}
	template<typename T> bool write(ue::UObject* object, std::wstring_view name, const T& value)
	{
		const ue::reflection::Property* property = field(object, name);
		if (property == nullptr || property->element_size != static_cast<std::int32_t>(sizeof(T)))
		{
			return false;
		}
		std::memcpy(reinterpret_cast<std::byte*>(object) + property->offset, &value, sizeof(T));
		return true;
	}
	[[nodiscard]] std::optional<bool> read_bool(const ue::UObject* object, std::wstring_view name);
	bool write_bool(ue::UObject* object, std::wstring_view name, bool value);
	// Calls a function that takes nothing and reads its bool output; nullopt when the call fails.
	[[nodiscard]] std::optional<bool> call_bool(
		ue::UObject* object, std::wstring_view function, std::wstring_view out = L"ReturnValue");
	// Null for none, or one being destroyed.
	[[nodiscard]] ue::UObject* object_field(const ue::UObject* object, std::wstring_view name);
	// A TArray of objects; empty for none.
	[[nodiscard]] std::vector<ue::UObject*> objects_field(const ue::UObject* object, std::wstring_view name);
	// The text as an FName, through KismetStringLibrary::Conv_StringToName.
	[[nodiscard]] std::optional<ue::FName> name(const std::wstring& text);
	// An FText's display string in the game's language, through KismetTextLibrary::Conv_TextToString.
	[[nodiscard]] std::optional<std::string> text(const ue::TextHeader& text);
	// A class by its object path, loaded through KismetSystemLibrary's LoadClassAsset_Blocking when it is not in
	// memory; null when it cannot be.
	[[nodiscard]] ue::UClass* load_class(const std::wstring& path);
	// An FName the game itself spells this way, for name() to give back.
	void remember_name(const std::wstring& text, ue::FName name)
	{
		m_names.emplace(text, name);
	}

private:
	// A class's packed weak reference and a member's name; looked up by a view, so a cached read allocates nothing
	struct Key
	{
		std::uint64_t klass = 0;
		std::wstring name;
	};
	struct KeyView
	{
		std::uint64_t klass = 0;
		std::wstring_view name;
	};
	struct KeyHash
	{
		using is_transparent = void;
		[[nodiscard]] std::size_t operator()(KeyView key) const noexcept
		{
			return std::hash<std::wstring_view>{}(key.name) ^ (std::hash<std::uint64_t>{}(key.klass) * 31);
		}
		[[nodiscard]] std::size_t operator()(const Key& key) const noexcept
		{
			return (*this)(KeyView{ key.klass, key.name });
		}
	};
	struct KeyEqual
	{
		using is_transparent = void;
		[[nodiscard]] static KeyView view(KeyView key) noexcept
		{
			return key;
		}
		[[nodiscard]] static KeyView view(const Key& key) noexcept
		{
			return { key.klass, key.name };
		}
		template<typename A, typename B> [[nodiscard]] bool operator()(const A& a, const B& b) const noexcept
		{
			return view(a).klass == view(b).klass && view(a).name == view(b).name;
		}
	};
	template<typename T> using Cache = std::unordered_map<Key, T, KeyHash, KeyEqual>;

	Cache<std::optional<ue::Frame>> m_frames;
	Cache<ue::reflection::Property> m_fields;
	std::map<std::wstring, ue::FName> m_names;
};

// The elements of a TArray of objects in engine memory.
[[nodiscard]] std::vector<ue::UObject*> objects_of(const ue::ArrayHeader& array);

} // namespace e33::game
