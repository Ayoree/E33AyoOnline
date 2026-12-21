#include <e33/ue/objects.hpp>

#include <e33/ue/journal.hpp>
#include <e33/ue/layout.hpp>

#include "mem.hpp"

#include <atomic>
#include <cwctype>
#include <unordered_map>
#include <utility>
#include <vector>

namespace e33::ue
{

namespace
{

std::atomic<void*> g_array = nullptr;
std::atomic<const std::int32_t*> g_unreachable_flag = nullptr;

// Address of the FUObjectItem for an index, or nullptr if out of range. An item is 0x18 bytes inside a chunk.
void* item_at(void* array, std::int32_t index) noexcept
{
	if (index < 0 || index >= mem::read<std::int32_t>(array, layout::object_array::num_elements))
	{
		return nullptr;
	}
	const std::int32_t chunk = index / layout::object_array::elements_per_chunk;
	const std::int32_t within = index % layout::object_array::elements_per_chunk;
	void* chunks = mem::ptr(array, layout::object_array::chunks);
	void* chunk_ptr = mem::read<void*>(chunks, static_cast<std::uint32_t>(chunk) * 8);
	if (chunk_ptr == nullptr)
	{
		return nullptr;
	}
	return mem::at(chunk_ptr, static_cast<std::uint32_t>(within) * layout::object_item::size);
}

std::wstring to_lower(std::wstring_view text)
{
	std::wstring result(text);
	for (wchar_t& c : result)
	{
		c = static_cast<wchar_t>(std::towlower(c));
	}
	return result;
}

// The query path split into segments from outermost to leaf, separators '.' and ':' (slashes stay in a segment).
std::vector<std::wstring> split_path(std::wstring_view path)
{
	std::vector<std::wstring> segments;
	std::size_t start = 0;
	for (std::size_t i = 0; i <= path.size(); ++i)
	{
		if (i == path.size() || path[i] == L'.' || path[i] == L':')
		{
			if (i > start)
			{
				segments.emplace_back(to_lower(path.substr(start, i - start)));
			}
			start = i + 1;
		}
	}
	return segments;
}

bool matches_chain(const UObject* object, const std::vector<std::wstring>& segments)
{
	const UObject* current = object;
	for (std::size_t i = segments.size(); i-- > 0;)
	{
		if (current == nullptr || !names::equal(objects::name_of(current), segments[i]))
		{
			return false;
		}
		current = objects::outer_of(current);
	}
	// The outermost segment must be the package: it has no further outer
	return current == nullptr;
}

std::unordered_map<std::wstring, Weak> g_path_cache;

} // namespace

namespace objects
{

void init(void* array) noexcept
{
	g_path_cache.clear();
	init_collector(nullptr);
	g_array.store(array, std::memory_order_release);
}

std::expected<void, std::string> install_collector(const core::sig::Report& report, const core::pe::Image& image)
{
	const auto flag = report.rva(unreachable_flag);
	if (!flag)
	{
		return std::unexpected("not found: " + std::string(unreachable_flag.name));
	}
	init_collector(static_cast<const std::int32_t*>(image.address(*flag)));
	return {};
}

void init_collector(const std::int32_t* unreachable_flag) noexcept
{
	g_unreachable_flag.store(unreachable_flag, std::memory_order_release);
}

bool is_ready() noexcept
{
	return g_array.load(std::memory_order_acquire) != nullptr;
}

std::int32_t num() noexcept
{
	void* array = g_array.load(std::memory_order_acquire);
	return array ? mem::read<std::int32_t>(array, layout::object_array::num_elements) : 0;
}

UObject* by_index(std::int32_t index) noexcept
{
	void* array = g_array.load(std::memory_order_acquire);
	if (array == nullptr)
	{
		return nullptr;
	}
	void* item = item_at(array, index);
	return item ? static_cast<UObject*>(mem::ptr(item, layout::object_item::object)) : nullptr;
}

void for_each(const std::function<void(UObject*, std::int32_t)>& fn)
{
	const std::int32_t count = num();
	for (std::int32_t i = 0; i < count; ++i)
	{
		if (UObject* object = by_index(i))
		{
			fn(object, i);
		}
	}
}

UClass* class_of(const UObject* object) noexcept
{
	return object ? static_cast<UClass*>(mem::ptr(object, layout::uobject::class_private)) : nullptr;
}

FName name_of(const UObject* object) noexcept
{
	if (object == nullptr)
	{
		return {};
	}
	return { mem::read<std::int32_t>(object, layout::uobject::name_private + layout::fname::comparison_index),
		mem::read<std::int32_t>(object, layout::uobject::name_private + layout::fname::number) };
}

UObject* outer_of(const UObject* object) noexcept
{
	return object ? static_cast<UObject*>(mem::ptr(object, layout::uobject::outer_private)) : nullptr;
}

std::int32_t index_of(const UObject* object) noexcept
{
	return object ? mem::read<std::int32_t>(object, layout::uobject::internal_index) : -1;
}

bool was_loaded(const UObject* object) noexcept
{
	return object != nullptr
		   && (mem::read<std::uint32_t>(object, layout::uobject::object_flags) & layout::object_flag_was_loaded) != 0;
}

bool is_template(const UObject* object) noexcept
{
	return object != nullptr
		   && (mem::read<std::uint32_t>(object, layout::uobject::object_flags)
				  & (layout::object_flag_class_default | layout::object_flag_archetype))
				  != 0;
}

bool is_garbage(const UObject* object) noexcept
{
	if (object == nullptr)
	{
		return true;
	}
	if ((mem::read<std::uint32_t>(object, layout::uobject::object_flags) & layout::object_flag_garbage) != 0)
	{
		return true;
	}
	void* array = g_array.load(std::memory_order_acquire);
	void* item = array ? item_at(array, index_of(object)) : nullptr;
	if (item == nullptr)
	{
		return false;
	}
	const std::int32_t flags = mem::read<std::int32_t>(item, layout::object_item::flags);
	if ((flags & layout::internal_flag_garbage) != 0)
	{
		return true;
	}
	const std::int32_t* unreachable = g_unreachable_flag.load(std::memory_order_acquire);
	return unreachable != nullptr && (flags & *unreachable) != 0;
}

namespace
{

std::atomic<std::int32_t>* item_flags(const UObject* object) noexcept
{
	void* array = g_array.load(std::memory_order_acquire);
	void* item = object != nullptr && array != nullptr ? item_at(array, index_of(object)) : nullptr;
	return item != nullptr ? reinterpret_cast<std::atomic<std::int32_t>*>(mem::at(item, layout::object_item::flags))
						   : nullptr;
}

} // namespace

void add_to_root(UObject* object) noexcept
{
	if (auto* flags = item_flags(object))
	{
		flags->fetch_or(layout::internal_flag_root_set, std::memory_order_relaxed);
	}
}

void remove_from_root(UObject* object) noexcept
{
	if (auto* flags = item_flags(object))
	{
		flags->fetch_and(~layout::internal_flag_root_set, std::memory_order_relaxed);
	}
}

bool is_rooted(const UObject* object) noexcept
{
	const auto* flags = item_flags(object);
	return flags != nullptr && (flags->load(std::memory_order_relaxed) & layout::internal_flag_root_set) != 0;
}

UStruct* super_struct(const UStruct* structure) noexcept
{
	return structure ? static_cast<UStruct*>(mem::ptr(structure, layout::ustruct::super_struct)) : nullptr;
}

std::wstring path_of(const UObject* object)
{
	if (object == nullptr)
	{
		return {};
	}
	std::wstring name = names::to_string(name_of(object));
	if (UObject* outer = outer_of(object))
	{
		return path_of(outer) + L"." + name;
	}
	return name;
}

UObject* find_object(std::wstring_view path)
{
	const std::wstring key = to_lower(path);
	if (const auto found = g_path_cache.find(key); found != g_path_cache.end())
	{
		if (UObject* cached = found->second.get())
		{
			journal::record_object(cached);
			return cached;
		}
		g_path_cache.erase(found);
	}

	const std::vector<std::wstring> segments = split_path(path);
	if (segments.empty())
	{
		return nullptr;
	}

	UObject* result = nullptr;
	for_each(
		[&](UObject* object, std::int32_t)
		{
			if (result == nullptr && matches_chain(object, segments) && !is_garbage(object))
			{
				result = object;
			}
		});
	if (result != nullptr)
	{
		g_path_cache.emplace(key, Weak::from(result));
		journal::record_object(result);
	}
	return result;
}

} // namespace objects

Weak Weak::from(UObject* object) noexcept
{
	Weak weak;
	if (object == nullptr)
	{
		return weak;
	}
	void* array = g_array.load(std::memory_order_acquire);
	weak.m_index = objects::index_of(object);
	void* item = array ? item_at(array, weak.m_index) : nullptr;
	if (item == nullptr)
	{
		weak.m_index = -1;
		return weak;
	}

	// Serial numbers are allocated lazily; allocate one the way the engine does so our weak references stay
	// consistent with the engine's.
	auto* serial = reinterpret_cast<std::atomic<std::int32_t>*>(mem::at(item, layout::object_item::serial_number));
	std::int32_t current = serial->load(std::memory_order_acquire);
	if (current == 0)
	{
		auto* master
			= reinterpret_cast<std::atomic<std::int32_t>*>(mem::at(array, layout::object_array::master_serial));
		std::int32_t allocated = master->fetch_add(1, std::memory_order_relaxed) + 1;
		std::int32_t expected = 0;
		if (!serial->compare_exchange_strong(expected, allocated, std::memory_order_acq_rel))
		{
			allocated = expected;
		}
		current = allocated;
	}
	weak.m_serial = current;
	return weak;
}

UObject* Weak::get() const noexcept
{
	if (m_index < 0)
	{
		return nullptr;
	}
	void* array = g_array.load(std::memory_order_acquire);
	void* item = array ? item_at(array, m_index) : nullptr;
	if (item == nullptr)
	{
		return nullptr;
	}
	if (mem::read<std::int32_t>(item, layout::object_item::serial_number) != m_serial)
	{
		return nullptr;
	}
	UObject* object = static_cast<UObject*>(mem::ptr(item, layout::object_item::object));
	return (object != nullptr && !objects::is_garbage(object)) ? object : nullptr;
}

namespace
{

// The objects Rooted references hold: how many hold each, and whether they put it in the root set
struct Hold
{
	std::int32_t holders = 0;
	bool added = false;
};

std::unordered_map<std::uint64_t, Hold>& holds()
{
	static std::unordered_map<std::uint64_t, Hold> map;
	return map;
}

} // namespace

Rooted::Rooted(UObject* object) : m_object(Weak::from(object))
{
	if (m_object.get() == nullptr)
	{
		m_object = {};
		return;
	}
	Hold& hold = holds()[m_object.pack()];
	if (hold.holders++ == 0)
	{
		hold.added = !objects::is_rooted(object);
		if (hold.added)
		{
			objects::add_to_root(object);
		}
	}
}

Rooted::Rooted(Rooted&& other) noexcept : m_object(std::exchange(other.m_object, {}))
{}

Rooted& Rooted::operator=(Rooted&& other) noexcept
{
	if (this != &other)
	{
		release();
		m_object = std::exchange(other.m_object, {});
	}
	return *this;
}

Rooted::~Rooted()
{
	release();
}

void Rooted::release() noexcept
{
	const auto it = holds().find(m_object.pack());
	if (it != holds().end() && --it->second.holders == 0)
	{
		if (UObject* object = m_object.get(); object != nullptr && it->second.added)
		{
			objects::remove_from_root(object);
		}
		holds().erase(it);
	}
	m_object = {};
}

} // namespace e33::ue
