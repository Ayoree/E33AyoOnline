#include <e33/core/sig.hpp>

#include <e33/core/log.hpp>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <thread>

namespace e33::core::sig
{

namespace
{

constexpr std::size_t max_scan_threads = 8;

struct Anchor
{
	std::size_t offset;
	std::size_t length;
};

// The longest run of fixed bytes: the part the fast search looks for
Anchor longest_fixed_run(const Pattern& pattern) noexcept
{
	Anchor best{ 0, 0 };
	std::size_t start = 0;
	for (std::size_t i = 0; i <= pattern.size; ++i)
	{
		if (i < pattern.size && pattern.fixed[i])
		{
			continue;
		}
		if (i - start > best.length)
		{
			best = { start, i - start };
		}
		start = i + 1;
	}
	return best;
}

bool matches_at(const Pattern& pattern, const std::uint8_t* candidate) noexcept
{
	for (std::size_t i = 0; i < pattern.size; ++i)
	{
		if (pattern.fixed[i] && pattern.bytes[i] != candidate[i])
		{
			return false;
		}
	}
	return true;
}

// Section offsets of all hits, up to max_reported_hits
std::vector<std::uint32_t> find_hits(const Pattern& pattern, std::span<const std::byte> haystack)
{
	std::vector<std::uint32_t> hits;
	const Anchor anchor = longest_fixed_run(pattern);
	if (haystack.size() < pattern.size)
	{
		return hits;
	}

	const auto* first = reinterpret_cast<const std::uint8_t*>(haystack.data());
	const auto* last = first + haystack.size();
	const std::boyer_moore_horspool_searcher searcher(
		pattern.bytes.data() + anchor.offset, pattern.bytes.data() + anchor.offset + anchor.length);

	// A hit of the anchor is a candidate only if the whole pattern fits around it
	const auto* search_from = first + anchor.offset;
	const auto* search_to = last - (pattern.size - anchor.offset - anchor.length);
	while (search_from < search_to && hits.size() < max_reported_hits)
	{
		const auto [hit, hit_end] = searcher(search_from, search_to);
		if (hit == search_to)
		{
			break;
		}
		const auto* candidate = hit - anchor.offset;
		if (matches_at(pattern, candidate))
		{
			hits.push_back(static_cast<std::uint32_t>(candidate - first));
		}
		search_from = hit + 1;
	}
	return hits;
}

std::optional<std::uint32_t> run_steps(
	const Signature& signature, const pe::Image& image, std::uint32_t match_rva) noexcept
{
	std::int64_t rva = match_rva;
	for (std::size_t i = 0; i < signature.step_count; ++i)
	{
		const Step& step = signature.steps[i];
		if (step.kind == Step::Kind::add)
		{
			rva += step.first;
		}
		else
		{
			const std::int64_t operand = rva + step.first;
			std::int32_t displacement;
			if (operand < 0 || static_cast<std::uint64_t>(operand) + sizeof(displacement) > image.size())
			{
				return std::nullopt;
			}
			std::memcpy(&displacement, image.base() + operand, sizeof(displacement));
			rva += step.second + displacement;
		}
		if (rva < 0 || static_cast<std::uint64_t>(rva) >= image.size())
		{
			return std::nullopt;
		}
	}
	return static_cast<std::uint32_t>(rva);
}

Entry scan_one(const pe::Image& image, const Signature& signature)
{
	Entry entry{ .signature = &signature };

	const pe::Section* section = image.find_section(signature.section);
	if (section == nullptr)
	{
		entry.outcome = Outcome::no_section;
		return entry;
	}

	const std::vector<std::uint32_t> hits = find_hits(signature.pattern, image.section_bytes(*section));
	entry.hits = hits.size();
	for (std::size_t i = 0; i < hits.size(); ++i)
	{
		entry.hit_rvas[i] = section->rva + hits[i];
	}

	if (hits.empty())
	{
		entry.outcome = Outcome::not_found;
	}
	else if (hits.size() > 1)
	{
		entry.outcome = Outcome::ambiguous;
	}
	else if (const auto target = run_steps(signature, image, entry.hit_rvas[0]))
	{
		entry.outcome = Outcome::found;
		entry.rva = *target;
	}
	else
	{
		entry.outcome = Outcome::bad_step;
	}
	return entry;
}

} // namespace

const Entry* Report::find(const Signature& signature) const noexcept
{
	const auto found = std::ranges::find(m_entries, &signature, &Entry::signature);
	return found == m_entries.end() ? nullptr : &*found;
}

std::optional<std::uint32_t> Report::rva(const Signature& signature) const noexcept
{
	const Entry* entry = find(signature);
	if (entry == nullptr || entry->outcome != Outcome::found)
	{
		return std::nullopt;
	}
	return entry->rva;
}

bool Report::complete() const noexcept
{
	return std::ranges::all_of(m_entries,
		[](const Entry& entry)
		{
			return entry.signature->need == Need::optional || entry.outcome == Outcome::found;
		});
}

Report scan(const pe::Image& image, std::span<const Signature* const> signatures)
{
	const auto started = std::chrono::steady_clock::now();

	Report report;
	report.m_entries.resize(signatures.size());

	// Each signature is a pass over the whole section, and they do not depend on each other
	std::atomic<std::size_t> next = 0;
	const auto work = [&]
	{
		for (std::size_t i = next.fetch_add(1); i < signatures.size(); i = next.fetch_add(1))
		{
			report.m_entries[i] = scan_one(image, *signatures[i]);
		}
	};
	const std::size_t workers = std::min(
		{ signatures.size(), static_cast<std::size_t>(std::thread::hardware_concurrency()), max_scan_threads });
	{
		std::vector<std::jthread> threads;
		for (std::size_t i = 1; i < workers; ++i)
		{
			threads.emplace_back(work);
		}
		work();
	}

	report.m_elapsed
		= std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started);
	return report;
}

std::string_view to_string(Outcome outcome) noexcept
{
	switch (outcome)
	{
		case Outcome::found:
			return "found";
		case Outcome::not_found:
			return "not found";
		case Outcome::ambiguous:
			return "ambiguous";
		case Outcome::no_section:
			return "section missing";
		case Outcome::bad_step:
			return "resolve step left the image";
	}
	return "unknown";
}

void log_report(const Report& report)
{
	for (const Entry& entry : report.entries())
	{
		const Signature& signature = *entry.signature;
		const char* need = signature.need == Need::required ? "required" : "optional";
		if (entry.outcome == Outcome::found)
		{
			log::info("sig {} ({}): rva 0x{:X}", signature.name, need, entry.rva);
			continue;
		}

		std::string hits;
		for (std::size_t i = 0; i < entry.hits; ++i)
		{
			hits += std::format(" 0x{:X}", entry.hit_rvas[i]);
		}
		const log::Level level = signature.need == Need::required ? log::Level::error : log::Level::warn;
		log::log(level, "sig {} ({}): {}{}{}", signature.name, need, to_string(entry.outcome),
			entry.hits > 0 ? ", hits at" : "", hits);
	}
	log::info("sig scan: {} signatures in {} us", report.entries().size(), report.elapsed().count());
}

} // namespace e33::core::sig
