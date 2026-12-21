#include <e33/core/perf.hpp>

#include <algorithm>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <utility>

namespace e33::core::perf
{

namespace
{

thread_local int t_open_totals = 0;

std::uint64_t pack(std::chrono::nanoseconds mean, std::chrono::nanoseconds worst) noexcept
{
	const auto half = [](std::chrono::nanoseconds time)
	{
		constexpr std::int64_t most = std::numeric_limits<std::uint32_t>::max();
		return static_cast<std::uint64_t>(std::clamp<std::int64_t>(time.count(), 0, most));
	};
	return half(mean) | (half(worst) << 32);
}

struct Registry
{
	std::mutex mutex;
	std::vector<std::unique_ptr<Section>> sections;
	Section game{ "game thread", Kind::total, Thread::game };
	Section render{ "render thread", Kind::total, Thread::render };

	Section& total(Thread thread) noexcept
	{
		return thread == Thread::game ? game : render;
	}
};

Registry& registry()
{
	static auto* const instance = new Registry;
	return *instance;
}

} // namespace

Section::Section(std::string name, Kind kind, Thread thread) : m_name(std::move(name)), m_kind(kind), m_thread(thread)
{}

void Section::add(std::chrono::nanoseconds time) noexcept
{
	m_frame += time;
}

std::chrono::nanoseconds Section::end_frame(Clock::time_point now) noexcept
{
	const std::chrono::nanoseconds frame = std::exchange(m_frame, {});
	if (!std::exchange(m_started, true))
	{
		m_second_start = now;
	}
	m_second += frame;
	m_worst = std::max(m_worst, frame);
	++m_frames;
	if (now - m_second_start >= std::chrono::seconds(1))
	{
		m_last.store(pack(m_second / m_frames, m_worst), std::memory_order_release);
		m_seconds.fetch_add(1, std::memory_order_release);
		m_second = {};
		m_worst = {};
		m_frames = 0;
		m_second_start = now;
	}
	return frame;
}

Figures Section::last() const noexcept
{
	const std::uint64_t last = m_last.load(std::memory_order_acquire);
	return { std::chrono::nanoseconds(last & 0xFFFF'FFFF), std::chrono::nanoseconds(last >> 32) };
}

Span::Span(Section* section) noexcept : m_section(section)
{
	if (section != nullptr)
	{
		m_counts = section->kind() == Kind::part || t_open_totals == 0;
		if (section->kind() == Kind::total)
		{
			++t_open_totals;
		}
	}
	m_start = Clock::now();
}

std::chrono::nanoseconds Span::stop() noexcept
{
	if (!std::exchange(m_open, false))
	{
		return m_time;
	}
	m_time = Clock::now() - m_start;
	if (m_section != nullptr)
	{
		if (m_section->kind() == Kind::total)
		{
			--t_open_totals;
		}
		if (m_counts)
		{
			m_section->add(m_time);
		}
	}
	return m_time;
}

Section& section(std::string_view name, Kind kind, Thread thread)
{
	Registry& r = registry();
	const std::scoped_lock lock(r.mutex);
	for (const std::unique_ptr<Section>& existing : r.sections)
	{
		if (existing->name() == name)
		{
			return *existing;
		}
	}
	return *r.sections.emplace_back(std::make_unique<Section>(std::string(name), kind, thread));
}

std::chrono::nanoseconds end_frame(Thread thread, Clock::time_point now, std::vector<FrameSection>* sections)
{
	Registry& r = registry();
	const std::scoped_lock lock(r.mutex);
	if (sections != nullptr)
	{
		sections->clear();
	}
	std::chrono::nanoseconds totals{};
	for (const std::unique_ptr<Section>& section : r.sections)
	{
		if (section->thread() == thread)
		{
			const std::chrono::nanoseconds frame = section->end_frame(now);
			if (section->kind() == Kind::total)
			{
				totals += frame;
			}
			if (sections != nullptr && frame > std::chrono::nanoseconds::zero())
			{
				sections->push_back({ section->name(), frame });
			}
		}
	}
	if (sections != nullptr)
	{
		std::ranges::stable_sort(*sections, std::ranges::greater{}, &FrameSection::time);
	}
	Section& total = r.total(thread);
	total.add(totals);
	return total.end_frame(now);
}

Figures thread_total(Thread thread)
{
	return registry().total(thread).last();
}

Second last_second(Thread thread)
{
	Registry& r = registry();
	// A thread's total ends its frames under this lock alone, so the number and the figures are of one second
	const std::scoped_lock lock(r.mutex);
	const Section& total = r.total(thread);
	return { total.seconds(), total.last() };
}

std::vector<Listed> list()
{
	Registry& r = registry();
	const std::scoped_lock lock(r.mutex);
	std::vector<Listed> out;
	out.reserve(r.sections.size());
	for (const std::unique_ptr<Section>& section : r.sections)
	{
		out.push_back({ section->name(), section->kind(), section->thread(), section->last() });
	}
	return out;
}

void Rate::roll(std::uint64_t total, Clock::time_point now) noexcept
{
	if (!std::exchange(m_started, true))
	{
		m_since = now;
		m_base = total;
		return;
	}
	const Clock::duration elapsed = now - m_since;
	if (elapsed < std::chrono::seconds(1))
	{
		return;
	}
	// In double: a dev window closed for an hour rolls an hour's nanoseconds at once
	m_per_second = static_cast<std::uint64_t>(
		static_cast<double>(total - m_base) / std::chrono::duration<double>(elapsed).count());
	m_base = total;
	m_since = now;
}

} // namespace e33::core::perf
