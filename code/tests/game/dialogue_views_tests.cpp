// A dialogue run in its talker's game and seen by every other player, over an in-memory host and two clients.
#include "replication_harness.hpp"

#include "dialogue_views.hpp"

#include <e33/net/serialize.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace e33::game;
using e33::tests::Peer;
using e33::tests::Star;
namespace net = e33::net;

namespace
{

using Notice = DialogueViews::Notice;
using Step = DialogueView::Step;
using ViewKind = DialogueView::Kind;

struct ViewsPeer
{
	ViewsPeer(Peer& peer, const std::uint64_t& now)
		: peer(peer),
		  views(peer.replicator,
			  { .clients_in_game =
					  [this]
				  {
					  return clients;
				  },
				  .host_time_us =
					  [&now]
				  {
					  return now;
				  },
				  .loaded =
					  [this](NetId npc)
				  {
					  return std::ranges::find(loaded, npc) != loaded.end();
				  },
				  .build = [this](net::PlayerId talker, DialogueViews::TextAt at, const DialogueText& text,
							   DialogueView::Gender gender) -> std::expected<std::string, std::string>
				  {
					  built.push_back({ talker, at, text.key, gender });
					  if (building)
					  {
						  building();
					  }
					  if (missing.contains(text.key))
					  {
						  return std::unexpected("no such entry here");
					  }
					  // This machine's language, and the forms of the gender
					  return language + text.key
							 + (gender == DialogueView::Gender::none ? std::string()
																	 : "/" + std::to_string(static_cast<int>(gender)));
				  } })
	{
		peer.replicator.add(views);
		peer.replicator.add_stream(DialogueViews::watch_stream, views);
	}

	// What this machine shows of `talker`, its own included
	[[nodiscard]] std::optional<DialogueView> of(net::PlayerId talker) const
	{
		for (const DialogueViews::Shown& shown : views.view().views)
		{
			if (shown.talker == talker)
			{
				return shown.view;
			}
		}
		return std::nullopt;
	}

	// The entries this machine wrote of its own stream
	[[nodiscard]] std::uint64_t written(std::uint8_t stream) const
	{
		for (const Replicator::StreamView& entry : peer.replicator.view().streams)
		{
			if (entry.own && entry.stream == stream)
			{
				return entry.entries;
			}
		}
		return 0;
	}

	// A text this machine built from its game's data
	struct Built
	{
		net::PlayerId talker = 0;
		DialogueViews::TextAt at;
		std::string key;
		DialogueView::Gender gender = DialogueView::Gender::none;
		friend bool operator==(const Built&, const Built&) = default;
	};

	Peer& peer;
	std::vector<net::PlayerId> clients;
	std::vector<NetId> loaded; // the NPCs loaded here
	std::string language;
	std::vector<Built> built;
	std::set<std::string> missing; // keys this machine's game has not
	std::function<void()> building; // called at each build, before its result
	DialogueViews views;
};

struct ViewsStar
{
	ViewsStar()
	{
		star.join(star.client(0));
		star.join(star.client(1));
		host.clients = { 1, 2 };
		host.language = "en:";
		first.language = "fr:";
		second.language = "ru:";
	}
	std::vector<ViewsPeer*> all()
	{
		return { &host, &first, &second };
	}
	void tick()
	{
		star.deliver();
		for (ViewsPeer* peer : all())
		{
			peer->views.tick();
		}
		star.deliver();
	}
	// Carries the oldest message alone
	void deliver_one()
	{
		const e33::tests::Packet packet = star.wires.packets.front();
		star.wires.packets.pop_front();
		star.find(packet.to)->replicator.message(packet.from, packet.data);
	}
	// The streams at host time `at_us`: each machine's out, then the host's relay of the clients' on to the others
	void stream(std::uint64_t at_us)
	{
		now = at_us;
		for (int round = 0; round < 2; ++round)
		{
			star.tick(now);
			star.deliver();
		}
	}
	Star star;
	std::uint64_t now = 0;
	ViewsPeer host{ star.host, now };
	ViewsPeer first{ star.client(0), now };
	ViewsPeer second{ star.client(1), now };
};

// The NPC of the dialogue `views` watches; none while it watches none
NetId watched_npc(const DialogueViews& views)
{
	const auto watched = views.watched();
	return watched ? watched->view.npc : NetId{};
}

NetId sophie()
{
	return placed_id(L"/Game/Levels/Lumiere/Lumiere_Main.Lumiere_Main:PersistentLevel.BP_NPC_Sophie");
}

NetId guard()
{
	return placed_id(L"/Game/Levels/Lumiere/Lumiere_Main.Lumiere_Main:PersistentLevel.BP_NPC_Guard");
}

// A text with no key, as the talker read it
DialogueText plain(std::string text)
{
	return DialogueText{ .text = std::move(text) };
}

void say(DialogueViews& views, std::string speaker, std::string line)
{
	views.lines(plain(std::move(speaker)), plain(std::move(line)), DialogueView::Gender::none);
}

void offer(DialogueViews& views, const std::vector<std::string>& choices)
{
	std::vector<DialogueText> texts;
	for (const std::string& choice : choices)
	{
		texts.push_back(plain(choice));
	}
	views.choices(texts);
}

// A view whose texts have no key
DialogueView view_of(std::uint32_t number, ViewKind kind, Step step, NetId npc, std::string speaker = {},
	std::string line = {}, const std::vector<std::string>& choices = {}, std::int32_t picked = -1)
{
	DialogueView view{ .number = number,
		.kind = kind,
		.step = step,
		.npc = npc,
		.speaker = plain(std::move(speaker)),
		.line = plain(std::move(line)),
		.picked = picked };
	for (const std::string& choice : choices)
	{
		view.choices.push_back(plain(choice));
	}
	return view;
}

// A text's bytes as written by hand
struct RawText
{
	std::uint8_t source = 0;
	std::string id{};
	std::string key{};
	std::string text{};
};

// A view's bytes as written by hand, any value allowed
struct Raw
{
	std::uint32_t number = 1;
	std::uint8_t kind = 1;
	std::uint8_t step = 1;
	std::uint8_t npc_kind = 0;
	std::uint64_t npc = 0;
	RawText speaker{};
	RawText line{};
	std::uint8_t gender = 255;
	std::vector<RawText> choices{};
	std::int64_t picked = -1;
};

void write(net::Writer& writer, const RawText& text)
{
	constexpr std::size_t any = 1u << 20;
	writer.u8(text.source);
	if (text.source != 0)
	{
		writer.string(text.id, any);
		writer.string(text.key, any);
	}
	writer.string(text.text, any);
}

std::vector<std::byte> bytes_of(const Raw& raw, std::optional<net::PlayerId> talker = std::nullopt)
{
	std::vector<std::byte> out;
	net::Writer writer(out);
	if (talker)
	{
		writer.u8(*talker);
	}
	writer.u32(raw.number);
	writer.u8(raw.kind);
	writer.u8(raw.step);
	writer.u8(raw.npc_kind);
	writer.u64(raw.npc);
	write(writer, raw.speaker);
	write(writer, raw.line);
	writer.u8(raw.gender);
	writer.u8(static_cast<std::uint8_t>(raw.choices.size()));
	for (const RawText& choice : raw.choices)
	{
		write(writer, choice);
	}
	writer.svarint(raw.picked);
	return out;
}

} // namespace

