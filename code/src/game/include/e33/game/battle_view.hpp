#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// What the dev Battle window and the turn line show of a shared battle.
namespace e33::game
{

struct BattleView
{
	struct Owner
	{
		std::string hero;
		std::uint8_t player = 0;
		friend bool operator==(const Owner&, const Owner&) = default;
	};
	struct Counts
	{
		std::uint64_t draws = 0;
		std::uint64_t actions = 0;
		std::uint64_t enemy_actions = 0;
		std::uint64_t enemy_waits = 0; // the host: sent after a client's own pick, not at the host's
		std::uint64_t enemy_waits_given_up = 0; // the host: sent with a client's pick still missing
		std::uint64_t guards = 0;
		std::uint64_t combos = 0;
		std::uint64_t combo_histories = 0; // sent at the owner's heroes' hits
		std::uint64_t windows_ended_at_hit = 0; // still open at their own track's hit
		std::uint64_t keyframes_deferred = 0; // fired behind a held hit or window end of their track
		std::uint64_t exit_points = 0; // verdicts sent at the owner's heroes' exit points
		std::uint64_t keyframes_after_stop = 0; // skipped after an exit point stopped their skill
		std::uint64_t holds = 0;
		// Of them, in a sequence of the current character this machine followed, or one it decided
		std::uint64_t follower_holds = 0;
		std::uint64_t decider_holds = 0;
		std::uint64_t trails = 0; // sequences this machine followed at the trail's rate
		std::uint64_t turn_differences = 0;
		std::uint64_t state_differences = 0;
		std::uint64_t enemy_differences = 0;
		std::uint64_t outside_hold_point = 0;
		std::uint64_t projectile_holds = 0;
		std::uint64_t flow_holds = 0;
		std::uint64_t entries_deferred = 0; // an attacker's latent resumes run behind its held hit
		std::uint64_t calls_deferred = 0; // keyframes, director events and sequence ends a held attack's drift reached
		std::uint64_t jumps = 0;
		std::uint64_t shots = 0;
		std::uint64_t repairs = 0;
		std::uint64_t hostless_engages = 0; // the host: started from a client's enemy's parameters
		friend bool operator==(const Counts&, const Counts&) = default;
	};

	bool active = false;
	std::uint32_t battle = 0;
	std::uint64_t seed = 0;
	// The battle's foremost enemy's name in the game's language, once spawned
	std::string enemy;
	std::uint32_t turn = 0;
	std::string character; // the current turn's
	std::optional<std::uint8_t> owner; // the current hero's owner; none for an enemy's turn
	bool own_turn = false;
	std::vector<Owner> owners;
	std::vector<std::uint8_t> ready; // the host: the clients ready for the next turn
	std::string hold; // what this machine holds, if anything
	std::string trail; // the sequence this machine trails, and for whom
	std::string slow; // the held attacks playing on slowly here, each with its share of its rate
	std::optional<std::uint8_t> waiting_for; // shown once the wait passed waiting_shown_us
	std::uint64_t waiting_since_us = 0;
	std::uint64_t abandon_refused_us = 0; // a client: when its own abandon was last refused
	std::string state_difference; // the host: the last battle state that differed from a client's
	std::string repair; // the last repair, sent by the host or written by a client
	std::optional<std::uint8_t> kept_start; // the host: the client whose engage or duel waits for this game's menus
	std::vector<std::uint8_t> story_battles; // the host: the clients whose story event's battle waits for this game
	bool story_battle_asked = false; // a client: its story event's battle waits for the host's start
	Counts counts;
	friend bool operator==(const BattleView&, const BattleView&) = default;
};

} // namespace e33::game
