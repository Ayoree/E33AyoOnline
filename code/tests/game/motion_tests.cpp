// Avatar, free aim and enemy motion samples and jitter buffers.
#include "motion.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace e33::game::motion;
using Catch::Approx;

namespace
{

constexpr std::uint64_t ms = 1000;

MotionSample at_x(float x, float speed = 0)
{
	MotionSample sample;
	sample.location.x = x;
	sample.velocity.x = speed;
	return sample;
}

// A sample every 16 ms, each arriving `late` after its stamp.
void feed(Buffer& buffer, std::uint64_t from, std::uint64_t to, float speed, std::uint64_t late)
{
	for (std::uint64_t t = from; t <= to; t += 16 * ms)
	{
		buffer.add_motion(at_x(speed * static_cast<float>(t) / 1e6f, speed), t, t + late);
	}
}

} // namespace

TEST_CASE("the samples survive their encoding, and a malformed one is refused", "[game][motion]")
{
	const PresenceSample presence{ 0x1122334455667788u, Presence::riding };
	REQUIRE(encode(presence).size() == presence_size);
	CHECK(decode_presence(encode(presence)) == presence);

	MotionSample motion;
	motion.location = { 1, 2, 3 };
	motion.rotation = { 4, 5, 6 };
	motion.velocity = { 7, 8, 9 };
	motion.acceleration = { 10, 11, 12 };
	motion.control_pitch = 13;
	motion.control_yaw = 14;
	motion.movement_mode = 6;
	motion.custom_mode = 7;
	motion.gait = 2;
	motion.teleports = 3;
	REQUIRE(encode(motion).size() == motion_size);
	CHECK(decode_motion(encode(motion)) == motion);

	PoseSample pose;
	pose.montage = 99;
	pose.montage_position = 0.5f;
	pose.montage_rate = 1;
	pose.climbing_state = 3;
	pose.rope_step = 2;
	pose.exploration_attack = true;
	pose.grapple_rope = true;
	pose.grapple_location = { 1, 2, 3 };
	REQUIRE(encode(pose).size() == pose_size);
	CHECK(decode_pose(encode(pose)) == pose);

	std::vector<std::byte> bytes = encode(presence);
	bytes.back() = std::byte{ 7 }; // no such presence
	CHECK_FALSE(decode_presence(bytes));
	bytes = encode(motion);
	bytes.pop_back();
	CHECK_FALSE(decode_motion(bytes));
}

TEST_CASE("between two samples the location follows both velocities, the rotation the short way", "[game][motion]")
{
	Buffer buffer;
	MotionSample a = at_x(0, 100);
	MotionSample b = at_x(10, 100);
	a.rotation.yaw = 170;
	b.rotation.yaw = -170;
	buffer.add_motion(a, 1000 * ms, 1000 * ms);
	buffer.add_motion(b, 1100 * ms, 1100 * ms);

	// No lateness, and one 100 ms gap
	(void)buffer.at(1100 * ms);
	const auto shown = buffer.at(1050 * ms + buffer.delay_us());
	REQUIRE(shown);
	CHECK(buffer.delay_us() == 100 * ms);
	CHECK(shown->motion.location.x == Approx(5));
	CHECK(shown->motion.rotation.yaw == Approx(180).margin(0.01));
	CHECK_FALSE(shown->extrapolating);
}

TEST_CASE("past the newest sample the location goes on with its velocity for 250 ms, then holds", "[game][motion]")
{
	Buffer buffer;
	buffer.add_motion(at_x(0, 100), 0, 0);
	buffer.add_motion(at_x(1.6f, 100), 16 * ms, 16 * ms);
	const std::uint64_t delay = buffer.delay_us();

	auto shown = buffer.at(16 * ms + delay + 100 * ms);
	REQUIRE(shown);
	CHECK(shown->extrapolating);
	CHECK(shown->motion.location.x == Approx(11.6f));
	shown = buffer.at(16 * ms + delay + 1000 * ms);
	REQUIRE(shown);
	CHECK(shown->motion.location.x == Approx(26.6f));
}