TEST_CASE(
	"a dialogue's view reaches every other player at each change, the newest in place of the last", "[game][dialogue]")
{
	ViewsStar s;
	s.host.views.dialogue_started(sophie());
	s.star.deliver();
	for (ViewsPeer* peer : { &s.first, &s.second })
	{
		const auto shown = peer->of(net::host_player);
		REQUIRE(shown);
		CHECK(*shown == view_of(1, ViewKind::dialogue, Step::line, sophie()));
		CHECK(peer->views.talking(net::host_player));
	}

	say(s.host.views, "Sophie", "Gustave! You came.");
	offer(s.host.views, std::vector<std::string>{ "I did.", "Of course." });
	s.star.deliver();
	DialogueView choosing = view_of(
		1, ViewKind::dialogue, Step::choice, sophie(), "Sophie", "Gustave! You came.", { "I did.", "Of course." }, -1);
	CHECK(s.first.of(net::host_player) == choosing);
	CHECK(s.second.of(net::host_player) == choosing);

	// The pick, shown with the choices until the next line
	s.host.views.choice_made(1);
	s.star.deliver();
	choosing.picked = 1;
	CHECK(s.first.of(net::host_player) == choosing);
	say(s.host.views, "Sophie", "Then let's go.");
	s.star.deliver();
	CHECK(s.second.of(net::host_player)
		  == view_of(1, ViewKind::dialogue, Step::line, sophie(), "Sophie", "Then let's go."));

	s.host.views.dialogue_ended();
	s.star.deliver();
	const DialogueView ended = view_of(1, ViewKind::dialogue, Step::ended, sophie());
	CHECK(s.first.of(net::host_player) == ended);
	CHECK_FALSE(s.first.views.talking(net::host_player));
	CHECK(s.host.views.view().sent == 6);
	CHECK(s.second.views.view().received == 6);

	// Nothing changed, nothing sent
	s.host.views.dialogue_ended();
	s.host.views.choice_made(0);
	s.star.deliver();
	CHECK(s.host.views.view().sent == 6);

	// A client's: through the host to the other, its own echo not taken as another's
	s.first.views.dialogue_started(guard());
	say(s.first.views, "Guard", "Halt.");
	s.star.deliver();
	const DialogueView halt = view_of(1, ViewKind::dialogue, Step::line, guard(), "Guard", "Halt.");
	CHECK(s.host.of(1) == halt);
	CHECK(s.second.of(1) == halt);
	CHECK(s.host.views.talking(1));
	const auto first = s.first.views.view();
	CHECK(first.views.size() == 2);
	CHECK(first.received == 6);
	CHECK(first.sent == 2);

	// The next is told from the last by its number
	s.first.views.dialogue_ended();
	s.first.views.dialogue_started(guard());
	s.star.deliver();
	CHECK(s.second.of(1)->number == 2);
}

TEST_CASE("a question begins at an overlay call with no dialogue and ends with its pick; inside a dialogue it is part "
		  "of it",
	"[game][dialogue]")
{
	ViewsStar s;
	say(s.first.views, "", "Rest here?");
	offer(s.first.views, std::vector<std::string>{ "Yes", "No" });
	s.star.deliver();
	const DialogueView asked = view_of(1, ViewKind::question, Step::choice, {}, "", "Rest here?", { "Yes", "No" });
	CHECK(s.host.of(1) == asked);
	CHECK(s.second.of(1) == asked);

	// The pick goes first, then the end
	const auto received = s.second.views.view().received;
	s.first.views.choice_made(0);
	s.deliver_one();
	auto picked = asked;
	picked.picked = 0;
	CHECK(s.host.of(1) == picked);
	s.star.deliver();
	CHECK(s.second.views.view().received == received + 2);
	CHECK(s.second.of(1) == view_of(1, ViewKind::question, Step::ended, {}));
	CHECK_FALSE(s.host.views.talking(1));

	s.second.views.dialogue_started(sophie());
	say(s.second.views, "Sophie", "Ready?");
	offer(s.second.views, std::vector<std::string>{ "Yes" });
	s.second.views.choice_made(0);
	s.star.deliver();
	const auto inside = s.first.of(2);
	REQUIRE(inside);
	CHECK(inside->kind == ViewKind::dialogue);
	CHECK(inside->step == Step::choice);
	CHECK(inside->picked == 0);
	CHECK(s.first.views.talking(2));
}

TEST_CASE("a dialogue's texts lose their tags and escapes and are cut on a character's boundary", "[game][dialogue]")
{
	CHECK(dialogue_text("<Emphasis>Hello</>, <img id=\"Lumina\"/>world", 64) == "Hello, world");
	CHECK(dialogue_text("a < b and c > d", 64) == "a < b and c > d");
	CHECK(dialogue_text("<Unclosed and <b>x</>", 64) == "<Unclosed and x");
	CHECK(dialogue_text("&lt;3 &amp; &quot;yes&quot; &nbsp;", 64) == "<3 & \"yes\" &nbsp;");
	CHECK(dialogue_text("a\xC3\xA9", 2) == "a");
	CHECK(dialogue_text("a\xC3\xA9", 3) == "a\xC3\xA9");
	CHECK(dialogue_text("a\xE2\x82\xAC", 3) == "a");
	CHECK(dialogue_text("<b>12345</>", 3) == "123");
	CHECK(dialogue_text(std::string(2000, 'x'), max_dialogue_line) == std::string(max_dialogue_line, 'x'));

	// As the view carries them: at most 8 choices, each text at its limit
	ViewsStar s;
	s.host.views.dialogue_started(sophie());
	say(s.host.views, std::string(100, 's'), "<Emphasis>Look</> out.");
	std::vector<std::string> many;
	for (int i = 0; i < 10; ++i)
	{
		many.push_back(std::string(300, static_cast<char>('a' + i)));
	}
	offer(s.host.views, many);
	s.star.deliver();
	const auto shown = s.first.of(net::host_player);
	REQUIRE(shown);
	CHECK(shown->speaker.text == std::string(max_dialogue_name, 's'));
	CHECK(shown->line.text == "Look out.");
	REQUIRE(shown->choices.size() == max_dialogue_choices);
	CHECK(shown->choices[7].text == std::string(max_dialogue_choice, 'h'));
	s.host.views.choice_made(9);
	s.star.deliver();
	CHECK(s.first.of(net::host_player)->picked == -1);
}

TEST_CASE("a dialogue's steps of its own show, then its lines go on", "[game][dialogue]")
{
	ViewsStar s;
	// Outside a dialogue none shows
	s.host.views.step_started(Step::trading);
	s.host.views.choice_made(0);
	s.star.deliver();
	CHECK_FALSE(s.first.of(net::host_player));
	CHECK(s.host.views.view().sent == 0);

	s.host.views.dialogue_started(sophie());
	say(s.host.views, "Merchant", "Take a look.");
	offer(s.host.views, std::vector<std::string>{ "Trade", "Leave" });
	s.host.views.choice_made(0);
	s.host.views.step_started(Step::trading);
	s.star.deliver();
	CHECK(s.first.of(net::host_player)
		  == view_of(1, ViewKind::dialogue, Step::trading, sophie(), "Merchant", "Take a look."));

	// Only the three steps of its own are steps; a line is not ended by a step's end
	const auto sent = s.host.views.view().sent;
	s.host.views.step_started(Step::choice);
	s.host.views.step_started(Step::ended);
	CHECK(s.host.views.view().sent == sent);
	s.host.views.step_ended();
	s.star.deliver();
	CHECK(s.second.of(net::host_player)->step == Step::line);
	CHECK(s.second.of(net::host_player)->line.text == "Take a look.");
	s.host.views.step_ended();
	CHECK(s.host.views.view().sent == sent + 1);

	for (const Step step : { Step::characters, Step::battle })
	{
		s.host.views.step_started(step);
		s.star.deliver();
		CHECK(s.first.of(net::host_player)->step == step);
		s.host.views.step_ended();
	}
	s.star.deliver();
	CHECK(s.first.of(net::host_player)->step == Step::line);
}

TEST_CASE(
	"this machine's own dialogue writes as its own outside its battle step, a shared battle or not", "[game][dialogue]")
{
	ViewsStar s;
	CHECK_FALSE(s.host.views.talking_outside_battle());
	s.host.views.dialogue_started(sophie());
	say(s.host.views, "Merchant", "Take a look.");
	s.star.deliver();
	CHECK(s.host.views.talking_outside_battle());
	// Another player's dialogue is not this machine's
	CHECK_FALSE(s.first.views.talking_outside_battle());

	// A shared battle may start over the merchant window; its close and the dialogue's end come in the battle
	s.host.views.step_started(Step::trading);
	CHECK(s.host.views.talking_outside_battle());
	s.host.views.step_ended();
	CHECK(s.host.views.talking_outside_battle());

	// The dialogue's own battle writes as that battle
	s.host.views.step_started(Step::battle);
	CHECK_FALSE(s.host.views.talking_outside_battle());
	s.host.views.step_ended();
	CHECK(s.host.views.talking_outside_battle());

	s.host.views.dialogue_ended();
	CHECK_FALSE(s.host.views.talking_outside_battle());
}

