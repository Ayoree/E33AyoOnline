#include "ue_access.hpp"

#include <e33/ue/fname.hpp>
#include <e33/ue/journal.hpp>
#include <e33/ue/reflection.hpp>

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <cstring>
#include <map>
#include <set>

namespace e33::game::access
{

using ue::UObject;

void warn_once(const std::string& message)
{
	static std::set<std::string> reported;
	if (reported.insert(message).second)
	{
		core::log::warn("game: {}", message);
	}
}

std::wstring class_name(const UObject* object)
{
	const ue::UClass* klass = ue::objects::class_of(object);
	return klass != nullptr ? ue::names::to_string(ue::objects::name_of(reinterpret_cast<const UObject*>(klass)))
							: std::wstring();
}

bool is_a(const UObject* object, std::wstring_view klass_name)
{
	if (object == nullptr)
	{
		return false;
	}
	for (const ue::UStruct* klass = reinterpret_cast<const ue::UStruct*>(ue::objects::class_of(object));
		klass != nullptr; klass = ue::objects::super_struct(klass))
	{
		if (ue::names::to_string(ue::objects::name_of(reinterpret_cast<const UObject*>(klass))) == klass_name)
		{
			ue::journal::record_object(reinterpret_cast<const UObject*>(klass));
			return true;
		}
	}
	return false;
}

const ue::UStruct* struct_of(const UObject* object)
{
	return reinterpret_cast<const ue::UStruct*>(ue::objects::class_of(object));
}

std::optional<bool> bool_property(const UObject* object, std::wstring_view name)
{
	if (object == nullptr)
	{
		return std::nullopt;
	}
	const ue::reflection::Property property = ue::reflection::find_property(struct_of(object), name);
	if (!property || property.class_name != L"BoolProperty")
	{
		warn_once("no bool property " + core::text::to_utf8(name) + " on " + core::text::to_utf8(class_name(object)));
		return std::nullopt;
	}
	const auto byte = *(reinterpret_cast<const std::uint8_t*>(object) + property.offset);
	return (byte & property.bool_mask) != 0;
}

bool set_bool_property(UObject* object, std::wstring_view name, bool value)
{
	if (object == nullptr)
	{
		return false;
	}
	const ue::reflection::Property property = ue::reflection::find_property(struct_of(object), name);
	if (!property || property.class_name != L"BoolProperty")
	{
		warn_once("no bool property " + core::text::to_utf8(name) + " on " + core::text::to_utf8(class_name(object)));
		return false;
	}
	auto* byte = reinterpret_cast<std::uint8_t*>(object) + property.offset;
	*byte = value ? static_cast<std::uint8_t>(*byte | property.bool_mask)
				  : static_cast<std::uint8_t>(*byte & ~property.bool_mask);
	return true;
}

UObject* object_property(const UObject* object, std::wstring_view name)
{
	if (object == nullptr)
	{
		return nullptr;
	}
	const ue::reflection::Property property = ue::reflection::find_property(struct_of(object), name);
	if (!property || property.class_name != L"ObjectProperty")
	{
		warn_once("no object property " + core::text::to_utf8(name) + " on " + core::text::to_utf8(class_name(object)));
		return nullptr;
	}
	UObject* value = nullptr;
	std::memcpy(&value, reinterpret_cast<const std::byte*>(object) + property.offset, sizeof(value));
	return value != nullptr && !ue::objects::is_garbage(value) ? value : nullptr;
}

std::expected<ue::Frame, std::string> frame_of(const UObject* object, std::wstring_view function)
{
	if (object == nullptr)
	{
		return std::unexpected("no object for " + core::text::to_utf8(function));
	}
	return ue::Frame::resolve(ue::objects::class_of(object), function);
}

std::optional<bool> call_bool(UObject* object, std::wstring_view function, std::wstring_view out)
{
	if (object == nullptr)
	{
		return std::nullopt;
	}
	auto frame = frame_of(object, function);
	if (!frame)
	{
		warn_once(frame.error());
		return std::nullopt;
	}
	if (const auto called = frame->invoke(object); !called)
	{
		warn_once(called.error());
		return std::nullopt;
	}
	const auto value = frame->get<bool>(out);
	if (!value)
	{
		warn_once(value.error());
		return std::nullopt;
	}
	return *value;
}

std::expected<UObject*, std::string> call_object(UObject* object, std::wstring_view function, std::wstring_view out)
{
	auto frame = frame_of(object, function);
	if (!frame)
	{
		return std::unexpected(frame.error());
	}
	if (const auto called = frame->invoke(object); !called)
	{
		return std::unexpected(called.error());
	}
	return frame->get<UObject*>(out);
}

std::expected<void, std::string> call(UObject* object, std::wstring_view function)
{
	auto frame = frame_of(object, function);
	if (!frame)
	{
		return std::unexpected(frame.error());
	}
	return frame->invoke(object);
}

// UGameplayStatics::GetPlayerController/GetPlayerCharacter(WorldContextObject, 0)
UObject* first_player(UObject* world_context, std::wstring_view function)
{
	// Resolved once: the avatars ask for the pawn and the controller several times a tick
	static auto* const frames = new std::map<std::wstring, ue::Frame, std::less<>>;
	auto it = frames->find(function);
	if (it == frames->end())
	{
		auto resolved = ue::Frame::resolve(ue::reflection::find_class(gameplay_statics), function);
		if (!resolved)
		{
			warn_once(resolved.error());
			return nullptr;
		}
		it = frames->emplace(std::wstring(function), std::move(*resolved)).first;
	}
	ue::Frame& frame = it->second;
	frame.set<UObject*>(L"WorldContextObject", world_context).set<std::int32_t>(L"PlayerIndex", 0);
	if (const auto called = frame.invoke_static(); !called)
	{
		warn_once(called.error());
		return nullptr;
	}
	UObject* player = frame.get<UObject*>(L"ReturnValue").value_or(nullptr);
	return player != nullptr && !ue::objects::is_garbage(player) ? player : nullptr;
}

std::optional<ue::FName> name_of(std::wstring_view text)
{
	auto frame
		= ue::Frame::resolve(ue::reflection::find_class(L"/Script/Engine.KismetStringLibrary"), L"Conv_StringToName");
	if (!frame)
	{
		warn_once(frame.error());
		return std::nullopt;
	}
	frame->set_string(L"InString", text);
	if (const auto called = frame->invoke_static(); !called)
	{
		warn_once(called.error());
		return std::nullopt;
	}
	const auto name = frame->get<ue::FName>(L"ReturnValue");
	return name ? std::optional<ue::FName>(*name) : std::nullopt;
}

} // namespace e33::game::access