TEST_CASE("before the oldest sample the oldest holds, and nothing is shown before any", "[game][motion]")
{
	Buffer buffer;
	CHECK_FALSE(buffer.at(5 * ms));
	buffer.add_motion(at_x(3), 1000 * ms, 1000 * ms);
	const auto shown = buffer.at(1000 * ms);
	REQUIRE(shown);
	CHECK(shown->motion.location.x == 3);
}

TEST_CASE("the playout delay rises at once with lateness and falls slowly", "[game][motion]")
{
	Buffer buffer;
	feed(buffer, 0, 1000 * ms, 100, 10 * ms);
	(void)buffer.at(1000 * ms);
	CHECK(buffer.delay_us() == 26 * ms); // 10 ms late plus the 16 ms gap

	feed(buffer, 1016 * ms, 1100 * ms, 100, 150 * ms);
	(void)buffer.at(1250 * ms);
	CHECK(buffer.delay_us() == 166 * ms);

	// Late samples leave the window after two seconds; the delay then falls by at most a tenth per second
	feed(buffer, 1116 * ms, 4000 * ms, 100, 10 * ms);
	(void)buffer.at(4000 * ms);
	const std::uint64_t falling = buffer.delay_us();
	CHECK(falling < 166 * ms);
	CHECK(falling > 26 * ms);
	(void)buffer.at(4500 * ms);
	CHECK(buffer.delay_us() >= falling * 95 / 100);
	for (std::uint64_t t = 4500 * ms; t <= 60000 * ms; t += 100 * ms)
	{
		buffer.add_motion(at_x(0), t, t + 10 * ms);
		(void)buffer.at(t + 10 * ms);
	}
	CHECK(buffer.delay_us() >= 20 * ms);
	CHECK(buffer.delay_us() <= 120 * ms);
}

TEST_CASE("the playout delay stays within its bounds", "[game][motion]")
{
	Buffer buffer;
	feed(buffer, 0, 1000 * ms, 100, 2000 * ms);
	(void)buffer.at(3000 * ms);
	CHECK(buffer.delay_us() == max_delay_us);
}

TEST_CASE("a teleport is not interpolated", "[game][motion]")
{
	Buffer buffer;
	MotionSample a = at_x(0);
	MotionSample b = at_x(5000);
	b.teleports = 1;
	buffer.add_motion(a, 1000 * ms, 1000 * ms);
	buffer.add_motion(b, 1100 * ms, 1100 * ms);
	(void)buffer.at(1100 * ms);
	auto shown = buffer.at(1050 * ms + buffer.delay_us());
	REQUIRE(shown);
	CHECK(shown->motion.location.x == 0);
	shown = buffer.at(1100 * ms + buffer.delay_us());
	REQUIRE(shown);
	CHECK(shown->motion.location.x == 5000);
}

TEST_CASE("a held value, then the movement: no stretched start", "[game][motion]")
{
	// The owner stood at 0 from 1000 ms; the quiet time ends with the held value at 4000 ms, then the movement
	Buffer buffer;
	buffer.add_motion(at_x(0), 1000 * ms, 1010 * ms);
	buffer.add_motion(at_x(0), 4000 * ms, 4026 * ms);
	buffer.add_motion(at_x(1.6f, 100), 4016 * ms, 4026 * ms);
	(void)buffer.at(4026 * ms);
	const auto shown = buffer.at(3000 * ms + buffer.delay_us());
	REQUIRE(shown);
	CHECK(shown->motion.location.x == Approx(0));
}

TEST_CASE("the montage position advances with its rate between pose samples", "[game][motion]")
{
	Buffer buffer;
	buffer.add_motion(at_x(0), 1000 * ms, 1000 * ms);
	buffer.add_motion(at_x(0), 1100 * ms, 1100 * ms);
	PoseSample a;
	a.montage = 5;
	a.montage_position = 1.0f;
	a.montage_rate = 2.0f;
	a.ik_alpha = 0;
	PoseSample b = a;
	b.montage_position = 1.2f;
	b.ik_alpha = 1;
	buffer.add_pose(a, 1000 * ms, 1000 * ms);
	buffer.add_pose(b, 1100 * ms, 1100 * ms);
	(void)buffer.at(1100 * ms);
	const auto shown = buffer.at(1050 * ms + buffer.delay_us());
	REQUIRE(shown);
	REQUIRE(shown->pose);
	CHECK(shown->pose->montage == 5);
	CHECK(shown->pose->montage_position == Approx(1.1f));
	CHECK(shown->pose->ik_alpha == Approx(0.5f));
}

