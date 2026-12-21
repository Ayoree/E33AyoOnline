#include "montages.hpp"

#include "motion.hpp"
#include "net_id.hpp"

#include <e33/ue/reflection.hpp>

#include <e33/core/log.hpp>

#include <cmath>
#include <span>

namespace e33::game
{

using ue::UObject;

namespace
{

constexpr std::wstring_view montage_class = L"/Script/Engine.AnimMontage";
constexpr float tolerance_s = 0.1f;
constexpr float blend_out_s = 0.2f;
// EMontagePlayReturnType::MontageLength
constexpr std::uint8_t montage_length = 0;

} // namespace

std::uint64_t Montages::id(UObject* montage)
{
	const std::uint64_t key = ue::Weak::from(montage).pack();
	if (const auto it = m_ids.find(key); it != m_ids.end())
	{
		return it->second;
	}
	const std::uint64_t id = name_hash(ue::objects::path_of(montage));
	m_ids.emplace(key, id);
	m_montages[id] = ue::Weak::from(montage);
	return id;
}

UObject* Montages::find(std::uint64_t id)
{
	if (const auto it = m_montages.find(id); it != m_montages.end())
	{
		if (UObject* montage = it->second.get())
		{
			return montage;
		}
	}
	if (m_missing.contains(id))
	{
		return nullptr;
	}
	// The ids of every montage loaded from disk, found once per unknown id
	const auto* klass = ue::reflection::find_class(montage_class);
	ue::objects::for_each(
		[&](UObject* object, std::int32_t)
		{
			if (ue::objects::class_of(object) == klass && ue::objects::was_loaded(object)
				&& !ue::objects::is_garbage(object))
			{
				(void)this->id(object);
			}
		});
	if (const auto it = m_montages.find(id); it != m_montages.end() && it->second.valid())
	{
		return it->second.get();
	}
	m_missing.insert(id);
	core::log::info("montage {:016x} is not loaded here; skipped", id);
	return nullptr;
}

Montages::Playing Montages::playing(Reflected& reflected, UObject* anim)
{
	Playing out;
	ue::Frame* active = reflected.frame(anim, L"GetCurrentActiveMontage");
	UObject* montage
		= active != nullptr && active->invoke(anim) ? active->get<UObject*>(L"ReturnValue").value_or(nullptr) : nullptr;
	if (montage == nullptr || !ue::objects::was_loaded(montage))
	{
		return out;
	}
	out.id = id(montage);
	if (ue::Frame* position = reflected.frame(anim, L"Montage_GetPosition"))
	{
		position->set<UObject*>(L"Montage", montage);
		out.position = position->invoke(anim) ? position->get<float>(L"ReturnValue").value_or(0) : 0;
	}
	if (ue::Frame* rate = reflected.frame(anim, L"Montage_GetPlayRate"))
	{
		rate->set<UObject*>(L"Montage", montage);
		out.rate = rate->invoke(anim) ? rate->get<float>(L"ReturnValue").value_or(1) : 1;
	}
	out.rate = motion::real_rate(out.rate, m_time_scale);
	return out;
}

void MontagePlayer::drive(Montages& montages, Reflected& reflected, UObject* anim, const Montages::Playing& shown)
{
	const float rate = motion::play_rate(shown.rate, montages.time_scale());
	if (shown.id != m_montage)
	{
		m_montage = shown.id;
		m_rate = rate;
		if (UObject* playing = m_playing.get())
		{
			if (ue::Frame* stop = reflected.frame(anim, L"Montage_Stop"))
			{
				stop->set<float>(L"InBlendOutTime", blend_out_s).set<UObject*>(L"Montage", playing);
				(void)stop->invoke(anim);
			}
		}
		m_playing = {};
		if (UObject* montage = shown.id != 0 ? montages.find(shown.id) : nullptr)
		{
			if (ue::Frame* play = reflected.frame(anim, L"Montage_Play"))
			{
				play->set<UObject*>(L"MontageToPlay", montage)
					.set<float>(L"InPlayRate", rate)
					.set_raw(L"ReturnValueType", std::as_bytes(std::span(&montage_length, 1)))
					.set<float>(L"InTimeToStartMontageAt", shown.position)
					.set<bool>(L"bStopAllMontages", false);
				(void)play->invoke(anim);
				m_playing = ue::Weak::from(montage);
			}
		}
		return;
	}
	UObject* montage = shown.id != 0 ? montages.find(shown.id) : nullptr;
	if (montage == nullptr)
	{
		return;
	}
	if (ue::Frame* position = reflected.frame(anim, L"Montage_GetPosition"))
	{
		position->set<UObject*>(L"Montage", montage);
		const float here = position->invoke(anim) ? position->get<float>(L"ReturnValue").value_or(0) : 0;
		if (std::abs(here - shown.position) > tolerance_s)
		{
			if (ue::Frame* set = reflected.frame(anim, L"Montage_SetPosition"))
			{
				set->set<UObject*>(L"Montage", montage).set<float>(L"NewPosition", shown.position);
				(void)set->invoke(anim);
			}
		}
	}
	if (rate != m_rate)
	{
		if (ue::Frame* set = reflected.frame(anim, L"Montage_SetPlayRate"))
		{
			set->set<UObject*>(L"Montage", montage).set<float>(L"NewPlayRate", rate);
			(void)set->invoke(anim);
		}
		m_rate = rate;
	}
}

} // namespace e33::game
