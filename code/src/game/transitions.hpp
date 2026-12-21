#pragma once

#include "flow.hpp"
#include "replicator.hpp"
#include "subsystem.hpp"

#include <e33/game/coop.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Any player leads the party to another map: a client's map change is skipped and sent to the host, which carries it
// out with its own call once it is free; the travel takes everyone along. A sleep at the campfire, the way out of the
// camp, is shown on every machine before its travel. No UE: the game side is a TransitionGame.
namespace e33::game
{

// The library function a map change calls.
enum class MapCall : std::uint8_t
{
	by_name = 1, // FL_jRPG_CustomFunctionLibrary_C.ChangeMapByName: a DT_LevelData row
	by_asset_name, // ChangeMapByAssetName
};

// What a flow writes into the GameInstance before its map change, deciding where the party goes back to later.
struct ReturnPoints
{
	std::string tag; // ReturnSpawnPointTag
	Place world_map; // LastWorldMapTransform
	std::string after_camp; // LevelDestinationNameAfterCamp
	std::string manor_level; // PreviousManorDoorInfo: the door's level
	std::string manor_tag; // and its spawn point tag
	friend bool operator==(const ReturnPoints&, const ReturnPoints&) = default;
};

struct TransitionRequest
{
	MapCall call = MapCall::by_name;
	std::string level;
	std::string tag;
	std::uint64_t from = 0; // the requester's map, as named by presence
	std::optional<ReturnPoints> returns; // none when the requester could not read them: the host keeps its own
	friend bool operator==(const TransitionRequest&, const TransitionRequest&) = default;
};

// What keeps the host from carrying a request out now.
enum class TransitionWait : std::uint8_t
{
	none,
	busy, // GameAdapter::busy() on the ground: a battle, a dialogue, a game action, a menu, a save or a load
	paused, // the engine's pause
	gameplay_paused, // the world controller's IsGameplayPaused
	flow, // the host flow holds a snapshot or checks a client
	requester, // the requester is not in the host's game
};

// What the transitions need from the game and the host's flow. Game thread.
class TransitionGame
{
public:
	TransitionGame() = default;
	TransitionGame(const TransitionGame&) = delete;
	TransitionGame& operator=(const TransitionGame&) = delete;
	virtual ~TransitionGame() = default;

	// This machine's map: the XXH64 of its persistent level's path.
	[[nodiscard]] virtual std::uint64_t map() = 0;
	// A client: the return points its GameInstance holds now; nullopt when they cannot be read.
	[[nodiscard]] virtual std::optional<ReturnPoints> return_points() = 0;
	// The host: what keeps it from carrying a request out now, the requester aside; none when it is free.
	[[nodiscard]] virtual TransitionWait wait() = 0;
	// The host: the player is in its game.
	[[nodiscard]] virtual bool in_game(net::PlayerId player) = 0;
	// The host: its own travel is under way.
	[[nodiscard]] virtual bool traveling() = 0;
	// The host: writes the return points into its GameInstance.
	virtual bool set_return_points(const ReturnPoints& points) = 0;
	// The host: calls the library function with its GameInstance as the world context. Its ChangeMap hook calls
	// Transitions::map_changing() inside when the game takes the change.
	virtual void change_map(MapCall call, std::string_view level, std::string_view tag) = 0;
	// A client: no travel carries its map change out, so a game flow transition its flow held before the call is let
	// go; the campfire's sleep holds one. Also any machine whose shown sleeps ended with no travel.
	virtual void let_go() = 0;
	// Another player sleeps at the campfire: the sleep's sound and its held fade as the campfire plays
	// them, when this machine is free for them; true when the fade is held.
	virtual bool show_sleep() = 0;
	// This machine's game flow transition is held.
	[[nodiscard]] virtual bool holding() = 0;
};

inline constexpr std::size_t max_transition_name = 1024; // the bytes of a level, a tag or a door's level

class Transitions final : public Subsystem
{
public:
	static constexpr std::uint8_t subsystem_id = 7;

