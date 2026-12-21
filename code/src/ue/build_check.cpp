#include <e33/ue/build_check.hpp>

#include <e33/ue/fname.hpp>
#include <e33/ue/frame.hpp>
#include <e33/ue/layout.hpp>
#include <e33/ue/reflection.hpp>

#include <array>
#include <cstddef>
#include <cstring>
#include <cwctype>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace e33::ue::build_check
{

namespace
{

constexpr std::wstring_view separators = L".:";
constexpr std::wstring_view system_library = L"/Script/Engine.KismetSystemLibrary";
constexpr std::wstring_view string_library = L"/Script/Engine.KismetStringLibrary";

// A path as find_object compares it: without case, '.' and ':' alike
std::wstring key_of(std::wstring_view path)
{
	std::wstring key(path);
	for (wchar_t& c : key)
	{
		c = c == L':' ? L'.' : static_cast<wchar_t>(std::towlower(c));
	}
	return key;
}

bool is_script(std::wstring_view path)
{
	return key_of(path).starts_with(L"/script/");
}

// The object a path's last segment is in: a hook's class, "/Game/A/B.B_C" for "/Game/A/B.B_C:Fn"
std::wstring_view outer_path(std::wstring_view path)
{
	const std::size_t last = path.find_last_of(separators);
	return last == std::wstring_view::npos ? std::wstring_view{} : path.substr(0, last);
}

// The asset a content path lives in, its first two segments: "/Game/A/B" and "B_C" for "/Game/A/B.B_C:Fn"
struct AssetPath
{
	std::wstring_view package;
	std::wstring_view asset;

	[[nodiscard]] std::wstring joined() const
	{
		return std::wstring(package) + L"." + std::wstring(asset);
	}
};

std::optional<AssetPath> asset_of(std::wstring_view path)
{
	const std::size_t first = path.find_first_of(separators);
	if (first == 0 || first == std::wstring_view::npos)
	{
		return std::nullopt;
	}
	const std::size_t second = path.find_first_of(separators, first + 1);
	const std::wstring_view asset
		= path.substr(first + 1, second == std::wstring_view::npos ? std::wstring_view::npos : second - first - 1);
	if (asset.empty())
	{
		return std::nullopt;
	}
	return AssetPath{ path.substr(0, first), asset };
}

// The paths the check looks for, in the order first asked, each with the object found under it.
class Index
{
public:
	void want(std::wstring_view path)
	{
		if (!path.empty() && m_by_key.try_emplace(key_of(path), m_slots.size()).second)
		{
			m_slots.push_back(Slot{ std::wstring(path), {} });
		}
	}

	// One walk of the object array for the paths not found yet: as find_object, the first object under a path that is
	// not garbage. An object's path is made only when its own name ends a path still looked for.
	void walk()
	{
		std::unordered_set<std::wstring> leaves;
		for (const Slot& slot : m_slots)
		{
			if (!slot.object.valid())
			{
				const std::wstring key = key_of(slot.path);
				leaves.insert(key.substr(key.find_last_of(L'.') + 1));
			}
		}
		if (leaves.empty())
		{
			return;
		}
		objects::for_each(
			[&](UObject* object, std::int32_t)
			{
				if (!leaves.contains(key_of(names::to_string(objects::name_of(object)))))
				{
					return;
				}
				const auto found = m_by_key.find(key_of(objects::path_of(object)));
				if (found != m_by_key.end() && !m_slots[found->second].object.valid() && !objects::is_garbage(object))
				{
					m_slots[found->second].object = Weak::from(object);
				}
			});
	}

	[[nodiscard]] UObject* find(std::wstring_view path) const
	{
		const auto found = m_by_key.find(key_of(path));
		return found != m_by_key.end() ? m_slots[found->second].object.get() : nullptr;
	}

	[[nodiscard]] std::vector<std::wstring> missing() const
	{
		std::vector<std::wstring> paths;
		for (const Slot& slot : m_slots)
		{
			if (!slot.object.valid())
			{
				paths.push_back(slot.path);
			}
		}
		return paths;
	}

private:
	struct Slot
	{
		std::wstring path;
		Weak object;
	};
	std::vector<Slot> m_slots;
	std::unordered_map<std::wstring, std::size_t> m_by_key;
};

bool has_member(const journal::Entry& entry, const UObject* owner)
{
	const auto* structure = reinterpret_cast<const UStruct*>(owner);
	switch (entry.kind)
	{
		case journal::Kind::object:
			return true;
		case journal::Kind::function:
			return reflection::find_function(reinterpret_cast<const UClass*>(owner), entry.member) != nullptr;
		case journal::Kind::property:
			return static_cast<bool>(reflection::find_property(structure, entry.member));
		case journal::Kind::prefix:
			return static_cast<bool>(reflection::find_property_prefix(structure, entry.member));
	}
	return false;
}

std::expected<FName, std::string> name_of(std::wstring_view text)
{
	auto frame = Frame::resolve(reflection::find_class(string_library), L"Conv_StringToName");
	if (!frame)
	{
		return std::unexpected(frame.error());
	}
	frame->set_string(L"InString", text);
	if (const auto called = frame->invoke_static(); !called)
	{
		return std::unexpected(called.error());
	}
	return frame->get<FName>(L"ReturnValue");
}

} // namespace

Result run(std::span<const journal::Entry> reference, std::span<const hooks::Registered> hooks, const Loader& load)
{
	const journal::Pause pause;
	Index index;
	// A content path's asset is looked for with it: one already loaded is not loaded again
	const auto want = [&](std::wstring_view path)
	{
		index.want(path);
		if (const std::optional<AssetPath> asset = asset_of(path); asset && !is_script(path))
		{
			index.want(asset->joined());
		}
	};
	for (const journal::Entry& entry : reference)
	{
		want(entry.kind == journal::Kind::object ? entry.member : entry.owner);
	}
	std::vector<hooks::Registered> distinct;
	std::set<std::pair<std::wstring, bool>> seen;
	for (const hooks::Registered& hook : hooks)
	{
		if (seen.emplace(key_of(hook.path), hook.whole_class).second)
		{
			distinct.push_back(hook);
			want(hook.path);
			if (!hook.whole_class)
			{
				want(outer_path(hook.path));
			}
		}
	}
	index.walk();

	Result result;
	std::unordered_map<std::wstring, std::size_t> assets; // an asset's key, its place in result.assets
	for (const std::wstring& path : index.missing())
	{
		const std::optional<AssetPath> asset = is_script(path) ? std::nullopt : asset_of(path);
		if (!asset || index.find(asset->joined()) != nullptr
			|| !assets.try_emplace(key_of(asset->joined()), result.assets.size()).second)
		{
			continue;
		}
		const auto loaded = load(asset->package, asset->asset, key_of(asset->asset).ends_with(L"_c"));
		result.assets.push_back(
			Asset{ asset->joined(), loaded && *loaded != nullptr, loaded ? std::string() : loaded.error() });
	}
	if (!result.assets.empty())
	{
		index.walk();
	}

	const auto status_of = [&](std::wstring_view path)
	{
		if (index.find(path) != nullptr)
		{
			return Status::found;
		}
		const std::optional<AssetPath> asset = asset_of(path);
		const auto loaded = asset ? assets.find(key_of(asset->joined())) : assets.end();
		return loaded != assets.end() && !result.assets[loaded->second].loaded ? Status::owner_not_loadable
																			   : Status::owner_missing;
	};
	for (const journal::Entry& entry : reference)
	{
		const std::wstring& path = entry.kind == journal::Kind::object ? entry.member : entry.owner;
		Status status = status_of(path);
		if (status == Status::found && !has_member(entry, index.find(path)))
		{
			status = Status::member_missing;
		}
		result.entries.push_back(EntryResult{ entry, status });
	}
	for (const hooks::Registered& hook : distinct)
	{
		Status status = status_of(hook.whole_class ? std::wstring_view(hook.path) : outer_path(hook.path));
		if (status == Status::found && !hook.whole_class && index.find(hook.path) == nullptr)
		{
			status = Status::member_missing;
		}
		result.hooks.push_back(HookResult{ hook.path, hook.whole_class, status });
	}
	return result;
}

std::expected<UObject*, std::string> load_blocking(std::wstring_view package, std::wstring_view asset, bool is_class)
{
	auto frame = Frame::resolve(
		reflection::find_class(system_library), is_class ? L"LoadClassAsset_Blocking" : L"LoadAsset_Blocking");
	if (!frame)
	{
		return std::unexpected(frame.error());
	}
	const auto package_name = name_of(package);
	if (!package_name)
	{
		return std::unexpected(package_name.error());
	}
	const auto asset_name = name_of(asset);
	if (!asset_name)
	{
		return std::unexpected(asset_name.error());
	}
	// A TSoftClassPtr is laid out as a TSoftObjectPtr
	std::array<std::byte, layout::soft_object_ptr::size> soft{};
	std::memcpy(soft.data() + layout::soft_object_ptr::package, &*package_name, sizeof(FName));
	std::memcpy(soft.data() + layout::soft_object_ptr::asset, &*asset_name, sizeof(FName));
	frame->set_raw(is_class ? L"AssetClass" : L"Asset", soft);
	if (const auto called = frame->invoke_static(); !called)
	{
		return std::unexpected(called.error());
	}
	return frame->get<UObject*>(L"ReturnValue");
}

} // namespace e33::ue::build_check
