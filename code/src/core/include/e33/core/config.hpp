#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace e33::core::config
{

// Settings from a TOML file. Keys are dotted paths ("log.level"). A missing key gives the fallback silently;
// a wrong type or a value out of range gives the fallback and a warning. Nothing here fails: the mod must
// start with whatever the file contains.
class Config
{
public:
	enum class Source
	{
		defaults,
		file,
	};

	Config();
	~Config();
	Config(Config&&) noexcept;
	Config& operator=(Config&&) noexcept;

	// A missing file is not a warning. A file that cannot be read or parsed is, and then everything is default.
	Source load(const std::filesystem::path& file);

	// For tests and for loading from memory; `name` is used in messages.
	Source load_text(std::string_view text, std::string_view name);

	[[nodiscard]] bool get_bool(std::string_view key, bool fallback);
	[[nodiscard]] std::int64_t get_int(std::string_view key, std::int64_t fallback, std::int64_t min, std::int64_t max);
	// Accepts a float or an integer; the fallback if the key is missing, another type, or out of range.
	[[nodiscard]] double get_double(std::string_view key, double fallback, double min, double max);
	[[nodiscard]] std::string get_string(std::string_view key, std::string_view fallback);
	// Index into `choices` of the string at `key`; `fallback` if the key is missing or not one of them.
	[[nodiscard]] std::size_t get_choice(
		std::string_view key, std::span<const std::string_view> choices, std::size_t fallback);

	// For problems the caller finds in the values it was given; reported like the ones found here.
	void add_warning(std::string message);

	// Call after all keys were read: adds a warning for every key in the file nobody asked for.
	void finish();

	[[nodiscard]] std::span<const std::string> warnings() const noexcept;

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace e33::core::config
