#include <e33/ue/addresses.hpp>

#include <e33/ue/memory.hpp>

#include <array>
#include <format>

namespace e33::ue
{

std::expected<Addresses, std::string> Addresses::resolve(const core::sig::Report& report, const core::pe::Image& image)
{
	const auto get = [&](const core::sig::Signature& signature) -> void*
	{
		const auto rva = report.rva(signature);
		return rva ? image.address(*rva) : nullptr;
	};

	Addresses addresses;
	addresses.object_array = get(signatures_1b::object_array);
	addresses.name_pool = get(signatures_1b::name_pool);
	addresses.process_event = get(signatures_1b::process_event);
	addresses.gnatives = get(signatures_1b::gnatives);
	addresses.process_local_script_function = get(signatures_1b::process_local_script_function);
	addresses.engine_loop_tick = get(signatures_1b::engine_loop_tick);
	addresses.fmemory_malloc = get(memory::fmemory_malloc);
	addresses.fmemory_free = get(memory::fmemory_free);

	if (addresses.object_array == nullptr || addresses.name_pool == nullptr || addresses.process_event == nullptr
		|| addresses.gnatives == nullptr || addresses.process_local_script_function == nullptr
		|| addresses.engine_loop_tick == nullptr || addresses.fmemory_malloc == nullptr
		|| addresses.fmemory_free == nullptr)
	{
		return std::unexpected("a required UE signature was not resolved");
	}
	return addresses;
}

} // namespace e33::ue
