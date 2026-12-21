#pragma once

#include <e33/core/sig.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace e33::ue
{

namespace memory
{

// FMemory::Malloc(SIZE_T, uint32 alignment) and FMemory::Free(void*): the engine heap behind every FString and
// TArray. Both create GMalloc if it does not exist yet.
inline constexpr core::sig::Signature fmemory_malloc = core::sig::make("ue.fmemory_malloc",
	"48 89 5C 24 08 57 48 83 EC 20 48 8B F9 8B DA 48 8B 0D ?? ?? ?? ?? 48 85 C9 75 ?? 33 D2",
	core::sig::Need::required);
inline constexpr core::sig::Signature fmemory_free = core::sig::make(
	"ue.fmemory_free", "48 85 C9 74 ?? 53 48 83 EC 20 48 8B D9 48 8B 0D ?? ?? ?? ??", core::sig::Need::required);

void init(void* malloc_function, void* free_function) noexcept;
[[nodiscard]] bool is_ready() noexcept;

// Alignment 0 is the engine's default. Any thread.
[[nodiscard]] void* alloc(std::size_t size, std::uint32_t alignment = 0) noexcept;
void free(void* pointer) noexcept;

} // namespace memory

// FString and TArray: the data pointer, the element count and the capacity. An FString's count includes the
// terminator; an empty one has no allocation.
struct ArrayHeader
{
	void* data = nullptr;
	std::int32_t num = 0;
	std::int32_t max = 0;
};
static_assert(sizeof(ArrayHeader) == 16);

// Reads an FString in engine memory.
[[nodiscard]] std::wstring read_string(const ArrayHeader& string);

// A TArray in engine memory takes these elements, laid out as the array's, in an allocation of its own on the engine
// heap; its old one is freed. False without engine memory for them: the array is then empty.
bool assign(ArrayHeader& array, std::span<const std::byte> elements, std::size_t element_size) noexcept;

// An FString on the engine heap that this object frees.
class String
{
public:
	String() = default;
	explicit String(std::wstring_view text);
	String(String&& other) noexcept;
	String& operator=(String&& other) noexcept;
	~String();
	String(const String&) = delete;
	String& operator=(const String&) = delete;

	// Takes over an FString the engine filled.
	[[nodiscard]] static String adopt(ArrayHeader header) noexcept;

	[[nodiscard]] const ArrayHeader& header() const noexcept
	{
		return m_header;
	}
	[[nodiscard]] std::wstring_view view() const noexcept;
	// The allocation now belongs to whoever holds the returned header.
	[[nodiscard]] ArrayHeader release() noexcept;

private:
	ArrayHeader m_header{};
};

// An FText as laid out in engine memory.
struct TextHeader
{
	void* data = nullptr; // ITextData*
	std::uint32_t flags = 0;
	std::uint32_t padding = 0;
};
static_assert(sizeof(TextHeader) == 0x10);

// An FText holding one reference to its text data, which the engine's text data counts itself and frees at its last
// release. Empty, it holds none.
class Text
{
public:
	Text() = default;
	Text(const Text& other) noexcept;
	Text& operator=(const Text& other) noexcept;
	Text(Text&& other) noexcept;
	Text& operator=(Text&& other) noexcept;
	~Text();

	// Takes over the reference an FText the engine filled holds.
	[[nodiscard]] static Text adopt(TextHeader header) noexcept;
	// A reference of its own to the text data of an FText someone else holds.
	[[nodiscard]] static Text copy_of(const TextHeader& header) noexcept;

	[[nodiscard]] const TextHeader& header() const noexcept
	{
		return m_header;
	}
	[[nodiscard]] explicit operator bool() const noexcept
	{
		return m_header.data != nullptr;
	}
	// The reference now belongs to whoever holds the returned header.
	[[nodiscard]] TextHeader release() noexcept;

private:
	TextHeader m_header{};
};

// A TArray<uint8> on the engine heap that this object frees.
class Bytes
{
public:
	Bytes() = default;
	Bytes(Bytes&& other) noexcept;
	Bytes& operator=(Bytes&& other) noexcept;
	~Bytes();
	Bytes(const Bytes&) = delete;
	Bytes& operator=(const Bytes&) = delete;

	[[nodiscard]] static Bytes adopt(ArrayHeader header) noexcept;

	[[nodiscard]] std::span<const std::byte> view() const noexcept;

private:
	ArrayHeader m_header{};
};

} // namespace e33::ue