TEST_CASE("pressing an NPC starts watching its dialogue unless already watching one", "[game][dialogue]")
{
	ViewsStar s;
	s.host.views.dialogue_started(sophie());
	s.star.deliver();
	CHECK(s.first.views.press(sophie()) == net::host_player);
	CHECK(s.first.views.watching() == net::host_player);
	CHECK(watched_npc(s.first.views) == sophie());
	CHECK(watched_npc(s.second.views) == NetId{});
	CHECK(s.first.views.take_notices().empty());
	CHECK(s.first.views.view().watches == 1);
	CHECK(s.first.views.view().refused == 0);
	CHECK_FALSE(s.first.views.press(guard()));
	CHECK_FALSE(s.first.views.press(NetId{}));
	// Its own talker presses on
	CHECK_FALSE(s.host.views.press(sophie()));
	CHECK_FALSE(s.host.views.watching());

	s.second.views.dialogue_started(guard());
	s.star.deliver();
	CHECK(s.host.views.press(guard()) == 2);
	CHECK(s.host.views.watching() == 2);
	CHECK(watched_npc(s.host.views) == guard());
	// One watch at a time: the press is still skipped
	CHECK(s.first.views.press(guard()) == 2);
	CHECK(s.first.views.take_notices() == std::vector{ Notice{ Notice::Kind::busy, 2 } });
	CHECK(s.first.views.view().refused == 1);
	CHECK(s.first.views.watching() == net::host_player);

	s.host.views.dialogue_ended();
	s.star.deliver();
	CHECK_FALSE(s.first.views.watching());
	CHECK(watched_npc(s.first.views) == NetId{});
	CHECK_FALSE(s.first.views.press(sophie()));

	// An NPC with no placed ID is never watched
	s.first.views.dialogue_started(NetId{});
	s.star.deliver();
	CHECK_FALSE(s.second.views.press(NetId{}));
	CHECK_FALSE(s.second.views.watching());
}

TEST_CASE("a watch reaches its talker, which learns every player watching its dialogue", "[game][dialogue]")
{
	ViewsStar s;
	s.first.views.dialogue_started(sophie());
	s.stream(1'000'000);
	// Nobody watches yet
	CHECK(s.first.views.watched_by().empty());

	REQUIRE(s.second.views.press(sophie()) == 1);
	s.stream(1'016'000);
	CHECK(s.first.views.watched_by() == std::vector<net::PlayerId>{ 2 });
	CHECK(s.host.views.watched_by().empty());
	const auto view = s.host.views.view();
	CHECK(view.watchers == std::vector{ DialogueViews::Watcher{ 2, 1 } });
	CHECK(s.second.views.view().watchers == view.watchers);

	// The host joins it too: the talker knows both
	REQUIRE(s.host.views.press(sophie()) == 1);
	s.stream(1'032'000);
	CHECK(s.first.views.watched_by() == std::vector<net::PlayerId>{ 0, 2 });

	// Both leave
	s.host.views.stop_watching();
	s.second.views.stop_watching();
	s.stream(1'048'000);
	s.stream(1'064'000);
	CHECK(s.first.views.watched_by().empty());

	// Watched again
	REQUIRE(s.second.views.press(sophie()) == 1);
	s.stream(1'080'000);
	CHECK(s.first.views.watched_by() == std::vector<net::PlayerId>{ 2 });

	// Only a dialogue under way is watched
	s.first.views.dialogue_ended();
	s.star.deliver();
	CHECK_FALSE(s.second.views.watching());
	CHECK(s.first.views.watched_by().empty());
}

TEST_CASE("a watch ends at its talker's end or leave, a map change, a dialogue here, a start over and the leave",
	"[game][dialogue]")
{
	ViewsStar s;
	const auto watch = [&](ViewsPeer& watcher, net::PlayerId talker)
	{
		REQUIRE(watcher.views.press(talker == net::host_player ? sophie() : guard()) == talker);
		REQUIRE(watcher.views.watching() == talker);
	};
	s.host.views.dialogue_started(sophie());
	s.first.views.dialogue_started(guard());
	s.star.deliver();

	watch(s.second, net::host_player);
	s.second.views.world_changed();
	CHECK_FALSE(s.second.views.watching());

	watch(s.second, net::host_player);
	s.second.views.dialogue_started(NetId{});
	CHECK_FALSE(s.second.views.watching());
	s.second.views.dialogue_ended();

	// A question here too
	watch(s.second, net::host_player);
	say(s.second.views, "", "Rest here?");
	CHECK_FALSE(s.second.views.watching());
	s.second.views.choice_made(0);

	watch(s.second, net::host_player);
	s.second.views.reset();
	CHECK_FALSE(s.second.views.watching());
	say(s.host.views, "Sophie", "Still here.");
	say(s.first.views, "Guard", "Halt.");
	s.star.deliver();

	watch(s.second, net::host_player);
	s.second.views.stop_watching();
	CHECK_FALSE(s.second.views.watching());
	CHECK(s.second.views.view().watches == 5);

	// A talker's next dialogue is another, though its end never came
	watch(s.second, net::host_player);
	s.star.host.replicator.emit(s.host.views, 1,
		bytes_of(Raw{ .number = 9, .npc_kind = static_cast<std::uint8_t>(sophie().kind), .npc = sophie().value },
			net::host_player));
	s.star.deliver();
	CHECK(s.second.of(net::host_player)->number == 9);
	CHECK_FALSE(s.second.views.watching());

	// Its talker leaves: the host ends its view, the other client forgets it
	watch(s.host, 1);
	watch(s.second, 1);
	s.star.host.replicator.player_left(1);
	CHECK_FALSE(s.host.views.watching());
	s.second.views.player_left(1);
	CHECK_FALSE(s.second.views.watching());
}

TEST_CASE("a player with no character watches the dialogues of the player it follows by itself, the next one again "
		  "after a leave",
	"[game][dialogue]")
{
	ViewsStar s;
	ViewsPeer& watcher = s.second;
	watcher.loaded = { sophie() };
	watcher.views.follow(net::host_player);
	s.tick();
	CHECK_FALSE(watcher.views.watching());

	// At the dialogue's start it joins; a player that follows nobody watches nothing
	s.host.views.dialogue_started(sophie());
	say(s.host.views, "Sophie", "Gustave!");
	s.star.deliver();
	CHECK(watcher.views.watching() == net::host_player);
	CHECK(watcher.views.watch_followed());
	CHECK(watched_npc(watcher.views) == sophie());
	CHECK(watcher.views.view().watches == 1);
	CHECK_FALSE(s.first.views.watching());

	// The leave holds for this dialogue, not the next
	watcher.views.stop_watching();
	s.tick();
	CHECK_FALSE(watcher.views.watching());
	s.host.views.dialogue_ended();
	s.tick();
	s.host.views.dialogue_started(sophie());
	s.star.deliver();
	CHECK(watcher.views.watching() == net::host_player);
	CHECK(watcher.views.view().watches == 2);

	// Following another player ends it; that player's dialogue under way is joined once its NPC loads here
	s.first.views.dialogue_started(guard());
	s.star.deliver();
	watcher.views.follow(1);
	CHECK_FALSE(watcher.views.watching());
	s.tick();
	CHECK_FALSE(watcher.views.watching());
	watcher.loaded.push_back(guard());
	s.tick();
	CHECK(watcher.views.watching() == 1);
	CHECK(watched_npc(watcher.views) == guard());
	// Given a character, it follows nobody
	watcher.views.follow(std::nullopt);
	CHECK_FALSE(watcher.views.watching());
	s.tick();
	CHECK_FALSE(watcher.views.watching());
	s.first.views.dialogue_ended();
	s.host.views.dialogue_ended();
	s.tick();

	// Neither a question nor a dialogue with an NPC that has no placed ID
	watcher.views.follow(net::host_player);
	say(s.host.views, "", "Rest here?");
	s.tick();
	CHECK(watcher.of(net::host_player)->kind == ViewKind::question);
	CHECK_FALSE(watcher.views.watching());
	s.host.views.choice_made(0);
	s.host.views.dialogue_started(NetId{});
	s.tick();
	CHECK_FALSE(watcher.views.watching());
	s.host.views.dialogue_ended();
	s.tick();

	// Not over a dialogue of its own, joined once that ends
	watcher.views.dialogue_started(NetId{});
	s.host.views.dialogue_started(sophie());
	s.tick();
	CHECK_FALSE(watcher.views.watching());
	watcher.views.dialogue_ended();
	s.tick();
	CHECK(watcher.views.watching() == net::host_player);
	s.host.views.dialogue_ended();
	s.tick();
	CHECK_FALSE(watcher.views.watching());

	// A watch begun by a press is not the following's: it stays through a change of whom this machine follows, and
	// keeps the followed player's dialogue out
	s.first.views.dialogue_started(guard());
	s.star.deliver();
	REQUIRE(watcher.views.press(guard()) == 1);
	CHECK_FALSE(watcher.views.watch_followed());
	watcher.views.follow(std::nullopt);
	watcher.views.follow(net::host_player);
	s.host.views.dialogue_started(sophie());
	s.tick();
	CHECK(watcher.views.watching() == 1);
	// Its end hands over to the followed player's dialogue
	s.first.views.dialogue_ended();
	s.tick();
	CHECK(watcher.views.watching() == net::host_player);
	CHECK(watcher.views.watch_followed());
}