TEST_CASE("a montage's rate goes in real time, whatever either world's time runs at", "[game][motion]")
{
	// An engage's slow motion on the owner's machine, a paused one, and a normal one
	CHECK(real_rate(1.0f, 0.1f) == Approx(0.1f));
	CHECK(real_rate(1.5f, 0.0f) == Approx(0.0f));
	CHECK(real_rate(1.5f, 1.0f) == Approx(1.5f));
	// Shown in a normal world, in a slowed one and in a paused one, which plays nothing
	CHECK(play_rate(0.1f, 1.0f) == Approx(0.1f));
	CHECK(play_rate(1.0f, 0.1f) == Approx(10.0f));
	CHECK(play_rate(0.7f, 0.0f) == Approx(0.7f));

	// The owner's montage in its slowed world: the receiver's position stays with the owner's between its samples
	Buffer buffer;
	buffer.add_motion(at_x(0), 1000 * ms, 1000 * ms);
	buffer.add_motion(at_x(0), 1100 * ms, 1100 * ms);
	PoseSample a;
	a.montage = 5;
	a.montage_position = 0.6f;
	a.montage_rate = real_rate(1.0f, 0.1f);
	PoseSample b = a;
	b.montage_position = 0.61f;
	buffer.add_pose(a, 1000 * ms, 1000 * ms);
	buffer.add_pose(b, 1100 * ms, 1100 * ms);
	(void)buffer.at(1100 * ms);
	const auto shown = buffer.at(1050 * ms + buffer.delay_us());
	REQUIRE(shown);
	REQUIRE(shown->pose);
	CHECK(shown->pose->montage_position == Approx(0.605f));

	// A world enemy's montage in a slowed world is not a new sample of the dead reckoning
	EnemySample last;
	last.stamp_us = 1000 * ms;
	last.montage = 7;
	last.montage_position = 0.6f;
	last.montage_rate = real_rate(1.0f, 0.1f);
	EnemySample current = last;
	current.stamp_us = 1500 * ms;
	current.montage_position = 0.65f;
	CHECK(enemy_change(last, current) == EnemyChange::none);
}

TEST_CASE("a rider's mode and fly input travel with the pose and come from the earlier sample", "[game][motion]")
{
	PoseSample pose;
	pose.rider_mode = RiderMode::fly;
	pose.fly_input = -1;
	REQUIRE(encode(pose).size() == pose_size);
	CHECK(decode_pose(encode(pose)) == pose);
	pose.fly_input = 1;
	CHECK(decode_pose(encode(pose)) == pose);

	std::vector<std::byte> bytes = encode(pose);
	bytes[pose_size - 2] = std::byte{ 3 }; // no such mode
	CHECK_FALSE(decode_pose(bytes));
	bytes = encode(pose);
	bytes.back() = std::byte{ 2 }; // not a sign
	CHECK_FALSE(decode_pose(bytes));
	bytes = encode(pose);
	bytes.pop_back();
	CHECK_FALSE(decode_pose(bytes));
	bytes = encode(pose);
	bytes.push_back(std::byte{ 0 });
	CHECK_FALSE(decode_pose(bytes));

	Buffer buffer;
	buffer.add_motion(at_x(0), 1000 * ms, 1000 * ms);
	buffer.add_motion(at_x(0), 1100 * ms, 1100 * ms);
	PoseSample a;
	a.rider_mode = RiderMode::boat;
	a.fly_input = 1;
	PoseSample b;
	b.rider_mode = RiderMode::fly;
	b.fly_input = -1;
	buffer.add_pose(a, 1000 * ms, 1000 * ms);
	buffer.add_pose(b, 1100 * ms, 1100 * ms);
	(void)buffer.at(1100 * ms);
	const auto shown = buffer.at(1050 * ms + buffer.delay_us());
	REQUIRE(shown);
	REQUIRE(shown->pose);
	CHECK(shown->pose->rider_mode == RiderMode::boat);
	CHECK(shown->pose->fly_input == 1);
}

