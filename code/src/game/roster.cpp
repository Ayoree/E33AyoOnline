#include "roster.hpp"

#include <algorithm>
#include <cctype>

namespace e33::game
{

bool same_character(std::string_view a, std::string_view b) noexcept
{
	return std::ranges::equal(a, b,
		[](char x, char y)
		{
			return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
		});
}

bool contains_character(std::span<const std::string> list, std::string_view character) noexcept
{
	return std::ranges::any_of(list,
		[&](const std::string& name)
		{
			return same_character(name, character);
		});
}

Owned distribute(std::span<const std::string> party, std::span<const net::PlayerId> players, const Owned& current,
	std::span<const std::pair<std::string, net::PlayerId>> given, const std::map<net::PlayerId, std::string>& walking)
{
	Owned out;
	for (const net::PlayerId player : players)
	{
		out[player];
	}
	const auto holder = [&](std::string_view character) -> std::vector<std::string>*
	{
		for (auto& [player, own] : out)
		{
			if (contains_character(own, character))
			{
				return &own;
			}
		}
		return nullptr;
	};
	const auto take = [&](std::string_view character)
	{
		if (std::vector<std::string>* own = holder(character))
		{
			std::erase_if(*own,
				[&](const std::string& name)
				{
					return same_character(name, character);
				});
		}
	};
	for (const std::string& character : party)
	{
		for (const auto& [player, own] : current)
		{
			if (out.contains(player) && contains_character(own, character) && holder(character) == nullptr)
			{
				out[player].push_back(character);
			}
		}
	}
	const auto given_to = [&](std::string_view character) -> std::optional<net::PlayerId>
	{
		for (const auto& [name, player] : given)
		{
			if (same_character(name, character))
			{
				return player;
			}
		}
		return std::nullopt;
	};
	for (const std::string& character : party)
	{
		if (const auto player = given_to(character); player && out.contains(*player))
		{
			take(character);
			out[*player].push_back(character);
		}
	}
	const auto fewest = [&]
	{
		return *std::ranges::min_element(players,
			[&](net::PlayerId a, net::PlayerId b)
			{
				return out[a].size() < out[b].size();
			});
	};
	for (const std::string& character : party)
	{
		if (holder(character) == nullptr && !players.empty())
		{
			out[fewest()].push_back(character);
		}
	}
	const auto in_party_order = [&](std::vector<std::string>& own)
	{
		const auto index = [&](const std::string& name)
		{
			return std::ranges::find_if(party,
					   [&](const std::string& entry)
					   {
						   return same_character(entry, name);
					   })
				   - party.begin();
		};
		std::ranges::sort(own,
			[&](const std::string& a, const std::string& b)
			{
				return index(a) < index(b);
			});
	};
	for (auto& [player, own] : out)
	{
		in_party_order(own);
	}
	for (;;)
	{
		const auto empty = std::ranges::find_if(players,
			[&](net::PlayerId player)
			{
				return out[player].empty();
			});
		if (empty == players.end())
		{
			break;
		}
		const net::PlayerId donor = *std::ranges::max_element(players,
			[&](net::PlayerId a, net::PlayerId b)
			{
				return out[a].size() < out[b].size();
			});
		std::vector<std::string>& own = out[donor];
		if (own.size() < 2)
		{
			break;
		}
		const auto walks = walking.find(donor);
		const auto rank = [&](const std::string& character)
		{
			const bool chosen = given_to(character) == donor;
			const bool walked = walks != walking.end() && same_character(walks->second, character);
			return (chosen ? 2 : 0) + (walked ? 1 : 0);
		};
		const auto pick = std::ranges::min_element(own,
			[&](const std::string& a, const std::string& b)
			{
				return rank(a) < rank(b);
			});
		std::string character = *pick;
		own.erase(pick);
		out[*empty].push_back(std::move(character));
	}
	return out;
}

std::optional<std::string> next_own(std::span<const std::string> own, std::string_view current)
{
	if (own.size() < 2)
	{
		return std::nullopt;
	}
	const auto at = std::ranges::find_if(own,
		[&](const std::string& name)
		{
			return same_character(name, current);
		});
	const std::size_t next = at == own.end() ? 0 : static_cast<std::size_t>(at - own.begin() + 1) % own.size();
	return own[next];
}

std::optional<std::string> Roster::of(net::PlayerId player) const
{
	const auto it = m_entries.find(player);
	if (it == m_entries.end())
	{
		return std::nullopt;
	}
	return it->second;
}

std::optional<net::PlayerId> Roster::holder(std::string_view character) const
{
	for (const auto& [player, name] : m_entries)
	{
		if (same_character(name, character))
		{
			return player;
		}
	}
	return std::nullopt;
}

void Roster::set(net::PlayerId player, std::string character)
{
	if (character.empty())
	{
		m_entries.erase(player);
	}
	else
	{
		m_entries[player] = std::move(character);
	}
}

void Roster::clear() noexcept
{
	m_entries.clear();
	m_owned.clear();
}

std::span<const std::string> Roster::owned(net::PlayerId player) const
{
	const auto it = m_owned.find(player);
	return it != m_owned.end() ? std::span<const std::string>(it->second) : std::span<const std::string>();
}

void Roster::set_owned(net::PlayerId player, std::vector<std::string> characters)
{
	if (characters.empty())
	{
		m_owned.erase(player);
	}
	else
	{
		m_owned[player] = std::move(characters);
	}
}

std::optional<net::PlayerId> Roster::owner(std::string_view character) const
{
	for (const auto& [player, own] : m_owned)
	{
		if (contains_character(own, character))
		{
			return player;
		}
	}
	return std::nullopt;
}

bool Roster::taken(std::string_view character) const
{
	return holder(character).has_value() || owner(character).has_value();
}

std::optional<std::string> Roster::first_free(const Characters& characters) const
{
	for (const std::vector<std::string>* list : { &characters.party, &characters.collection })
	{
		for (const std::string& name : *list)
		{
			if (!taken(name))
			{
				return name;
			}
		}
	}
	return std::nullopt;
}

std::optional<std::string> Roster::next_free(const Characters& characters, std::string_view current) const
{
	const std::vector<std::string>& order = characters.collection;
	if (order.empty())
	{
		return std::nullopt;
	}
	const auto at = std::ranges::find_if(order,
		[&](const std::string& name)
		{
			return same_character(name, current);
		});
	const std::size_t start = at == order.end() ? order.size() - 1 : static_cast<std::size_t>(at - order.begin());
	for (std::size_t step = 1; step <= order.size(); ++step)
	{
		const std::string& name = order[(start + step) % order.size()];
		if (!taken(name))
		{
			return name;
		}
	}
	return std::nullopt;
}

std::vector<net::PlayerId> Roster::stale(const Characters& characters) const
{
	std::vector<net::PlayerId> out;
	for (const auto& [player, name] : m_entries)
	{
		const bool walkable = std::ranges::any_of(characters.collection,
			[&](const std::string& entry)
			{
				return same_character(entry, name);
			});
		if (!walkable)
		{
			out.push_back(player);
		}
	}
	return out;
}

} // namespace e33::game
