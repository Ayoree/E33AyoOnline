#include "net_id.hpp"

#include <e33/net/hash.hpp>

#include <algorithm>
#include <array>
#include <cwctype>
#include <format>
#include <span>

namespace e33::game
{

namespace
{

void update_folded(net::Hasher& hasher, std::wstring_view text) noexcept
{
	std::array<wchar_t, 64> piece;
	while (!text.empty())
	{
		const std::size_t count = std::min(text.size(), piece.size());
		for (std::size_t i = 0; i < count; ++i)
		{
			piece[i] = static_cast<wchar_t>(std::towlower(text[i]));
		}
		hasher.update(std::as_bytes(std::span(piece.data(), count)));
		text.remove_prefix(count);
	}
}

} // namespace

std::uint64_t name_hash(std::wstring_view text) noexcept
{
	net::Hasher hasher;
	update_folded(hasher, text);
	return hasher.digest();
}

NetId placed_id(std::wstring_view path) noexcept
{
	return { Kind::placed, name_hash(path) };
}

PlacedIds::PlacedIds(std::wstring_view outer_path) noexcept
{
	update_folded(m_prefix, outer_path);
	constexpr wchar_t separator = L'.';
	m_prefix.update(std::as_bytes(std::span(&separator, 1)));
}

NetId PlacedIds::child(std::wstring_view name) const noexcept
{
	net::Hasher hasher = m_prefix;
	update_folded(hasher, name);
	return { Kind::placed, hasher.digest() };
}

NetId character_id(std::wstring_view key) noexcept
{
	return { Kind::character, name_hash(key) };
}

NetId enemy_id(std::int32_t spot) noexcept
{
	return { Kind::enemy, static_cast<std::uint32_t>(spot) };
}

NetId player_id(net::PlayerId player) noexcept
{
	return { Kind::player, player };
}

NetId named_id(std::string_view name) noexcept
{
	return { Kind::named, net::xxh64(std::as_bytes(std::span(name.data(), name.size()))) };
}

std::string_view to_string(Kind kind) noexcept
{
	switch (kind)
	{
		case Kind::none:
			return "none";
		case Kind::placed:
			return "placed";
		case Kind::character:
			return "character";
		case Kind::player:
			return "player";
		case Kind::named:
			return "named";
		case Kind::dynamic:
			return "dynamic";
		case Kind::enemy:
			return "enemy";
		case Kind::count:
			break;
	}
	return "?";
}

std::string to_string(NetId id)
{
	switch (id.kind)
	{
		case Kind::none:
			return "none";
		case Kind::player:
		case Kind::dynamic:
		case Kind::enemy:
			return std::format("{} {}", to_string(id.kind), id.value);
		default:
			return std::format("{} {:016x}", to_string(id.kind), id.value);
	}
}

} // namespace e33::game