TEST_CASE("the leave of a followed player's dialogue holds through the replication's start over", "[game][dialogue]")
{
	ViewsStar s;
	ViewsPeer& watcher = s.second;
	watcher.loaded = { sophie() };
	watcher.views.follow(net::host_player);
	s.host.views.dialogue_started(sophie());
	s.star.deliver();
	REQUIRE(watcher.views.watching() == net::host_player);
	watcher.views.stop_watching();

	// The view is unknown here until its next change
	watcher.views.reset();
	s.tick();
	say(s.host.views, "Sophie", "Gustave!");
	s.tick();
	REQUIRE(watcher.of(net::host_player));
	CHECK_FALSE(watcher.views.watching());
	s.host.views.dialogue_ended();
	s.tick();
	s.host.views.dialogue_started(sophie());
	s.star.deliver();
	CHECK(watcher.views.watching() == net::host_player);
}

TEST_CASE("a talker that leaves takes its view with it, and a client out of the host's game ends its own there",
	"[game][dialogue]")
{
	ViewsStar s;
	s.first.views.dialogue_started(sophie());
	s.star.deliver();
	CHECK(s.host.views.talking(1));
	CHECK(s.second.views.talking(1));
	s.star.host.replicator.player_left(1);
	s.star.deliver();
	CHECK_FALSE(s.host.views.talking(1));
	CHECK_FALSE(s.host.of(1));
	CHECK(s.second.of(1)->step == Step::ended);
	CHECK_FALSE(s.second.views.press(sophie()));

	// Sent a snapshot: its dialogue is gone with its game
	s.second.views.dialogue_started(guard());
	s.star.deliver();
	CHECK(s.host.views.talking(2));
	s.host.clients = { 1 };
	s.tick();
	CHECK_FALSE(s.host.views.talking(2));
	CHECK(s.first.of(2)->step == Step::ended);

	// A view under way from a client out of the game is dropped; its end still goes
	say(s.second.views, "Guard", "Halt.");
	s.star.deliver();
	CHECK_FALSE(s.host.views.talking(2));
	CHECK(s.first.of(2)->step == Step::ended);
	s.host.clients = { 1, 2 };
	s.second.views.dialogue_ended();
	s.star.deliver();
	CHECK(s.host.of(2)->step == Step::ended);
}

TEST_CASE(
	"a view the replication cannot carry goes whole once it can; a map change ends a dialogue here", "[game][dialogue]")
{
	ViewsStar s;
	s.host.views.dialogue_started(guard());
	s.first.views.dialogue_started(sophie());
	say(s.first.views, "Sophie", "Hello.");
	s.star.deliver();
	CHECK(s.first.of(net::host_player));
	const DialogueView hello = view_of(1, ViewKind::dialogue, Step::line, sophie(), "Sophie", "Hello.");
	Peer& client = s.star.client(0);
	const auto rejoin = [&]
	{
		client.replicator.cut_received(s.star.host.replicator.cut());
		CHECK_FALSE(s.first.of(net::host_player));
		s.star.deliver();
		client.replicator.in_game();
		s.host.clients = { 1, 2 };
		s.tick();
	};

	// A client starting over from the host's snapshot, out of its game meanwhile: its view, unchanged, goes again
	client.replicator.hold();
	s.host.clients = { 2 };
	s.tick();
	CHECK_FALSE(s.host.views.talking(1));
	rejoin();
	CHECK(s.host.of(1) == hello);
	CHECK(s.second.of(1) == hello);

	// What changes while it cannot be carried goes once it can
	client.replicator.hold();
	say(s.first.views, "Sophie", "Again.");
	s.tick();
	CHECK(s.host.of(1) == hello);
	rejoin();
	CHECK(s.host.of(1)->line.text == "Again.");
	CHECK(s.second.of(1)->line.text == "Again.");
	s.tick();
	CHECK(s.first.views.view().sent == 4);

	s.first.views.world_changed();
	s.star.deliver();
	CHECK_FALSE(s.first.views.talking(1));
	CHECK(s.host.of(1)->step == Step::ended);
}

TEST_CASE("a malformed view is dropped and counted", "[game][dialogue]")
{
	ViewsStar s;
	const auto request = [&](const std::vector<std::byte>& payload, std::uint8_t type = 1)
	{
		REQUIRE(s.star.client(0).replicator.request(s.first.views, type, payload));
		s.star.deliver();
	};
	const Raw valid{ .npc_kind = 1,
		.npc = 7,
		.speaker = { .text = "Sophie" },
		.line = { .text = "Hi." },
		.choices = { { .text = "Yes" }, { .text = "No" } } };
	const std::vector<Raw> bad{
		Raw{ .kind = 0 },
		Raw{ .kind = 3 },
		Raw{ .step = 6 },
		Raw{ .npc_kind = 7 },
		Raw{ .speaker = { .text = std::string(max_dialogue_name + 1, 's') } },
		Raw{ .line = { .text = std::string(max_dialogue_line + 1, 'l') } },
		Raw{ .choices = { { .text = std::string(max_dialogue_choice + 1, 'c') } } },
		Raw{ .choices = std::vector<RawText>(max_dialogue_choices + 1, { .text = "c" }) },
		Raw{ .choices = { { .text = "Yes" }, { .text = "No" } }, .picked = 2 },
		Raw{ .picked = -2 },
		// Dialogue texts
		Raw{ .line = { .source = 3, .id = "ST", .key = "k" } },
		Raw{ .line = { .source = 1, .id = "", .key = "k" } },
		Raw{ .line = { .source = 1, .id = std::string(max_dialogue_text_id + 1, 't'), .key = "k" } },
		Raw{ .speaker = { .source = 2, .id = "", .key = "" } },
		Raw{ .choices = { { .source = 2, .key = std::string(max_dialogue_text_key + 1, 'k') } } },
		Raw{ .gender = 3 },
		Raw{ .gender = 254 },
	};
	for (const Raw& raw : bad)
	{
		request(bytes_of(raw));
	}
	auto left_over = bytes_of(valid);
	left_over.push_back(std::byte{ 0 });
	request(left_over);
	request(bytes_of(valid), 2);
	CHECK(s.host.views.view().malformed == bad.size() + 2);
	CHECK_FALSE(s.host.views.talking(1));

	request(bytes_of(valid));
	CHECK(
		s.host.of(1)
		== view_of(1, ViewKind::dialogue, Step::line, NetId{ Kind::placed, 7 }, "Sophie", "Hi.", { "Yes", "No" }, -1));
	CHECK(s.second.of(1) == s.host.of(1));
	// At their bounds, a localized text's namespace empty
	auto keyed = valid;
	keyed.line = { .source = 1,
		.id = std::string(max_dialogue_text_id, 't'),
		.key = std::string(max_dialogue_text_key, 'k'),
		.text = "Hi." };
	keyed.speaker = { .source = 2, .id = "", .key = "k", .text = "Sophie" };
	keyed.gender = 2;
	request(bytes_of(keyed));
	CHECK(s.host.of(1)->line.source == DialogueText::Source::table);
	CHECK(s.host.of(1)->speaker.key == "k");
	CHECK(s.host.of(1)->gender == DialogueView::Gender::neuter);
	CHECK(s.host.views.view().malformed == bad.size() + 2);

	// From the host
	s.star.host.replicator.emit(s.host.views, 1, bytes_of(Raw{ .step = 9 }, net::host_player));
	s.star.host.replicator.emit(s.host.views, 1, bytes_of(valid));
	s.star.deliver();
	CHECK(s.first.views.view().malformed == 2);
	CHECK(s.second.views.view().malformed == 2);
	CHECK_FALSE(s.first.views.talking(net::host_player));
}

