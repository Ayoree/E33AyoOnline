#pragma once

#include <e33/core/pe.hpp>

#include <array>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace e33::core::sig
{

inline constexpr std::size_t max_pattern_size = 64;
inline constexpr std::size_t max_steps = 4;
inline constexpr std::size_t max_reported_hits = 4;

struct Pattern
{
	std::array<std::uint8_t, max_pattern_size> bytes{};
	std::array<bool, max_pattern_size> fixed{};
	std::size_t size = 0;
};

enum class PatternError
{
	empty,
	too_long,
	bad_token,
	no_fixed_byte,
};

namespace detail
{

constexpr int hex_digit(char c) noexcept
{
	if (c >= '0' && c <= '9')
	{
		return c - '0';
	}
	if (c >= 'a' && c <= 'f')
	{
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F')
	{
		return c - 'A' + 10;
	}
	return -1;
}

} // namespace detail

// IDA style: space separated hex bytes, "?" or "??" for any byte.
[[nodiscard]] constexpr std::expected<Pattern, PatternError> parse_pattern(std::string_view text) noexcept
{
	Pattern pattern;
	std::size_t i = 0;
	while (i < text.size())
	{
		if (text[i] == ' ')
		{
			++i;
			continue;
		}
		std::size_t end = i;
		while (end < text.size() && text[end] != ' ')
		{
			++end;
		}
		const std::string_view token = text.substr(i, end - i);
		i = end;

		if (pattern.size == max_pattern_size)
		{
			return std::unexpected(PatternError::too_long);
		}
		if (token == "?" || token == "??")
		{
			pattern.fixed[pattern.size++] = false;
			continue;
		}
		const int high = token.size() == 2 ? detail::hex_digit(token[0]) : -1;
		const int low = token.size() == 2 ? detail::hex_digit(token[1]) : -1;
		if (high < 0 || low < 0)
		{
			return std::unexpected(PatternError::bad_token);
		}
		pattern.bytes[pattern.size] = static_cast<std::uint8_t>(high * 16 + low);
		pattern.fixed[pattern.size++] = true;
	}

	if (pattern.size == 0)
	{
		return std::unexpected(PatternError::empty);
	}
	for (std::size_t k = 0; k < pattern.size; ++k)
	{
		if (pattern.fixed[k])
		{
			return pattern;
		}
	}
	return std::unexpected(PatternError::no_fixed_byte);
}

// A bad pattern literal fails compilation instead of failing at startup.
[[nodiscard]] consteval Pattern pattern(std::string_view text)
{
	const auto parsed = parse_pattern(text);
	if (!parsed)
	{
		throw "invalid signature pattern";
	}
	return *parsed;
}

// How a match becomes the address the code needs. Steps run in order on the RVA of the match.
struct Step
{
	enum class Kind : std::uint8_t
	{
		rip,
		add,
	};

	Kind kind;
	std::int32_t first;
	std::int32_t second;
};

// Follow a rel32 operand: target = match + next_offset + rel32 read at match + operand_offset.
// For `call rel32` or `jmp rel32` at the match start that is rip(1, 5).
[[nodiscard]] constexpr Step rip(std::int32_t operand_offset, std::int32_t next_offset) noexcept
{
	return { Step::Kind::rip, operand_offset, next_offset };
}

[[nodiscard]] constexpr Step add(std::int32_t delta) noexcept
{
	return { Step::Kind::add, delta, 0 };
}

enum class Need : bool
{
	optional,
	required,
};

struct Signature
{
	std::string_view name;
	Pattern pattern;
	std::array<Step, max_steps> steps{};
	std::size_t step_count = 0;
	Need need = Need::optional;
	std::string_view section = ".text";
};

// Declare signatures as `inline constexpr`: the report finds a result by the address of the object.
template<typename... Steps>
	requires(sizeof...(Steps) <= max_steps && (std::same_as<Steps, Step> && ...))
[[nodiscard]] consteval Signature make(std::string_view name, std::string_view pattern_text, Need need, Steps... steps)
{
	Signature signature{ .name = name, .pattern = pattern(pattern_text), .need = need };
	((signature.steps[signature.step_count++] = steps), ...);
	return signature;
}

enum class Outcome : std::uint8_t
{
	found,
	not_found,
	ambiguous,
	no_section,
	bad_step,
};

struct Entry
{
	const Signature* signature = nullptr;
	Outcome outcome = Outcome::not_found;
	std::uint32_t rva = 0;
	std::size_t hits = 0;
	std::array<std::uint32_t, max_reported_hits> hit_rvas{};
};

class Report
{
public:
	[[nodiscard]] std::span<const Entry> entries() const noexcept
	{
		return m_entries;
	}

	[[nodiscard]] const Entry* find(const Signature& signature) const noexcept;

	// RVA of the signature target, if it was found.
	[[nodiscard]] std::optional<std::uint32_t> rva(const Signature& signature) const noexcept;

	// True if every required signature was found.
	[[nodiscard]] bool complete() const noexcept;

	[[nodiscard]] std::chrono::microseconds elapsed() const noexcept
	{
		return m_elapsed;
	}

private:
	friend Report scan(const pe::Image& image, std::span<const Signature* const> signatures);

	std::vector<Entry> m_entries;
	std::chrono::microseconds m_elapsed{};
};

// Looks for each pattern in its section of the image and requires exactly one match.
[[nodiscard]] Report scan(const pe::Image& image, std::span<const Signature* const> signatures);

[[nodiscard]] std::string_view to_string(Outcome outcome) noexcept;

// One log line per signature plus the total time.
void log_report(const Report& report);

} // namespace e33::core::sig