	struct Pending
	{
		net::PlayerId requester = 0;
		TransitionRequest request;
		TransitionWait wait = TransitionWait::none; // at the last tick
		friend bool operator==(const Pending&, const Pending&) = default;
	};
	// What the corner notices say once.
	struct Notice
	{
		enum class Kind : std::uint8_t
		{
			started, // `player` led the party to another area
			dropped, // this client's request, for `reason`
		};
		Kind kind = Kind::started;
		net::PlayerId player = 0;
		TransitionDrop reason = TransitionDrop::busy;
		friend bool operator==(const Notice&, const Notice&) = default;
	};
	struct View
	{
		std::optional<Pending> pending; // the host's
		bool requested = false; // a client: its own request waits for the host
		std::optional<net::PlayerId> last_started;
		std::uint64_t requests = 0; // sent by a client, received by the host
		std::uint64_t carried_out = 0;
		std::array<std::uint64_t, 4> dropped{}; // by TransitionDrop, from busy
		std::uint64_t taken_along = 0; // pending when the host changed map itself
		std::vector<net::PlayerId> sleeping; // the players whose sleep this machine shows
		bool faded = false; // with the fade held
		std::uint64_t sleeps = 0; // shown here
		std::uint64_t malformed = 0;
		friend bool operator==(const View&, const View&) = default;
	};

	Transitions(Replicator& replicator, TransitionGame& game);

	[[nodiscard]] std::uint8_t id() const noexcept override
	{
		return subsystem_id;
	}
	[[nodiscard]] std::string_view name() const noexcept override
	{
		return "transitions";
	}

	// A client in the host's game called a map change, which its hook skips: sent to the host, unless one is pending.
	void requested(MapCall call, std::string level, std::string tag);
	// A client's map change its hook skipped with nothing sent: it is not in the host's game yet, or the call could not
	// be read.
	void skipped();
	// This machine's player went to sleep at the campfire, the host or a client in the host's game: every other player
	// in the game shows it until the travel's load, or until the host finds no travel follows it.
	void slept();
	// A client's link to the host is lost, before the replication stops: a request waiting for the host is not carried
	// out.
	void link_lost();
	// Another player's sleep is shown here with its fade still held, which pauses gameplay: the host's request wait and
	// cinematic replay go through that pause.
	[[nodiscard]] bool holds_shown_fade();
	// The host's GI.ChangeMap starts (its pre hook), not on the way to the title, before the travel snapshot:
	// the return points of the request being carried out are written, and `started` goes to the players when some
	// travel with it. A request still pending is dropped: the host's travel takes its requester along.
	void map_changing(bool travellers);

	// The host, every tick: carries the pending request out once it is free.
	void tick();
	// The notices since the last call.
	[[nodiscard]] std::vector<Notice> take_notices();

	void on_event(const wire::Event& event) override;
	void on_request(net::PlayerId from, const wire::Request& request) override;
	void reset() override;
	void player_left(net::PlayerId player) override;
	void write_cut(std::vector<std::byte>& out) const override;
	void read_cut(std::span<const std::byte> bytes) override;

	[[nodiscard]] View view() const;

private:
	void drop(net::PlayerId requester, TransitionDrop reason);
	void started(net::PlayerId player);
	// A client: its sleep went to the host but no map change follows it there.
	void woke_unsent();
	void show(net::PlayerId sleeper);
	void woken(net::PlayerId sleeper);
	// The host: the sleeper's sleep leads to no travel, so the others stop showing it.
	void wake(net::PlayerId sleeper);
	void clear_sleeps();

	Replicator& m_replicator;
	TransitionGame& m_game;
	std::optional<Pending> m_pending; // the host's, waiting for it to be free
	std::optional<Pending> m_carrying; // the host's, inside its library call
	bool m_reached = false; // the carried-out call reached the host's ChangeMap
	bool m_requested = false; // a client's own request is pending
	bool m_slept = false; // a client's own sleep went to the host before its map change
	std::vector<net::PlayerId> m_sleepers; // the host's: the clients whose sleep the others show
	std::vector<net::PlayerId> m_shown; // the sleeps shown here
	bool m_faded = false; // their fade is held here
	std::vector<Notice> m_notices;
	View m_counts;
};

[[nodiscard]] std::string_view to_string(MapCall call) noexcept;
[[nodiscard]] std::string_view to_string(TransitionWait wait) noexcept;
// What the host waits for, as the dev window says it: the wait, with the busy state when it is busy.
[[nodiscard]] std::string wait_text(TransitionWait wait, Busy busy);

} // namespace e33::game