TEST_CASE("the aim sample survives its encoding, and a malformed one is refused", "[game][motion]")
{
	AimSample aim;
	aim.ring = Ring::trail;
	aim.coloured = true;
	aim.colour = { 1, 0.5f, 0.25f, 1 };
	aim.rotation_rate = 2;
	aim.glow = 10;
	aim.shots = 255;
	aim.hit = true;
	aim.location = { 1, 2, 3 };
	aim.direction = { 0, 0, 1 };
	aim.shot_colour = { 0.5f, 0.25f, 0, 1 };
	REQUIRE(encode(aim).size() == aim_size);
	CHECK(decode_aim(encode(aim)) == aim);

	std::vector<std::byte> bytes = encode(aim);
	bytes[0] = std::byte{ 3 }; // no such ring
	CHECK_FALSE(decode_aim(bytes));
	bytes = encode(aim);
	bytes[1] = std::byte{ 2 }; // coloured: not a flag
	CHECK_FALSE(decode_aim(bytes));
	bytes = encode(aim);
	bytes[27] = std::byte{ 2 }; // hit: not a flag
	CHECK_FALSE(decode_aim(bytes));
	bytes = encode(aim);
	bytes.pop_back();
	CHECK_FALSE(decode_aim(bytes));
	bytes = encode(aim);
	bytes.push_back(std::byte{ 0 });
	CHECK_FALSE(decode_aim(bytes));
}

TEST_CASE("the aim shown is the newest at or before the playout time, none before the first, kept over a clear",
	"[game][motion]")
{
	Buffer buffer;
	buffer.add_motion(at_x(0), 1000 * ms, 1000 * ms);
	buffer.add_motion(at_x(0), 1100 * ms, 1100 * ms);
	AimSample a;
	a.ring = Ring::on;
	a.shots = 1;
	AimSample b = a;
	b.shots = 2;
	buffer.add_aim(a, 1050 * ms);
	buffer.add_aim(b, 1100 * ms);
	(void)buffer.at(1100 * ms);
	const std::uint64_t delay = buffer.delay_us();

	auto shown = buffer.at(1040 * ms + delay);
	REQUIRE(shown);
	CHECK_FALSE(shown->aim);
	shown = buffer.at(1050 * ms + delay);
	REQUIRE(shown);
	CHECK(shown->aim == a);
	shown = buffer.at(1099 * ms + delay);
	REQUIRE(shown);
	CHECK(shown->aim == a);
	shown = buffer.at(1200 * ms + delay);
	REQUIRE(shown);
	CHECK(shown->aim == b);

	// A stamp not after the newest is dropped
	AimSample c = b;
	c.shots = 3;
	buffer.add_aim(c, 1100 * ms);
	shown = buffer.at(1200 * ms + delay);
	REQUIRE(shown);
	CHECK(shown->aim == b);

	// A clear forgets the motion but keeps the newest aim, shown once motion comes again
	buffer.clear();
	CHECK_FALSE(buffer.at(1300 * ms));
	buffer.add_motion(at_x(5), 2000 * ms, 2000 * ms);
	shown = buffer.at(2000 * ms + buffer.delay_us());
	REQUIRE(shown);
	CHECK(shown->aim == b);
}

