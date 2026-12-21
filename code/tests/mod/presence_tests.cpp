// The rich presence's tracker (mod/presence.hpp): the session's start time and the changes handed to the services.
#include "presence.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace e33;

TEST_CASE("presence: a session's start is when its id was first seen, kept while it stays", "[mod][presence]")
{
	mod::presence::Tracker tracker;
	CHECK(tracker.start(0, 100) == 100); // outside a session: unused
	CHECK(tracker.start(0, 150) == 100);
	CHECK(tracker.start(0xABCD, 200) == 200); // hosting, or a client's accept
	CHECK(tracker.start(0xABCD, 900) == 200); // a reconnect keeps the id
	CHECK(tracker.start(0, 1000) == 1000); // left
	CHECK(tracker.start(0xABCD, 1100) == 1100); // the same session joined again begins anew
	CHECK(tracker.start(0x1234, 1200) == 1200);
}

TEST_CASE("presence: a change is handed on once, the first state always", "[mod][presence]")
{
	mod::presence::Tracker tracker;
	CHECK(tracker.changed(std::nullopt)); // the services start cleared
	CHECK_FALSE(tracker.changed(std::nullopt));

	ui::Presence presence{ .details = "Exploring Lumière with friends",
		.state = "Party of 2",
		.party_id = "0123456789abcdef",
		.party_size = 2,
		.start = 200,
		.steam_lobby = 0 };
	CHECK(tracker.changed(presence));
	CHECK_FALSE(tracker.changed(presence));
	presence.details = "Fighting Lancelier with friends";
	CHECK(tracker.changed(presence));
	presence.steam_lobby = 42;
	CHECK(tracker.changed(presence));
	CHECK(tracker.changed(std::nullopt));
}
