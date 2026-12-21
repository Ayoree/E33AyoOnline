#include <e33/ue/memory.hpp>

#include <e33/ue/layout.hpp>

#include <atomic>
#include <cstring>
#include <utility>

namespace e33::ue
{

namespace memory
{

namespace
{

using MallocFn = void*(__fastcall*)(std::size_t size, std::uint32_t alignment);
using FreeFn = void(__fastcall*)(void* pointer);

std::atomic<MallocFn> g_malloc = nullptr;
std::atomic<FreeFn> g_free = nullptr;

} // namespace

void init(void* malloc_function, void* free_function) noexcept
{
	g_malloc.store(reinterpret_cast<MallocFn>(malloc_function), std::memory_order_release);
	g_free.store(reinterpret_cast<FreeFn>(free_function), std::memory_order_release);
}

bool is_ready() noexcept
{
	return g_malloc.load(std::memory_order_acquire) != nullptr && g_free.load(std::memory_order_acquire) != nullptr;
}

void* alloc(std::size_t size, std::uint32_t alignment) noexcept
{
	const MallocFn function = g_malloc.load(std::memory_order_acquire);
	return function != nullptr ? function(size, alignment) : nullptr;
}

void free(void* pointer) noexcept
{
	const FreeFn function = g_free.load(std::memory_order_acquire);
	if (pointer != nullptr && function != nullptr)
	{
		function(pointer);
	}
}

} // namespace memory

std::wstring read_string(const ArrayHeader& string)
{
	if (string.data == nullptr || string.num <= 1)
	{
		return {};
	}
	return std::wstring(static_cast<const wchar_t*>(string.data), static_cast<std::size_t>(string.num - 1));
}

bool assign(ArrayHeader& array, std::span<const std::byte> elements, std::size_t element_size) noexcept
{
	memory::free(array.data);
	array = {};
	if (elements.empty())
	{
		return true;
	}
	array.data = memory::alloc(elements.size());
	if (array.data == nullptr)
	{
		return false;
	}
	std::memcpy(array.data, elements.data(), elements.size());
	array.num = static_cast<std::int32_t>(elements.size() / element_size);
	array.max = array.num;
	return true;
}

String::String(std::wstring_view text)
{
	if (text.empty())
	{
		return;
	}
	const auto count = static_cast<std::int32_t>(text.size() + 1);
	auto* data = static_cast<wchar_t*>(memory::alloc(static_cast<std::size_t>(count) * sizeof(wchar_t)));
	if (data == nullptr)
	{
		return;
	}
	std::memcpy(data, text.data(), text.size() * sizeof(wchar_t));
	data[text.size()] = L'\0';
	m_header = { data, count, count };
}

String::String(String&& other) noexcept : m_header(std::exchange(other.m_header, {}))
{}

String& String::operator=(String&& other) noexcept
{
	if (this != &other)
	{
		memory::free(m_header.data);
		m_header = std::exchange(other.m_header, {});
	}
	return *this;
}

String::~String()
{
	memory::free(m_header.data);
}

String String::adopt(ArrayHeader header) noexcept
{
	String string;
	string.m_header = header;
	return string;
}

std::wstring_view String::view() const noexcept
{
	if (m_header.data == nullptr || m_header.num <= 1)
	{
		return {};
	}
	return { static_cast<const wchar_t*>(m_header.data), static_cast<std::size_t>(m_header.num - 1) };
}

ArrayHeader String::release() noexcept
{
	return std::exchange(m_header, {});
}

namespace
{

using TextDataFn = void(__fastcall*)(void* data);

void call_text_data(void* data, std::uint32_t slot) noexcept
{
	if (data != nullptr)
	{
		const auto* vtable = *static_cast<const std::byte* const*>(data);
		TextDataFn function;
		std::memcpy(&function, vtable + slot, sizeof(function));
		function(data);
	}
}

} // namespace

Text::Text(const Text& other) noexcept : m_header(other.m_header)
{
	call_text_data(m_header.data, layout::text_data::add_ref);
}

Text& Text::operator=(const Text& other) noexcept
{
	if (this != &other)
	{
		call_text_data(other.m_header.data, layout::text_data::add_ref);
		call_text_data(m_header.data, layout::text_data::release);
		m_header = other.m_header;
	}
	return *this;
}

Text::Text(Text&& other) noexcept : m_header(std::exchange(other.m_header, {}))
{}

Text& Text::operator=(Text&& other) noexcept
{
	if (this != &other)
	{
		call_text_data(m_header.data, layout::text_data::release);
		m_header = std::exchange(other.m_header, {});
	}
	return *this;
}

Text::~Text()
{
	call_text_data(m_header.data, layout::text_data::release);
}

Text Text::adopt(TextHeader header) noexcept
{
	Text text;
	text.m_header = header;
	return text;
}

Text Text::copy_of(const TextHeader& header) noexcept
{
	call_text_data(header.data, layout::text_data::add_ref);
	return adopt(header);
}

TextHeader Text::release() noexcept
{
	return std::exchange(m_header, {});
}

Bytes::Bytes(Bytes&& other) noexcept : m_header(std::exchange(other.m_header, {}))
{}

Bytes& Bytes::operator=(Bytes&& other) noexcept
{
	if (this != &other)
	{
		memory::free(m_header.data);
		m_header = std::exchange(other.m_header, {});
	}
	return *this;
}

Bytes::~Bytes()
{
	memory::free(m_header.data);
}

Bytes Bytes::adopt(ArrayHeader header) noexcept
{
	Bytes bytes;
	bytes.m_header = header;
	return bytes;
}

std::span<const std::byte> Bytes::view() const noexcept
{
	if (m_header.data == nullptr || m_header.num <= 0)
	{
		return {};
	}
	return { static_cast<const std::byte*>(m_header.data), static_cast<std::size_t>(m_header.num) };
}

} // namespace e33::ue