TEST_CASE("a clear keeps the newest pose without its montage, replaced by the next", "[game][motion]")
{
	Buffer buffer;
	PoseSample swimming;
	swimming.rider_mode = RiderMode::boat;
	swimming.ik_alpha = 0.5f;
	swimming.montage = 7;
	swimming.montage_position = 0.25f;
	swimming.montage_rate = 1;
	buffer.add_motion(at_x(0), 1000 * ms, 1000 * ms);
	buffer.add_pose(swimming, 1000 * ms, 1000 * ms);

	// Its stream sends a pose only when it changes; a montage playing on changes it every tick
	buffer.clear();
	buffer.add_motion(at_x(5), 9000 * ms, 9000 * ms);
	auto shown = buffer.at(9000 * ms + buffer.delay_us());
	REQUIRE(shown);
	REQUIRE(shown->pose);
	CHECK(shown->pose->rider_mode == RiderMode::boat);
	CHECK(shown->pose->ik_alpha == Approx(0.5f));
	CHECK(shown->pose->montage == 0);
	CHECK(shown->pose->montage_position == 0);

	PoseSample walking;
	buffer.add_pose(walking, 9100 * ms, 9100 * ms);
	buffer.add_motion(at_x(5), 9100 * ms, 9100 * ms);
	shown = buffer.at(9200 * ms + buffer.delay_us());
	REQUIRE(shown);
	CHECK(shown->pose == walking);
}

TEST_CASE("the enemy sample survives its encoding, and a malformed one is refused", "[game][motion]")
{
	EnemySample enemy;
	enemy.stamp_us = 123456789;
	enemy.location = { 1, 2, 3 };
	enemy.yaw = 90;
	enemy.yaw_rate = -45;
	enemy.velocity = { 4, 5, 6 };
	enemy.ai_state = 4;
	enemy.idle_state = 2;
	enemy.stunned = true;
	enemy.encounter = 1;
	enemy.roaming = 3;
	enemy.montage = 0x1122334455667788u;
	enemy.montage_position = 0.5f;
	enemy.montage_rate = 1;
	const std::vector<std::byte> bytes = encode(enemy);
	REQUIRE(bytes.size() == enemy_size);
	CHECK(decode_enemy(bytes) == enemy);

	CHECK_FALSE(decode_enemy(std::span(bytes).first(enemy_size - 1)));
	std::vector<std::byte> longer = bytes;
	longer.push_back(std::byte{ 0 });
	CHECK_FALSE(decode_enemy(longer));

	// The AI state after the stamp, the location, the yaw, its rate and the velocity; the flags after the idle state
	constexpr std::size_t state_at = 8 + 12 + 4 + 4 + 12;
	std::vector<std::byte> state = bytes;
	state[state_at] = std::byte{ 11 };
	CHECK_FALSE(decode_enemy(state));
	std::vector<std::byte> flags = bytes;
	flags[state_at + 2] = std::byte{ 2 };
	CHECK_FALSE(decode_enemy(flags));
}

TEST_CASE("an enemy's sample is sent again only past its dead reckoning's thresholds", "[game][motion]")
{
	EnemySample last;
	last.stamp_us = 1000 * ms;
	last.location = { 0, 0, 0 };
	last.velocity = { 300, 0, 0 };
	last.yaw = 0;

	EnemySample now = last;
	now.stamp_us = 2000 * ms;
	now.location = { 300, 0, 0 };
	CHECK(enemy_change(last, now) == EnemyChange::none); // straight on at its velocity
	now.location.y = 4;
	CHECK(enemy_change(last, now) == EnemyChange::none);
	now.location.y = 6;
	CHECK(enemy_change(last, now) == EnemyChange::moved); // strays

	now.location.y = 0;
	now.yaw = 1.5f;
	CHECK(enemy_change(last, now) == EnemyChange::none);
	now.yaw = -2.5f;
	CHECK(enemy_change(last, now) == EnemyChange::turned);
	now.location.y = 6;
	CHECK(enemy_change(last, now) == EnemyChange::moved); // the first that holds
	now.location.y = 0;
	last.yaw = 179;
	now.yaw = -179.5f;
	CHECK(enemy_change(last, now) == EnemyChange::none); // across the seam, 1.5 degrees

	now = last;
	now.stamp_us = last.stamp_us + 16 * ms;
	now.location.x = 300 * 0.016f;
	now.ai_state = 2;
	CHECK(enemy_change(last, now) == EnemyChange::discrete);

	EnemySample playing = last;
	playing.montage = 5;
	playing.montage_rate = 1;
	EnemySample later = extrapolate(playing, playing.stamp_us + 500 * ms);
	CHECK(later.montage_position == Approx(0.5f));
	CHECK(enemy_change(playing, later) == EnemyChange::none);
	later.montage_position += 0.1f;
	CHECK(enemy_change(playing, later) == EnemyChange::montage);
	// A standing enemy's montage that does not move on along its rate is new again past the drift
	playing.velocity = {};
	EnemySample held = playing;
	held.stamp_us = playing.stamp_us + 40 * ms;
	CHECK(enemy_change(playing, held) == EnemyChange::none);
	held.stamp_us = playing.stamp_us + 60 * ms;
	CHECK(enemy_change(playing, held) == EnemyChange::montage);
	held.montage_rate = 0.5f;
	CHECK(enemy_change(playing, held) == EnemyChange::discrete);
}

