#include <e33/ue/save_games.hpp>

#include <e33/ue/memory.hpp>
#include <e33/ue/runtime.hpp>

#include <e33/core/hook.hpp>
#include <e33/core/log.hpp>
#include <e33/core/text.hpp>

#include <atomic>
#include <mutex>
#include <system_error>

namespace e33::ue::save_games
{

namespace
{

using ToMemoryFn = bool(__fastcall*)(UObject* save_game, ArrayHeader* out);
using FromMemoryFn = UObject*(__fastcall*)(const ArrayHeader* data);
using SaveFn = bool(__fastcall*)(void* self, bool ui, const wchar_t* name, std::int32_t user, const ArrayHeader* data);
using LoadFn = bool(__fastcall*)(void* self, bool ui, const wchar_t* name, std::int32_t user, ArrayHeader* data);
using DeleteFn = bool(__fastcall*)(void* self, bool ui, const wchar_t* name, std::int32_t user);
using PathFn = ArrayHeader*(__fastcall*)(void* self, ArrayHeader* out, const wchar_t* name);

ToMemoryFn g_to_memory = nullptr;
FromMemoryFn g_from_memory = nullptr;
PathFn g_path = nullptr;
core::hook::Hook g_save;
core::hook::Hook g_load;
core::hook::Hook g_delete;
std::atomic<bool> g_ready = false;
std::atomic<Filter> g_filter = nullptr;

std::mutex g_folder_mutex;
std::filesystem::path g_folder;
std::atomic<bool> g_folder_known = false;

// The first call the hooks see tells where the saves are: the directory of that name's path.
void learn_folder(void* self, const wchar_t* name)
{
	if (g_folder_known.load(std::memory_order_acquire) || name == nullptr || g_path == nullptr)
	{
		return;
	}
	ArrayHeader out{};
	g_path(self, &out, name);
	const std::wstring path = read_string(out);
	memory::free(out.data);
	if (path.empty())
	{
		return;
	}
	std::error_code error;
	std::filesystem::path directory = std::filesystem::absolute(std::filesystem::path(path), error).parent_path();
	directory = std::filesystem::weakly_canonical(directory, error).make_preferred();

	std::scoped_lock lock(g_folder_mutex);
	if (!g_folder_known.load(std::memory_order_relaxed))
	{
		g_folder = std::move(directory);
		g_folder_known.store(true, std::memory_order_release);
		core::log::info("saves: the game keeps its saves in {}", core::text::to_utf8(g_folder.wstring()));
	}
}

bool kept_out(const wchar_t* name, Operation operation) noexcept
{
	const Filter filter = g_filter.load(std::memory_order_acquire);
	return filter != nullptr && name != nullptr && filter(name, operation);
}

bool __fastcall save_detour(void* self, bool ui, const wchar_t* name, std::int32_t user, const ArrayHeader* data)
{
	learn_folder(self, name);
	if (kept_out(name, Operation::write))
	{
		return true;
	}
	return g_save.original<SaveFn>()(self, ui, name, user, data);
}

bool __fastcall load_detour(void* self, bool ui, const wchar_t* name, std::int32_t user, ArrayHeader* data)
{
	learn_folder(self, name);
	return g_load.original<LoadFn>()(self, ui, name, user, data);
}

bool __fastcall delete_detour(void* self, bool ui, const wchar_t* name, std::int32_t user)
{
	learn_folder(self, name);
	if (kept_out(name, Operation::remove))
	{
		return true;
	}
	return g_delete.original<DeleteFn>()(self, ui, name, user);
}

} // namespace

std::expected<void, std::string> install(const core::sig::Report& report, const core::pe::Image& image)
{
	const auto get = [&](const core::sig::Signature& signature) -> void*
	{
		const auto rva = report.rva(signature);
		return rva ? image.address(*rva) : nullptr;
	};
	void* const to_memory_address = get(to_memory_function);
	void* const from_memory_address = get(from_memory_function);
	void* const save_address = get(system_save);
	void* const load_address = get(system_load);
	void* const delete_address = get(system_delete);
	void* const path_address = get(save_game_path);

	std::string missing;
	for (const auto& [address, signature] :
		{ std::pair{ to_memory_address, &to_memory_function }, std::pair{ from_memory_address, &from_memory_function },
			std::pair{ save_address, &system_save }, std::pair{ load_address, &system_load },
			std::pair{ delete_address, &system_delete }, std::pair{ path_address, &save_game_path } })
	{
		if (address == nullptr)
		{
			missing += (missing.empty() ? "" : ", ") + std::string(signature->name);
		}
	}
	if (!missing.empty())
	{
		return std::unexpected("not found: " + missing);
	}

	g_to_memory = reinterpret_cast<ToMemoryFn>(to_memory_address);
	g_from_memory = reinterpret_cast<FromMemoryFn>(from_memory_address);
	g_path = reinterpret_cast<PathFn>(path_address);

	auto save = core::hook::install("ue.save_game_system_save", save_address, reinterpret_cast<void*>(&save_detour));
	if (!save)
	{
		return std::unexpected(save.error());
	}
	g_save = *save;
	auto load = core::hook::install("ue.save_game_system_load", load_address, reinterpret_cast<void*>(&load_detour));
	if (!load)
	{
		return std::unexpected(load.error());
	}
	g_load = *load;
	auto remove
		= core::hook::install("ue.save_game_system_delete", delete_address, reinterpret_cast<void*>(&delete_detour));
	if (!remove)
	{
		return std::unexpected(remove.error());
	}
	g_delete = *remove;
	g_ready.store(true, std::memory_order_release);
	return {};
}

bool is_ready() noexcept
{
	return g_ready.load(std::memory_order_acquire);
}

void set_filter(Filter filter) noexcept
{
	g_filter.store(filter, std::memory_order_release);
}

std::expected<std::vector<std::byte>, std::string> to_memory(UObject* save_game)
{
	if (!is_ready())
	{
		return std::unexpected("the engine's save functions were not found");
	}
	if (!runtime::is_game_thread())
	{
		return std::unexpected("SaveGameToMemory off the game thread");
	}
	if (save_game == nullptr || objects::is_garbage(save_game))
	{
		return std::unexpected("no save game object");
	}
	ArrayHeader out{};
	const bool saved = g_to_memory(save_game, &out);
	const Bytes owned = Bytes::adopt(out);
	if (!saved || owned.view().empty())
	{
		return std::unexpected("SaveGameToMemory failed");
	}
	return std::vector<std::byte>(owned.view().begin(), owned.view().end());
}

UObject* from_memory(std::span<const std::byte> bytes)
{
	if (!is_ready() || !runtime::is_game_thread() || bytes.empty())
	{
		return nullptr;
	}
	// The engine only reads it: a header over our own buffer, nothing to free.
	const ArrayHeader data{ const_cast<std::byte*>(bytes.data()), static_cast<std::int32_t>(bytes.size()),
		static_cast<std::int32_t>(bytes.size()) };
	return g_from_memory(&data);
}

std::filesystem::path folder()
{
	if (!g_folder_known.load(std::memory_order_acquire))
	{
		return {};
	}
	std::scoped_lock lock(g_folder_mutex);
	return g_folder;
}

} // namespace e33::ue::save_games