TEST_CASE("a malformed watch entry is dropped and counted", "[game][dialogue]")
{
	ViewsStar s;
	DialogueViews& views = s.host.views;
	const NetId first = player_id(1);
	const auto watch = [&](const std::vector<std::byte>& bytes)
	{
		views.on_state(first, DialogueViews::watch_stream, bytes, 1'000);
	};

	watch({});
	watch(e33::tests::bytes_of({ 0, 0 }));
	watch(e33::tests::bytes_of({ 1 })); // a player watching itself
	CHECK(views.view().malformed == 3);
	CHECK(views.view().watchers.empty());

	watch(e33::tests::bytes_of({ 2 }));
	CHECK(views.view().watchers == std::vector{ DialogueViews::Watcher{ 1, 2 } });
	watch(e33::tests::bytes_of({ DialogueViews::no_talker }));
	CHECK(views.view().watchers.empty());
	CHECK(views.view().malformed == 3);
}

namespace
{

const std::string names_table = "/Game/StringTables/ST_Characters_Name.ST_Characters_Name";
const std::string lumiere_table = "/Game/StringTables/Dialogs/ST_DS_Lumiere.ST_DS_Lumiere";

DialogueText entry(const std::string& table, std::string key, std::string text)
{
	return DialogueText{
		.source = DialogueText::Source::table, .id = table, .key = std::move(key), .text = std::move(text)
	};
}

using Part = DialogueViews::TextAt::Part;
using Gender = DialogueView::Gender;

} // namespace

TEST_CASE("a dialogue's texts go with their keys and every other machine shows them as its own game builds them",
	"[game][dialogue]")
{
	ViewsStar s;
	s.first.views.dialogue_started(sophie());
	s.first.views.lines(
		entry(names_table, "Sophie", "Sophie"), entry(lumiere_table, "Line_01", "Gustave!"), Gender::feminine);
	const DialogueText localized{
		.source = DialogueText::Source::localized, .id = "", .key = "4F2A9C1E", .text = "Of course."
	};
	s.first.views.choices(std::vector{ entry(lumiere_table, "Choice_01", "I did."), localized, plain("Later.") });
	s.star.deliver();

	// The host and the other client each build every keyed text, the line with the talker's gender
	for (ViewsPeer* peer : { &s.host, &s.second })
	{
		const auto shown = peer->of(1);
		REQUIRE(shown);
		CHECK(shown->speaker.text == peer->language + "Sophie");
		CHECK(shown->line.text == peer->language + "Line_01/1");
		REQUIRE(shown->choices.size() == 3);
		CHECK(shown->choices[0].text == peer->language + "Choice_01");
		CHECK(shown->choices[1].text == peer->language + "4F2A9C1E");
		// No key: as sent, never built
		CHECK(shown->choices[2].text == "Later.");
		// The keys as they came
		CHECK(shown->line.source == DialogueText::Source::table);
		CHECK(shown->line.id == lumiere_table);
		CHECK(shown->line.key == "Line_01");
		CHECK(shown->gender == Gender::feminine);
		CHECK(shown->choices[1].source == DialogueText::Source::localized);
		CHECK(peer->built.size() == 4);
		CHECK(peer->built[1] == ViewsPeer::Built{ 1, { Part::line }, "Line_01", Gender::feminine });
		CHECK(peer->built[3] == ViewsPeer::Built{ 1, { Part::choice, 1 }, "4F2A9C1E", Gender::none });
	}
	// The talker's own is built nowhere here: its player reads it in the game's overlay
	CHECK(s.first.built.empty());
	CHECK(s.first.of(1)->line.text == "Gustave!");

	// The host relays the client's strings, not what it built: the other client shows the talker's where it cannot
	// build the text
	s.second.missing = { "Line_02" };
	s.first.views.lines(
		entry(names_table, "Sophie", "Sophie"), entry(lumiere_table, "Line_02", "Again."), Gender::feminine);
	s.star.deliver();
	CHECK(s.host.of(1)->line.text == "en:Line_02/1");
	CHECK(s.second.of(1)->line.text == "Again.");
	CHECK(s.second.views.view().unbuilt == 1);
	CHECK(s.host.views.view().unbuilt == 0);
}

TEST_CASE("the host relays a client's view before it builds its texts", "[game][dialogue]")
{
	ViewsStar s;
	s.first.views.dialogue_started(sophie());
	s.star.deliver();
	// A build may load a string table blocking: the other client's copy is on its way by then
	std::vector<bool> relayed;
	s.host.building = [&]
	{
		relayed.push_back(std::ranges::any_of(s.star.wires.packets,
			[](const e33::tests::Packet& packet)
			{
				return packet.to == 2;
			}));
	};
	s.first.views.lines(
		entry(names_table, "Sophie", "Sophie"), entry(lumiere_table, "Line_01", "Gustave!"), Gender::feminine);
	s.star.deliver();
	CHECK(relayed == std::vector{ true, true });
	CHECK(s.second.of(1)->line.text == "ru:Line_01/1");
}

TEST_CASE("a text is built again only when its key or a line's gender changes", "[game][dialogue]")
{
	ViewsStar s;
	ViewsPeer& seen = s.first;
	s.host.views.dialogue_started(sophie());
	s.star.deliver();
	CHECK(seen.built.empty());

	s.host.views.lines(
		entry(names_table, "Sophie", "Sophie"), entry(lumiere_table, "Line_01", "Gustave!"), Gender::masculine);
	s.star.deliver();
	CHECK(seen.built.size() == 2);

	// A choice step keeps the line, and the pick changes no text
	s.host.views.choices(
		std::vector{ entry(lumiere_table, "Choice_01", "Yes"), entry(lumiere_table, "Choice_02", "No") });
	s.star.deliver();
	CHECK(seen.built.size() == 4);
	s.host.views.choice_made(1);
	s.star.deliver();
	CHECK(seen.built.size() == 4);
	CHECK(seen.of(net::host_player)->line.text == "fr:Line_01/0");
	CHECK(seen.of(net::host_player)->choices[1].text == "fr:Choice_02");

	// The same speaker, a new line
	s.host.views.lines(
		entry(names_table, "Sophie", "Sophie"), entry(lumiere_table, "Line_02", "Then go."), Gender::masculine);
	s.star.deliver();
	REQUIRE(seen.built.size() == 5);
	CHECK(seen.built.back().at.part == Part::line);
	CHECK(seen.of(net::host_player)->speaker.text == "fr:Sophie");

	// The same line in another walker's forms
	s.host.views.lines(
		entry(names_table, "Sophie", "Sophie"), entry(lumiere_table, "Line_02", "Then go."), Gender::feminine);
	s.star.deliver();
	REQUIRE(seen.built.size() == 6);
	CHECK(seen.of(net::host_player)->line.text == "fr:Line_02/1");

	// A line with no key replaces the built one as sent
	say(s.host.views, "Sophie", "3 tokens left.");
	s.star.deliver();
	CHECK(seen.built.size() == 6);
	CHECK(seen.of(net::host_player)->speaker.text == "Sophie");
	CHECK(seen.of(net::host_player)->line.text == "3 tokens left.");

	// A text not built keeps the talker's string until its key changes, counted once
	seen.missing = { "Line_03" };
	s.host.views.lines(
		entry(names_table, "Sophie", "Sophie"), entry(lumiere_table, "Line_03", "Wait."), Gender::feminine);
	s.host.views.choices(std::vector{ entry(lumiere_table, "Choice_01", "Yes") });
	s.star.deliver();
	CHECK(seen.of(net::host_player)->line.text == "Wait.");
	CHECK(seen.views.view().unbuilt == 1);

	// Another dialogue's first line is built though its key is the last one's
	seen.missing.clear();
	s.host.views.dialogue_ended();
	s.host.views.dialogue_started(sophie());
	s.host.views.lines(
		entry(names_table, "Sophie", "Sophie"), entry(lumiere_table, "Line_03", "Wait."), Gender::feminine);
	s.star.deliver();
	CHECK(seen.of(net::host_player)->line.text == "fr:Line_03/1");
}

TEST_CASE(
	"each text of another player's view says whether it shows built here, the watched one's too", "[game][dialogue]")
{
	ViewsStar s;
	ViewsPeer& seen = s.first;
	const auto built_of = [&]
	{
		for (const DialogueViews::Shown& shown : seen.views.view().views)
		{
			if (shown.talker == net::host_player)
			{
				return shown.built;
			}
		}
		return DialogueViews::Built{};
	};
	s.host.views.dialogue_started(sophie());
	seen.missing = { "Choice_02" };
	s.host.views.lines(
		entry(names_table, "Sophie", "Sophie"), entry(lumiere_table, "Line_01", "Gustave!"), Gender::masculine);
	s.host.views.choices(std::vector{
		entry(lumiere_table, "Choice_01", "Yes"), entry(lumiere_table, "Choice_02", "No"), plain("Later.") });
	s.star.deliver();
	CHECK(built_of() == DialogueViews::Built{ true, true, { true, false, false } });

	CHECK_FALSE(seen.views.watched());
	REQUIRE(seen.views.press(sophie()) == net::host_player);
	auto watched = seen.views.watched();
	REQUIRE(watched);
	CHECK(watched->talker == net::host_player);
	CHECK(watched->view.line.text == "fr:Line_01/0");
	CHECK(watched->view.choices[1].text == "No");
	CHECK(watched->built == DialogueViews::Built{ true, true, { true, false, false } });

	// Kept with its text while the key stays: the pick
	s.host.views.choice_made(0);
	s.star.deliver();
	CHECK(built_of() == DialogueViews::Built{ true, true, { true, false, false } });

	// A text with no key after a built one at its place, and the choices gone past it
	s.host.views.choices(std::vector{ plain("Yes") });
	s.star.deliver();
	CHECK(built_of() == DialogueViews::Built{ true, true, { false } });
	say(s.host.views, "Sophie", "3 tokens left.");
	s.star.deliver();
	CHECK(built_of() == DialogueViews::Built{ false, false, {} });
	watched = seen.views.watched();
	REQUIRE(watched);
	CHECK(watched->view.line.text == "3 tokens left.");
	CHECK(watched->built == DialogueViews::Built{});

	// None once the watch is over
	seen.views.stop_watching();
	CHECK_FALSE(seen.views.watched());
}

TEST_CASE("the talker sends a key out of its bounds as no key, and a gender out of range as none", "[game][dialogue]")
{
	ViewsStar s;
	s.host.views.dialogue_started(sophie());
	s.host.views.lines(entry("", "Sophie", "Sophie"),
		entry(lumiere_table, std::string(max_dialogue_text_key + 1, 'k'), "Gustave!"), static_cast<Gender>(7));
	s.host.views.choices(std::vector{ entry(std::string(max_dialogue_text_id + 1, 't'), "Choice_01", "Yes"),
		DialogueText{ .source = DialogueText::Source::localized, .id = "", .key = "", .text = "No" } });
	s.star.deliver();
	const auto shown = s.first.of(net::host_player);
	REQUIRE(shown);
	CHECK(shown->speaker == plain("Sophie"));
	CHECK(shown->line == plain("Gustave!"));
	CHECK(shown->gender == Gender::none);
	CHECK(shown->choices == std::vector{ plain("Yes"), plain("No") });
	CHECK(s.first.built.empty());
}

// --- A watched dialogue's scene, one to one ---

namespace
{

using Placement = SceneShot::Placement;
using How = ScenePlace::How;
using SceneKind = SceneEvent::Kind;

// The host's dialogue watched by `second`, the host knowing it and the state delivered
void watch_host(ViewsStar& s)
{
	s.host.views.dialogue_started(sophie());
	s.star.deliver();
	REQUIRE(s.second.views.press(sophie()) == net::host_player);
	s.stream(1'000'000);
	REQUIRE(s.host.views.watched_by() == std::vector<net::PlayerId>{ 2 });
	s.tick();
}

SceneShot cine_shot(NetId owner)
{
	SceneShot shot;
	shot.placement = Placement::owner;
	shot.owner = owner;
	shot.transform = { { 100, 200, 50 }, { 0, 30, 0 } };
	shot.lens.cine = true;
	shot.lens.focal_length = 35;
	shot.lens.aperture = 2.8f;
	shot.lens.sensor_width = 36;
	shot.lens.sensor_height = 24;
	shot.lens.focus_distance = 500;
	return shot;
}

const SceneStateSpeaker* speaker_of(const WatchedScene& scene, NetId id)
{
	for (const SceneStateSpeaker& sp : scene.speakers)
	{
		if (sp.id == id)
		{
			return &sp;
		}
	}
	return nullptr;
}

SceneStateSpeaker placed_speaker(NetId id, motion::Vector at, bool hidden = false, bool visible = true)
{
	SceneStateSpeaker sp;
	sp.id = id;
	sp.transform = { at, { 0, 0, 0 } };
	sp.hidden = hidden;
	sp.visible = visible;
	return sp;
}

// The gardens' first duel: its NPC placed with its root not visible, and Maelle's run actor its script hides
NetId duel_maelle()
{
	return placed_id(L"/Game/Levels/Lumiere/Level_Lumiere_Main_V2.Level_Lumiere_Main_V2:PersistentLevel."
					 L"BP_Character_Camp_Maelle_CivilianIntroSkin_C_UAID_581122C6E7A5400A02_1190416709");
}

NetId run_maelle()
{
	return placed_id(L"/Game/Levels/Lumiere/Level_Lumiere_Main_V2.Level_Lumiere_Main_V2:PersistentLevel."
					 L"BP_Character_MaelleIntro_C_UAID_581122C6E7A5920B02_2118120146");
}

} // namespace

TEST_CASE("each kind of a watched dialogue's scene reaches the watcher", "[game][dialogue]")
{
	ViewsStar s;
	watch_host(s);
	REQUIRE(s.second.views.watched_scene());
	CHECK(s.second.views.watched_scene()->shot.placement == Placement::own_view);

	// A shot: a cine camera relative to its owner
	SceneReads reads;
	reads.shot = cine_shot(sophie());
	s.host.views.scene_tick(reads);
	s.star.deliver();
	auto scene = s.second.views.watched_scene();
	REQUIRE(scene);
	CHECK(scene->shot.placement == Placement::owner);
	CHECK(scene->shot.owner == sophie());
	CHECK(scene->shot.lens.cine);
	CHECK(scene->shot.lens.focal_length == 35);
	CHECK(scene->shot.lens.focus_distance == 500);
	CHECK(scene->shot.transform.location == motion::Vector{ 100, 200, 50 });

	// A camera animation's start, then its end
	SceneAnimation anim;
	anim.handle = 7;
	anim.sequence = "/Game/Camera/CAS_Dialogue_Push.CAS_Dialogue_Push";
	anim.loop = true;
	reads.animations = { anim };
	s.host.views.scene_tick(reads);
	s.star.deliver();
	scene = s.second.views.watched_scene();
	REQUIRE(scene->animations.size() == 1);
	CHECK(scene->animations[0].handle == 7);
	CHECK(scene->animations[0].sequence == anim.sequence);
	CHECK(scene->animations[0].loop);
	reads.animations.clear();
	s.host.views.scene_tick(reads);
	s.star.deliver();
	CHECK(s.second.views.watched_scene()->animations.empty());

	// A line's animation on a placed speaker, and one on the talker's own pawn
	const std::vector<std::byte> params{ std::byte{ 1 }, std::byte{ 2 }, std::byte{ 0xFF } };
	s.host.views.scene_line_animation(sophie(), params);
	s.star.deliver();
	scene = s.second.views.watched_scene();
	const SceneStateSpeaker* sp = speaker_of(*scene, sophie());
	REQUIRE(sp);
	CHECK(sp->line == params);
	s.host.views.scene_line_animation(player_id(net::host_player), params);
	s.star.deliver();
	scene = s.second.views.watched_scene();
	const SceneStateSpeaker* own = speaker_of(*scene, player_id(net::host_player));
	REQUIRE(own);
	CHECK(own->line == params);

	// A voice at its speaker
	s.host.views.scene_voice(sophie(), 4, "/Game/Audio/VO_Sophie_04.VO_Sophie_04");
	s.star.deliver();
	scene = s.second.views.watched_scene();
	CHECK(scene->voice.speaker == sophie());
	CHECK(scene->voice.line == 4);
	CHECK(scene->voice.sound == "/Game/Audio/VO_Sophie_04.VO_Sophie_04");

	// A speaker's place by a hide
	reads.speakers = { placed_speaker(guard(), { 10, 20, 30 }) };
	s.host.views.scene_tick(reads);
	s.star.deliver();
	reads.speakers = { placed_speaker(guard(), { 10, 20, 30 }, true) };
	s.host.views.scene_tick(reads);
	s.star.deliver();
	scene = s.second.views.watched_scene();
	const SceneStateSpeaker* gs = speaker_of(*scene, guard());
	REQUIRE(gs);
	CHECK(gs->hidden);
	CHECK(gs->transform.location == motion::Vector{ 10, 20, 30 });
}

TEST_CASE("a dialogue's scene is sent only while a player watches it", "[game][dialogue]")
{
	ViewsStar s;
	s.host.views.dialogue_started(sophie());
	s.star.deliver();

	// No watcher: the scene is kept but nothing is sent
	SceneReads reads;
	reads.shot = cine_shot(sophie());
	const std::vector<std::byte> params{ std::byte{ 9 } };
	s.host.views.scene_tick(reads);
	s.host.views.scene_line_animation(sophie(), params);
	s.host.views.scene_voice(sophie(), 1, "/Game/Audio/VO.VO");
	s.star.deliver();
	CHECK(s.host.views.view().scene_sent == 0);
	CHECK_FALSE(s.second.views.watched_scene());

	// A watcher comes in midway: one state brings it the whole scene so far
	REQUIRE(s.second.views.press(sophie()) == net::host_player);
	s.stream(1'000'000);
	s.tick();
	auto scene = s.second.views.watched_scene();
	REQUIRE(scene);
	CHECK(s.host.views.view().scene_sent == 1);
	CHECK(scene->shot.owner == sophie());
	CHECK(scene->voice.line == 1); // a line under way at the watch's start is not voiced
	CHECK(scene->voice.sound.empty());
	const SceneStateSpeaker* sp = speaker_of(*scene, sophie());
	REQUIRE(sp);
	CHECK(sp->line == params);
}

TEST_CASE("a watched speaker's place is sent by a hide, a jump and a rest", "[game][dialogue]")
{
	ViewsStar s;
	watch_host(s);
	SceneReads reads;
	reads.speakers = { placed_speaker(guard(), { 0, 0, 0 }) };
	s.host.views.scene_tick(reads); // first sight: a baseline, no place
	s.star.deliver();
	const std::uint64_t before = s.second.views.view().scene_received;

	// A hide
	reads.speakers = { placed_speaker(guard(), { 0, 0, 0 }, true) };
	s.host.views.scene_tick(reads);
	s.star.deliver();
	CHECK(speaker_of(*s.second.views.watched_scene(), guard())->hidden);

	// A jump: more than 50 cm in one tick
	reads.speakers = { placed_speaker(guard(), { 200, 0, 0 }, true) };
	s.host.views.scene_tick(reads);
	s.star.deliver();
	CHECK(speaker_of(*s.second.views.watched_scene(), guard())->transform.location == motion::Vector{ 200, 0, 0 });

	// A walk (each tick a small move, left to the replayed animation), then a rest away from the last sent
	for (float x : { 210.0f, 220.0f })
	{
		reads.speakers = { placed_speaker(guard(), { x, 0, 0 }, true) };
		s.host.views.scene_tick(reads);
		s.star.deliver();
	}
	CHECK(speaker_of(*s.second.views.watched_scene(), guard())->transform.location == motion::Vector{ 200, 0, 0 });
	reads.speakers = { placed_speaker(guard(), { 220, 0, 0 }, true) }; // it stops
	s.host.views.scene_tick(reads);
	s.star.deliver();
	CHECK(speaker_of(*s.second.views.watched_scene(), guard())->transform.location == motion::Vector{ 220, 0, 0 });

	// Three places in all: the hide, the jump, the rest
	CHECK(s.second.views.view().scene_received - before == 3);
}

TEST_CASE("a speaker's root shown by the script and an actor the script hides reach a watcher at once and in its "
		  "state",
	"[game][dialogue]")
{
	ViewsStar s;
	s.host.views.dialogue_started(duel_maelle());
	s.star.deliver();

	// The dialogue's start shows its NPC's root and hides the run actor before any watcher is there
	SceneReads reads;
	reads.speakers = { placed_speaker(duel_maelle(), { 10814, -29795, 8638 }, false, true),
		placed_speaker(run_maelle(), { 9000, -29000, 8600 }, true, true) };
	s.host.views.scene_tick(reads);
	s.star.deliver();

	// A watcher's state has both as the talker has them
	REQUIRE(s.second.views.press(duel_maelle()) == net::host_player);
	s.stream(1'000'000);
	s.tick();
	auto scene = s.second.views.watched_scene();
	REQUIRE(scene);
	const SceneStateSpeaker* npc = speaker_of(*scene, duel_maelle());
	REQUIRE(npc);
	CHECK(npc->visible);
	CHECK_FALSE(npc->hidden);
	CHECK(npc->transform.location == motion::Vector{ 10814, -29795, 8638 });
	const SceneStateSpeaker* run = speaker_of(*scene, run_maelle());
	REQUIRE(run);
	CHECK(run->hidden);

	// The root hidden again by the script: a place, though the actor's own hidden state holds
	const std::uint64_t before = s.second.views.view().scene_received;
	reads.speakers[0].visible = false;
	s.host.views.scene_tick(reads);
	s.star.deliver();
	CHECK_FALSE(speaker_of(*s.second.views.watched_scene(), duel_maelle())->visible);
	CHECK(s.second.views.view().scene_received - before == 1);

	// The script shows the run actor at the duel's end
	reads.speakers[1].hidden = false;
	s.host.views.scene_tick(reads);
	s.star.deliver();
	CHECK_FALSE(speaker_of(*s.second.views.watched_scene(), run_maelle())->hidden);
}

TEST_CASE("an actor that joins a watched dialogue's scene is sent whole at once", "[game][dialogue]")
{
	ViewsStar s;
	watch_host(s);
	SceneReads reads;
	reads.speakers = { placed_speaker(sophie(), { 0, 0, 0 }) };
	s.host.views.scene_tick(reads);
	s.star.deliver();

	// The script hides an actor the watcher's state did not have: it comes as a place with where it stands
	reads.speakers.push_back(placed_speaker(run_maelle(), { 500, 0, 0 }, true));
	s.host.views.scene_tick(reads);
	s.star.deliver();
	const auto scene = s.second.views.watched_scene();
	REQUIRE(scene);
	const SceneStateSpeaker* run = speaker_of(*scene, run_maelle());
	REQUIRE(run);
	CHECK(run->hidden);
	CHECK(run->visible);
	CHECK(run->transform.location == motion::Vector{ 500, 0, 0 });

	// Unwatched, a newcomer is only kept
	ViewsStar alone;
	alone.host.views.dialogue_started(sophie());
	alone.star.deliver();
	alone.host.views.scene_tick(reads);
	alone.star.deliver();
	CHECK(alone.host.views.view().scene_sent == 0);
}

TEST_CASE("a watcher keeps a speaker's newest place and line animation for when it loads", "[game][dialogue]")
{
	ViewsStar s;
	watch_host(s);
	SceneReads reads;
	reads.speakers = { placed_speaker(guard(), { 0, 0, 0 }) };
	s.host.views.scene_tick(reads);
	s.star.deliver();
	reads.speakers = { placed_speaker(guard(), { 0, 0, 0 }, true) };
	s.host.views.scene_tick(reads);
	s.star.deliver();
	reads.speakers = { placed_speaker(guard(), { 300, 0, 0 }, false) };
	s.host.views.scene_tick(reads);
	s.star.deliver();
	s.host.views.scene_line_animation(guard(), { std::byte{ 42 } });
	s.star.deliver();

	const auto scene = s.second.views.watched_scene();
	REQUIRE(scene);
	const SceneStateSpeaker* sp = speaker_of(*scene, guard());
	REQUIRE(sp);
	CHECK(sp->transform.location == motion::Vector{ 300, 0, 0 });
	CHECK_FALSE(sp->hidden);
	CHECK(sp->line == std::vector<std::byte>{ std::byte{ 42 } });
}

TEST_CASE(
	"a watcher applies the scene only after its state, a late watcher's events waiting for its own", "[game][dialogue]")
{
	ViewsStar s;
	s.host.views.dialogue_started(sophie());
	s.star.deliver();

	// The first watcher
	REQUIRE(s.second.views.press(sophie()) == net::host_player);
	s.stream(1'000'000);
	s.tick();
	REQUIRE(s.second.views.watched_scene());
	SceneReads reads;
	reads.shot = cine_shot(sophie());
	s.host.views.scene_tick(reads);
	s.star.deliver();
	CHECK(s.second.views.watched_scene()->shot.owner == sophie());

	// A second watcher, which has no state yet
	REQUIRE(s.first.views.press(sophie()) == net::host_player);
	s.stream(1'050'000);
	REQUIRE((s.host.views.watched_by() == std::vector<net::PlayerId>{ 1, 2 }));
	reads.shot.transform.location = { 400, 0, 0 };
	s.host.views.scene_tick(reads);
	s.star.deliver();
	// The second ignores the events until its own state; the first applies
	CHECK_FALSE(s.first.views.watched_scene());
	CHECK(s.first.views.view().scene_received == 0);
	CHECK(s.second.views.watched_scene()->shot.transform.location == motion::Vector{ 400, 0, 0 });

	// Its state comes, reflecting the scene so far; then its events apply
	s.tick();
	REQUIRE(s.first.views.watched_scene());
	CHECK(s.first.views.watched_scene()->shot.transform.location == motion::Vector{ 400, 0, 0 });
	reads.shot.transform.location = { 500, 0, 0 };
	s.host.views.scene_tick(reads);
	s.star.deliver();
	CHECK(s.first.views.watched_scene()->shot.transform.location == motion::Vector{ 500, 0, 0 });
	CHECK(s.second.views.watched_scene()->shot.transform.location == motion::Vector{ 500, 0, 0 });
}

namespace
{

void put_netid(net::Writer& w, NetId id)
{
	w.u8(static_cast<std::uint8_t>(id.kind));
	w.u64(id.value);
}

void put_transform(net::Writer& w, float x = 0, float y = 0, float z = 0)
{
	for (float v : { x, y, z, 0.0f, 0.0f, 0.0f })
	{
		w.f32(v);
	}
}

void put_anim(net::Writer& w, std::uint32_t handle, const std::string& sequence, bool loop = true)
{
	constexpr std::size_t any = 1u << 20;
	w.u32(handle);
	w.string(sequence, any);
	w.f32(1); // play rate
	w.f32(1); // scale
	w.u8(0);
	w.f32(0);
	w.u8(0);
	w.f32(0);
	w.u8(loop ? 1 : 0);
	w.u32(0); // start offset
	w.u8(0); // random start
	w.f32(0);
	w.u8(0); // play space
	w.f32(0);
	w.f32(0);
	w.f32(0); // user play space
}

} // namespace

TEST_CASE("a malformed scene or scene state is dropped and counted", "[game][dialogue]")
{
	ViewsStar s;
	DialogueViews& views = s.first.views; // a client taking the host's events
	constexpr std::size_t any = 1u << 20;
	const NetId placed{ Kind::placed, 7 };
	const NetId out_of_range{ static_cast<Kind>(Kind::count), 0 };

	const auto event = [&](std::uint8_t type, const std::function<void(net::Writer&)>& body)
	{
		std::vector<std::byte> payload;
		net::Writer writer(payload);
		writer.u8(net::host_player); // the talker
		body(writer);
		views.on_event(e33::game::wire::Event{ .type = type, .payload = std::move(payload) });
	};
	const std::uint8_t scene = static_cast<std::uint8_t>(DialogueViews::Type::scene);
	const std::uint8_t state = static_cast<std::uint8_t>(DialogueViews::Type::scene_state);

	std::vector<std::function<void(net::Writer&)>> bad;
	// An unknown kind
	bad.push_back(
		[](net::Writer& w)
		{
			w.u32(1);
			w.u8(0);
		});
	bad.push_back(
		[](net::Writer& w)
		{
			w.u32(1);
			w.u8(7);
		});
	// A shot: a bad placement, a lens flag above one, a non-finite value, an owner not placed or a player
	bad.push_back(
		[](net::Writer& w)
		{
			w.u32(1);
			w.u8(1);
			w.u8(3);
		});
	bad.push_back(
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(1);
			w.u8(2);
			put_transform(w);
			w.u8(2);
		});
	bad.push_back(
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(1);
			w.u8(2);
			put_transform(w, std::numeric_limits<float>::quiet_NaN());
			w.u8(0);
			w.f32(60);
			w.u8(0);
		});
	bad.push_back(
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(1);
			w.u8(1);
			put_netid(w, { Kind::none, 0 });
			put_transform(w);
			w.u8(0);
			w.f32(60);
			w.u8(0);
		});
	bad.push_back(
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(1);
			w.u8(1);
			put_netid(w, out_of_range);
			put_transform(w);
			w.u8(0);
			w.f32(60);
			w.u8(0);
		});
	// A camera animation: an empty sequence, a sequence over its limit
	bad.push_back(
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(2);
			put_anim(w, 3, "");
		});
	bad.push_back(
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(2);
			put_anim(w, 3, std::string(max_scene_sequence + 1, 'a'));
		});
	// A line animation: a speaker not placed or a player, empty params
	bad.push_back(
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(4);
			put_netid(w, { Kind::none, 0 });
			w.bytes({ std::byte{ 1 } }, any);
		});
	bad.push_back(
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(4);
			put_netid(w, placed);
			w.bytes({}, any);
		});
	// A voice: a speaker of a kind that is not placed, a player or none; a sound over its limit
	bad.push_back(
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(5);
			put_netid(w, { Kind::character, 1 });
			w.u16(0);
			w.string("", any);
		});
	bad.push_back(
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(5);
			put_netid(w, placed);
			w.u16(0);
			w.string(std::string(max_scene_sound + 1, 'v'), any);
		});
	// A place: a NetId not placed, a bad hidden flag, a bad visible flag, a bad how
	bad.push_back(
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(6);
			put_netid(w, player_id(1));
			put_transform(w);
			w.u8(0);
			w.u8(1);
			w.u8(0);
		});
	bad.push_back(
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(6);
			put_netid(w, placed);
			put_transform(w);
			w.u8(2);
			w.u8(1);
			w.u8(0);
		});
	bad.push_back(
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(6);
			put_netid(w, placed);
			put_transform(w);
			w.u8(0);
			w.u8(2);
			w.u8(0);
		});
	bad.push_back(
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(6);
			put_netid(w, placed);
			put_transform(w);
			w.u8(0);
			w.u8(1);
			w.u8(4);
		});
	// Bytes left over, bytes missing
	bad.push_back(
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(6);
			put_netid(w, placed);
			put_transform(w);
			w.u8(0);
			w.u8(1);
			w.u8(0);
			w.u8(0);
		});
	bad.push_back(
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(6);
			put_netid(w, placed);
		});
	for (const auto& body : bad)
	{
		event(scene, body);
	}
	CHECK(views.view().malformed == bad.size());

	// A scene state: the watcher its own talker, too many animations, too many speakers, a speaker not placed
	std::vector<std::function<void(net::Writer&)>> bad_state;
	bad_state.push_back(
		[](net::Writer& w)
		{
			w.u8(net::host_player);
			w.u32(1);
			w.u8(0);
			w.u8(0);
			w.u8(0);
			w.u16(0);
		});
	bad_state.push_back(
		[](net::Writer& w)
		{
			w.u8(1);
			w.u32(1);
			w.u8(0);
			w.u8(max_scene_animations + 1);
			w.u8(0);
			w.u16(0);
		});
	bad_state.push_back(
		[&](net::Writer& w)
		{
			w.u8(1);
			w.u32(1);
			w.u8(0);
			w.u8(0);
			w.u8(max_scene_state_speakers + 1);
			w.u16(0);
		});
	bad_state.push_back(
		[&](net::Writer& w)
		{
			w.u8(1);
			w.u32(1);
			w.u8(0);
			w.u8(0);
			w.u8(1);
			put_netid(w, player_id(1));
			put_transform(w);
			w.u8(0);
			w.u8(1);
			w.bytes({}, any);
			w.u16(0);
		});
	for (const auto& body : bad_state)
	{
		event(state, body);
	}
	CHECK(views.view().malformed == bad.size() + bad_state.size());

	// An unknown type
	event(static_cast<std::uint8_t>(99),
		[](net::Writer& w)
		{
			w.u8(0);
		});
	CHECK(views.view().malformed == bad.size() + bad_state.size() + 1);

	// A valid scene with no watch is taken in without a complaint
	event(scene,
		[&](net::Writer& w)
		{
			w.u32(1);
			w.u8(6);
			put_netid(w, placed);
			put_transform(w, 1, 2, 3);
			w.u8(0);
			w.u8(1);
			w.u8(3);
		});
	CHECK(views.view().malformed == bad.size() + bad_state.size() + 1);
}