TEST_CASE("an enemy is shown between its samples and carried on past the newest with no limit", "[game][motion]")
{
	EnemyBuffer buffer;
	CHECK_FALSE(buffer.at(0));

	EnemySample first;
	first.stamp_us = 1000 * ms;
	first.velocity = { 100, 0, 0 };
	first.ai_state = 0;
	buffer.add(first, first.stamp_us);
	EnemySample turned = extrapolate(first, 2000 * ms);
	turned.velocity = { 0, 100, 0 };
	turned.yaw = 90;
	turned.ai_state = 2;
	buffer.add(turned, turned.stamp_us);
	// Arriving at its stamp: the delay is its least
	REQUIRE(buffer.delay_us() == min_delay_us);

	auto shown = buffer.at(1500 * ms + min_delay_us);
	REQUIRE(shown);
	CHECK_FALSE(shown->extrapolating);
	CHECK(shown->sample.yaw == Approx(45));
	CHECK(shown->sample.ai_state == 0); // the latest at or before the time shown
	CHECK(shown->sample.location.x > 50);

	shown = buffer.at(12000 * ms + min_delay_us);
	REQUIRE(shown);
	CHECK(shown->extrapolating);
	CHECK(shown->sample.location.x == Approx(100));
	CHECK(shown->sample.location.y == Approx(1000)); // ten seconds on at 100 cm/s
	CHECK(shown->sample.ai_state == 2);

	// The same stamp again, or an older one, is dropped
	EnemySample old = first;
	old.location.x = -500;
	buffer.add(old, 13000 * ms);
	CHECK(buffer.samples() == 2);
}

TEST_CASE(
	"an enemy's steady turn is carried on along its yaw rate, between samples and past the newest", "[game][motion]")
{
	EnemySample turning;
	turning.stamp_us = 1000 * ms;
	turning.yaw = 170;
	turning.yaw_rate = 180;
	const EnemySample later = extrapolate(turning, 1100 * ms);
	CHECK(later.yaw == Approx(-172)); // across the seam
	EnemySample current = later;
	CHECK(enemy_change(turning, current) == EnemyChange::none);
	current.yaw = -169;
	CHECK(enemy_change(turning, current) == EnemyChange::turned);

	// More than half a circle between two samples: the way its rate leads, not the shorter
	EnemyBuffer buffer;
	EnemySample from;
	from.stamp_us = 1000 * ms;
	from.yaw_rate = 180;
	buffer.add(from, from.stamp_us);
	EnemySample to = extrapolate(from, 2500 * ms);
	REQUIRE(to.yaw == Approx(-90));
	buffer.add(to, to.stamp_us);
	const auto shown = buffer.at(1750 * ms + min_delay_us);
	REQUIRE(shown);
	CHECK(shown->sample.yaw == Approx(135));
}

