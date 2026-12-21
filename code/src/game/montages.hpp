#pragma once

#include "reflected.hpp"

#include <e33/ue/objects.hpp>

#include <cstdint>
#include <map>
#include <set>

// Montages between machines: one loaded from disk is named by the XXH64 of its path, the same on every machine; an
// actor driven from a stream plays the montage its sample names. Game thread only.
namespace e33::game
{

class Montages
{
public:
	struct Playing
	{
		std::uint64_t id = 0; // 0 for none
		float position = 0; // seconds
		float rate = 0; // in real time (motion::real_rate)
	};

	// This world's time against real time (its effective time dilation, 0 while the game is paused), set each tick
	// before the actors' montages are read and driven.
	void set_time_scale(float scale) noexcept
	{
		m_time_scale = scale;
	}
	[[nodiscard]] float time_scale() const noexcept
	{
		return m_time_scale;
	}

	[[nodiscard]] std::uint64_t id(ue::UObject* montage);
	// The montage loaded here with this id; null when it is not (logged once per id).
	[[nodiscard]] ue::UObject* find(std::uint64_t id);
	// Ids not found are looked for again: an actor that loads its class may have loaded them.
	void retry_missing() noexcept
	{
		m_missing.clear();
	}
	// The montage the anim instance plays now. One made at run time (ALS's turns in place) is left out: another
	// machine cannot name it, and its own animation graph makes it from what it is given.
	[[nodiscard]] Playing playing(Reflected& reflected, ue::UObject* anim);

private:
	std::map<std::uint64_t, std::uint64_t> m_ids; // a montage's weak reference to its id
	std::map<std::uint64_t, ue::Weak> m_montages; // id to the montage
	std::set<std::uint64_t> m_missing;
	float m_time_scale = 1;
};

// One driven actor's montage: what it was last given and the montage started on it here.
class MontagePlayer
{
public:
	// A new id stops the montage started here and plays the new one from `position`; the same id is moved back to
	// `position` when it drifts and follows a changed rate.
	void drive(Montages& montages, Reflected& reflected, ue::UObject* anim, const Montages::Playing& shown);
	[[nodiscard]] std::uint64_t montage() const noexcept
	{
		return m_montage;
	}

private:
	std::uint64_t m_montage = 0;
	float m_rate = 0; // the play rate set here
	ue::Weak m_playing; // the montage this side started; the actor's own graph may be playing one of its own
};

} // namespace e33::game
