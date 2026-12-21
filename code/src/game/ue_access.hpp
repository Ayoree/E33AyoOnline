#pragma once

#include <e33/ue/frame.hpp>
#include <e33/ue/objects.hpp>

#include <expected>
#include <optional>
#include <string>
#include <string_view>

// Reading the game's objects and calling their functions through reflection, for the adapters. A missing property
// or function is warned about once. Game thread only.
namespace e33::game::access
{

inline constexpr std::wstring_view gameplay_statics = L"/Script/Engine.GameplayStatics";

void warn_once(const std::string& message);
[[nodiscard]] std::wstring class_name(const ue::UObject* object);
// The object's class or one of its ancestors has this name.
[[nodiscard]] bool is_a(const ue::UObject* object, std::wstring_view klass_name);
[[nodiscard]] const ue::UStruct* struct_of(const ue::UObject* object);
[[nodiscard]] std::optional<bool> bool_property(const ue::UObject* object, std::wstring_view name);
bool set_bool_property(ue::UObject* object, std::wstring_view name, bool value);
// Null for none, or one being destroyed.
[[nodiscard]] ue::UObject* object_property(const ue::UObject* object, std::wstring_view name);
[[nodiscard]] std::expected<ue::Frame, std::string> frame_of(const ue::UObject* object, std::wstring_view function);
[[nodiscard]] std::optional<bool> call_bool(
	ue::UObject* object, std::wstring_view function, std::wstring_view out = L"ReturnValue");
[[nodiscard]] std::expected<ue::UObject*, std::string> call_object(
	ue::UObject* object, std::wstring_view function, std::wstring_view out);
[[nodiscard]] std::expected<void, std::string> call(ue::UObject* object, std::wstring_view function);
// UGameplayStatics::GetPlayerController/GetPlayerCharacter/GetPlayerPawn(WorldContextObject, 0)
[[nodiscard]] ue::UObject* first_player(ue::UObject* world_context, std::wstring_view function);
// The name for a text, through KismetStringLibrary::Conv_StringToName.
[[nodiscard]] std::optional<ue::FName> name_of(std::wstring_view text);

} // namespace e33::game::access