TEST_CASE(
	"the driver's track carries an enemy on between the game's moves and stops it where the game did", "[game][motion]")
{
	constexpr std::uint64_t tick = 16 * ms;
	EnemyTrack track;
	EnemyRead read;
	read.fields.velocity = { 300, 0, 0 };
	read.moves_every_us = 200 * ms;
	EnemySample first = track.sample(read, 1000 * ms);
	CHECK(first.location.x == 0);

	// Off screen: unmoved within its interval, carried on along its velocity
	EnemySample held = track.sample(read, 1000 * ms + 10 * tick);
	CHECK(held.location.x == Approx(300 * 0.16f));
	CHECK(enemy_change(first, held) == EnemyChange::none);
	// Unmoved past its interval: standing, its leftover velocity gone
	held = track.sample(read, 1000 * ms + 200 * ms + enemy_move_slack_us + tick);
	CHECK(held.location.x == 0);
	CHECK(held.velocity == Vector{});
	CHECK(enemy_change(first, held) == EnemyChange::moved);

	// On screen the game moves it every frame: unmoved is standing at once
	EnemyTrack seen;
	EnemyRead turning;
	turning.fields.velocity = { 300, 0, 0 };
	(void)seen.sample(turning, 1000 * ms);
	turning.fields.yaw = 3;
	turning.fields.location.x = 300 * 0.016f;
	EnemySample turned = seen.sample(turning, 1000 * ms + tick);
	CHECK(turned.yaw_rate == Approx(187.5f));
	turning.fields.velocity = {};
	turned = seen.sample(turning, 1000 * ms + 2 * tick);
	CHECK(turned.yaw == 3);
	CHECK(turned.yaw_rate == 0);
	CHECK(turned.location.x == Approx(300 * 0.016f));

	// A snap is no turn, a step no slope
	turning.fields.yaw = 93;
	turning.fields.velocity = { 300, 0, 0 };
	turning.fields.location.z = 50;
	turned = seen.sample(turning, 1000 * ms + 3 * tick);
	CHECK(turned.yaw_rate == 0);
	CHECK(turned.velocity.z == 0);
	// A slope's climb, from the game's two moves
	turning.fields.location.z = 51;
	turned = seen.sample(turning, 1000 * ms + 4 * tick);
	CHECK(turned.velocity.z == Approx(62.5f));

	// A montage on a mesh that does not tick plays on along its rate; on one that ticks, as read
	EnemyTrack frozen;
	EnemyRead standing;
	standing.fields.montage = 5;
	standing.fields.montage_position = 0.3f;
	standing.fields.montage_rate = 1;
	standing.animated = false;
	(void)frozen.sample(standing, 1000 * ms);
	CHECK(frozen.sample(standing, 1500 * ms).montage_position == Approx(0.8f));
	standing.animated = true;
	CHECK(frozen.sample(standing, 1600 * ms).montage_position == Approx(0.3f));
}

TEST_CASE("the driver's track takes a host time that steps back as no time passed", "[game][motion]")
{
	// A client driver's host time is its clock estimate, which a better round trip may set back
	EnemyTrack track;
	EnemyRead read;
	read.fields.velocity = { 300, 0, 0 };
	read.fields.montage = 5;
	read.fields.montage_position = 0.3f;
	read.fields.montage_rate = 1;
	read.moves_every_us = 200 * ms;
	read.animated = false;
	const EnemySample first = track.sample(read, 1000 * ms);
	const EnemySample back = track.sample(read, 970 * ms);
	CHECK(back.location.x == 0);
	CHECK(back.velocity == first.velocity);
	CHECK(back.montage_position == Approx(0.3f));
	CHECK(enemy_change(first, back) == EnemyChange::none);
}

TEST_CASE("a new driver's first sample is the newest even when its clock is behind", "[game][motion]")
{
	EnemyBuffer buffer;
	EnemySample last;
	last.stamp_us = 1000 * ms;
	buffer.add(last, last.stamp_us);

	EnemySample from_new;
	from_new.stamp_us = 995 * ms;
	from_new.location.x = 40;
	buffer.add(from_new, 1010 * ms);
	CHECK(buffer.samples() == 1);
	buffer.add_from_new_driver(from_new, 1010 * ms);
	REQUIRE(buffer.newest());
	CHECK(buffer.newest()->location.x == 40);

	buffer.trim();
	CHECK(buffer.samples() == 1);
}
