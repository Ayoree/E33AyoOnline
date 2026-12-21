#include "language.hpp"

#include <e33/core/log.hpp>
#include <e33/core/text.hpp>
#include <e33/ue/frame.hpp>
#include <e33/ue/hooks.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/reflection.hpp>
#include <e33/ue/runtime.hpp>
#include <e33/ui/overlay.hpp>

#include <expected>
#include <string>
#include <string_view>

namespace e33::mod::language
{

namespace
{

constexpr std::wstring_view international = L"/Script/Engine.KismetInternationalizationLibrary";
constexpr std::wstring_view set_game_culture = L"/Script/SandFall.ConfigurableGameUserSettings:SetGameCulture";

std::expected<std::wstring, std::string> returned(std::expected<ue::Frame, std::string> frame, ue::UObject* object)
{
	if (!frame)
	{
		return std::unexpected(frame.error());
	}
	if (const auto called = object != nullptr ? frame->invoke(object) : frame->invoke_static(); !called)
	{
		return std::unexpected(called.error());
	}
	return frame->get_string(L"ReturnValue");
}

void tell(std::string_view from, const std::expected<std::wstring, std::string>& tag)
{
	if (!tag)
	{
		core::log::warn("language: {}: {}", from, tag.error());
		return;
	}
	const std::string utf8 = core::text::to_utf8(*tag);
	core::log::info("language: the game's is '{}' ({})", utf8, from);
	ui::set_game_language(utf8);
}

} // namespace

void install()
{
	ue::runtime::post_to_game_thread(
		[]
		{
			const ue::UClass* library = ue::reflection::find_class(international);
			tell("at start", library != nullptr
								 ? returned(ue::Frame::resolve(library, L"GetCurrentLanguage"), nullptr)
								 : std::unexpected("class not found: " + core::text::to_utf8(international)));

			// The options call it from Blueprint, where a native function's hook has no parameters: the settings
			// object gives back the culture it just took.
			auto hook = ue::hooks::add(set_game_culture, nullptr,
				[](ue::Call& call)
				{
					ue::UObject* settings = call.object();
					tell("the game's options",
						settings != nullptr
							? returned(ue::Frame::resolve(ue::objects::class_of(settings), L"GetGameCulture"), settings)
							: std::unexpected(std::string("SetGameCulture without its object")));
				});
			if (!hook)
			{
				core::log::warn("language: {}", hook.error());
				return;
			}
			// Never destroyed: a handle goes on the game thread, not at the process's exit
			new ue::Handle(std::move(*hook));
		});
}

} // namespace e33::mod::language
