#include <e33/ue/signatures.hpp>

#include <e33/ue/addresses.hpp>
#include <e33/ue/crash.hpp>
#include <e33/ue/levels.hpp>
#include <e33/ue/maps.hpp>
#include <e33/ue/memory.hpp>
#include <e33/ue/objects.hpp>
#include <e33/ue/online_presence.hpp>
#include <e33/ue/save_games.hpp>
#include <e33/ue/sentry.hpp>

#include <array>

namespace e33::ue
{

std::span<const core::sig::Signature* const> signatures() noexcept
{
	static constexpr std::array list{
		&crash::report_crash,
		&sentry::sentry_init,
		&sentry::sentry_options_free,
		&signatures_1b::object_array,
		&signatures_1b::name_pool,
		&signatures_1b::process_event,
		&signatures_1b::process_local_script_function,
		&signatures_1b::gnatives,
		&signatures_1b::engine_loop_tick,
		&objects::unreachable_flag,
		&memory::fmemory_malloc,
		&memory::fmemory_free,
		&save_games::to_memory_function,
		&save_games::from_memory_function,
		&save_games::system_save,
		&save_games::system_load,
		&save_games::system_delete,
		&save_games::save_game_path,
		&levels::add_to_world,
		&levels::remove_from_world,
		&maps::generic_map_add,
		&online_presence::set_presence,
	};
	return list;
}

} // namespace e33::ue
