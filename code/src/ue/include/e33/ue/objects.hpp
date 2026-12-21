#pragma once

#include <e33/ue/fname.hpp>

#include <e33/core/pe.hpp>
#include <e33/core/sig.hpp>

#include <cstdint>
#include <expected>
#include <functional>
#include <string>
#include <string_view>

namespace e33::ue
{

// Opaque engine object. The layer never constructs one; it only holds pointers the engine owns and reads their
// fields through layout offsets.
struct UObject;
struct UClass;
struct UStruct;

namespace objects
{

// Points the layer at the FUObjectArray (the global the ue.object_array signature resolves to). The collector's
// state is unknown again until init_collector.
void init(void* array) noexcept;
[[nodiscard]] bool is_ready() noexcept;

using core::sig::make;
using core::sig::Need;
using core::sig::rip;

// The collector marks what it found unreachable, then purges it over later frames. An object marked so is gone: rooting
// it no longer saves it, and the purge frees it. `test GUnreachableObjectFlag, eax` on an object item's flags in
// IncrementalDestroyGarbage's loop
inline constexpr core::sig::Signature unreachable_flag = make("ue.gc_unreachable_flag",
	"48 8B 05 ?? ?? ?? ?? 48 63 C9 48 8B 1C C8 8B 43 08 85 05 ?? ?? ?? ?? 74 ?? 48 8B 1B", Need::optional, rip(19, 23));

// Resolves it; without it an object marked unreachable reads as alive until its purge.
[[nodiscard]] std::expected<void, std::string> install_collector(
	const core::sig::Report& report, const core::pe::Image& image);
// The seam install_collector fills: the global holding the current unreachable flag, whose value the collector swaps
// at each collection's end.
void init_collector(const std::int32_t* unreachable_flag) noexcept;

[[nodiscard]] std::int32_t num() noexcept;
// The object at `index`, or nullptr if the index is out of range or the slot is empty.
[[nodiscard]] UObject* by_index(std::int32_t index) noexcept;
void for_each(const std::function<void(UObject*, std::int32_t)>& fn);

[[nodiscard]] UClass* class_of(const UObject* object) noexcept;
[[nodiscard]] FName name_of(const UObject* object) noexcept;
[[nodiscard]] UObject* outer_of(const UObject* object) noexcept;
[[nodiscard]] std::int32_t index_of(const UObject* object) noexcept;
// Garbage, or marked unreachable by a collection whose purge is pending.
[[nodiscard]] bool is_garbage(const UObject* object) noexcept;
// Loaded from a package (RF_WasLoaded): a placed object, as opposed to one made at run time.
[[nodiscard]] bool was_loaded(const UObject* object) noexcept;
// A class default object or an archetype (RF_ClassDefaultObject, RF_ArchetypeObject): a class's defaults and its
// component templates, never in a world.
[[nodiscard]] bool is_template(const UObject* object) noexcept;

// The collector's root set (EInternalObjectFlags::RootSet), set and cleared as AddToRoot and RemoveFromRoot do: an
// object in it is never collected, nor anything it references. Game thread, outside a collection.
void add_to_root(UObject* object) noexcept;
void remove_from_root(UObject* object) noexcept;
[[nodiscard]] bool is_rooted(const UObject* object) noexcept;

// SuperStruct of a UStruct (a UClass is a UStruct), or nullptr at the top of the chain.
[[nodiscard]] UStruct* super_struct(const UStruct* structure) noexcept;

// Full path the way the engine prints it: "/Script/Engine.PlayerController",
// "/Game/UI/WBP_PauseMenu.WBP_PauseMenu_C". Outers join with '.'.
[[nodiscard]] std::wstring path_of(const UObject* object);

// Finds the single object with this full path, searching the array. Case-insensitive. The result is cached by a
// weak reference, so a later call is cheap while the object lives. Game thread only.
[[nodiscard]] UObject* find_object(std::wstring_view path);

} // namespace objects

// A reference that survives garbage collection: it names a slot and the serial number that lived there, and
// resolves to nullptr once that object is gone (garbage, marked unreachable, collected), even if the slot is reused.
// It keeps nothing alive: what only the mod keeps alive is held as Rooted.
class Weak
{
public:
	Weak() = default;
	[[nodiscard]] static Weak from(UObject* object) noexcept;

	[[nodiscard]] UObject* get() const noexcept;
	[[nodiscard]] bool valid() const noexcept
	{
		return get() != nullptr;
	}

	// The reference as one number and back, for holders that know no UE types; 0 is the empty reference.
	[[nodiscard]] std::uint64_t pack() const noexcept
	{
		return m_index < 0 ? 0
						   : (static_cast<std::uint64_t>(static_cast<std::uint32_t>(m_index)) << 32)
								 | static_cast<std::uint32_t>(m_serial);
	}
	[[nodiscard]] static Weak unpack(std::uint64_t packed) noexcept
	{
		Weak weak;
		if (packed != 0)
		{
			weak.m_index = static_cast<std::int32_t>(packed >> 32);
			weak.m_serial = static_cast<std::int32_t>(packed & 0xFFFFFFFFu);
		}
		return weak;
	}

private:
	std::int32_t m_index = -1;
	std::int32_t m_serial = 0;
};

// A strong reference: the object stays in the root set while any Rooted holds it. One that was there already (the
// engine put it there) stays there after. One already gone (is_garbage) is not held. Game thread.
class Rooted
{
public:
	Rooted() = default;
	explicit Rooted(UObject* object);
	Rooted(Rooted&& other) noexcept;
	Rooted& operator=(Rooted&& other) noexcept;
	Rooted(const Rooted&) = delete;
	Rooted& operator=(const Rooted&) = delete;
	~Rooted();

	[[nodiscard]] UObject* get() const noexcept
	{
		return m_object.get();
	}

private:
	void release() noexcept;

	Weak m_object;
};

} // namespace e33::ue
