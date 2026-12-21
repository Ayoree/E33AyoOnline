#include "reflected.hpp"

#include "ue_access.hpp"

#include <e33/core/text.hpp>

#include <array>

namespace e33::game
{

using access::class_name;
using access::warn_once;
using ue::UObject;

namespace
{

constexpr std::wstring_view string_library = L"/Script/Engine.KismetStringLibrary";
constexpr std::wstring_view system_library = L"/Script/Engine.KismetSystemLibrary";
constexpr std::wstring_view text_library = L"/Script/Engine.KismetTextLibrary";

std::uint64_t key_of(const UObject* object)
{
	return ue::Weak::from(reinterpret_cast<UObject*>(ue::objects::class_of(object))).pack();
}

} // namespace

std::vector<UObject*> objects_of(const ue::ArrayHeader& array)
{
	std::vector<UObject*> out;
	const auto* elements = static_cast<UObject* const*>(array.data);
	for (std::int32_t i = 0; elements != nullptr && i < array.num; ++i)
	{
		if (elements[i] != nullptr && !ue::objects::is_garbage(elements[i]))
		{
			out.push_back(elements[i]);
		}
	}
	return out;
}

ue::Frame* Reflected::frame(const UObject* object, std::wstring_view function)
{
	if (object == nullptr)
	{
		return nullptr;
	}
	const KeyView key{ key_of(object), function };
	auto it = m_frames.find(key);
	if (it == m_frames.end())
	{
		auto resolved = ue::Frame::resolve(ue::objects::class_of(object), function);
		if (!resolved)
		{
			warn_once(resolved.error());
		}
		it = m_frames
				 .emplace(Key{ key.klass, std::wstring(function) },
					 resolved ? std::optional<ue::Frame>(std::move(*resolved)) : std::nullopt)
				 .first;
	}
	return it->second ? &*it->second : nullptr;
}

ue::Frame* Reflected::static_frame(std::wstring_view klass, std::wstring_view function)
{
	ue::UClass* found = ue::reflection::find_class(klass);
	if (found == nullptr)
	{
		warn_once("class not found: " + core::text::to_utf8(klass));
		return nullptr;
	}
	const KeyView key{ ue::Weak::from(reinterpret_cast<UObject*>(found)).pack(), function };
	auto it = m_frames.find(key);
	if (it == m_frames.end())
	{
		auto resolved = ue::Frame::resolve(found, function);
		if (!resolved)
		{
			warn_once(resolved.error());
		}
		it = m_frames
				 .emplace(Key{ key.klass, std::wstring(function) },
					 resolved ? std::optional<ue::Frame>(std::move(*resolved)) : std::nullopt)
				 .first;
	}
	return it->second ? &*it->second : nullptr;
}

const ue::reflection::Property* Reflected::field(const UObject* object, std::wstring_view name)
{
	if (object == nullptr)
	{
		return nullptr;
	}
	const KeyView key{ key_of(object), name };
	auto it = m_fields.find(key);
	if (it == m_fields.end())
	{
		ue::reflection::Property found = ue::reflection::find_property(access::struct_of(object), name);
		if (!found)
		{
			warn_once("no property " + core::text::to_utf8(name) + " on " + core::text::to_utf8(class_name(object)));
		}
		it = m_fields.emplace(Key{ key.klass, std::wstring(name) }, std::move(found)).first;
	}
	return it->second ? &it->second : nullptr;
}

std::optional<bool> Reflected::read_bool(const UObject* object, std::wstring_view name)
{
	const ue::reflection::Property* property = field(object, name);
	if (property == nullptr || property->class_name != L"BoolProperty")
	{
		return std::nullopt;
	}
	const auto byte = *(reinterpret_cast<const std::uint8_t*>(object) + property->offset);
	return (byte & property->bool_mask) != 0;
}

bool Reflected::write_bool(UObject* object, std::wstring_view name, bool value)
{
	const ue::reflection::Property* property = field(object, name);
	if (property == nullptr || property->class_name != L"BoolProperty")
	{
		return false;
	}
	auto* byte = reinterpret_cast<std::uint8_t*>(object) + property->offset;
	*byte = value ? static_cast<std::uint8_t>(*byte | property->bool_mask)
				  : static_cast<std::uint8_t>(*byte & ~property->bool_mask);
	return true;
}

std::optional<bool> Reflected::call_bool(UObject* object, std::wstring_view function, std::wstring_view out)
{
	ue::Frame* call = frame(object, function);
	if (call == nullptr)
	{
		return std::nullopt;
	}
	if (const auto called = call->invoke(object); !called)
	{
		warn_once(called.error());
		return std::nullopt;
	}
	const auto value = call->get<bool>(out);
	if (!value)
	{
		warn_once(value.error());
		return std::nullopt;
	}
	return *value;
}

UObject* Reflected::object_field(const UObject* object, std::wstring_view name)
{
	UObject* value = read<UObject*>(object, name).value_or(nullptr);
	return value != nullptr && !ue::objects::is_garbage(value) ? value : nullptr;
}

std::vector<UObject*> Reflected::objects_field(const UObject* object, std::wstring_view name)
{
	const ue::reflection::Property* property = field(object, name);
	if (property == nullptr || property->class_name != L"ArrayProperty")
	{
		return {};
	}
	ue::ArrayHeader array;
	std::memcpy(&array, reinterpret_cast<const std::byte*>(object) + property->offset, sizeof(array));
	return objects_of(array);
}

std::optional<ue::FName> Reflected::name(const std::wstring& text)
{
	if (const auto it = m_names.find(text); it != m_names.end())
	{
		return it->second;
	}
	ue::Frame* convert = static_frame(string_library, L"Conv_StringToName");
	if (convert == nullptr)
	{
		return std::nullopt;
	}
	convert->set_string(L"InString", text);
	if (const auto called = convert->invoke_static(); !called)
	{
		warn_once(called.error());
		return std::nullopt;
	}
	const auto value = convert->get<ue::FName>(L"ReturnValue");
	if (!value)
	{
		return std::nullopt;
	}
	m_names.emplace(text, *value);
	return *value;
}

std::optional<std::string> Reflected::text(const ue::TextHeader& text)
{
	ue::Frame* convert = static_frame(text_library, L"Conv_TextToString");
	if (convert == nullptr)
	{
		return std::nullopt;
	}
	// Released after, so the cached frame keeps no reference to the text
	convert->set_text(L"InText", ue::Text::copy_of(text));
	const auto called = convert->invoke_static();
	auto value = called ? convert->get_string(L"ReturnValue") : std::unexpected(called.error());
	convert->set_text(L"InText", {});
	if (!value)
	{
		warn_once(value.error());
		return std::nullopt;
	}
	return core::text::to_utf8(*value);
}

ue::UClass* Reflected::load_class(const std::wstring& path)
{
	if (ue::UClass* loaded = ue::reflection::find_class(path))
	{
		return loaded;
	}
	const auto dot = path.find(L'.');
	ue::Frame* load = static_frame(system_library, L"LoadClassAsset_Blocking");
	const auto package = dot != std::wstring::npos ? name(path.substr(0, dot)) : std::nullopt;
	const auto asset = dot != std::wstring::npos ? name(path.substr(dot + 1)) : std::nullopt;
	if (load == nullptr || !package || !asset)
	{
		return nullptr;
	}
	// TSoftClassPtr: an FWeakObjectPtr, then FSoftObjectPath {FName package; FName asset; FString sub path}
	std::array<std::byte, 0x28> soft{};
	std::memcpy(soft.data() + 0x8, &*package, sizeof(ue::FName));
	std::memcpy(soft.data() + 0x10, &*asset, sizeof(ue::FName));
	load->set_raw(L"AssetClass", soft);
	if (const auto called = load->invoke_static(); !called)
	{
		warn_once(called.error());
		return nullptr;
	}
	return reinterpret_cast<ue::UClass*>(load->get<UObject*>(L"ReturnValue").value_or(nullptr));
}

} // namespace e33::game
