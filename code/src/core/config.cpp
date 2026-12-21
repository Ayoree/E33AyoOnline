#include <e33/core/config.hpp>

#include <e33/core/text.hpp>

#include <toml.hpp>

#include <algorithm>
#include <format>
#include <fstream>
#include <set>
#include <sstream>
#include <vector>

namespace e33::core::config
{

namespace
{

std::string_view type_name(toml::node_type type) noexcept
{
	switch (type)
	{
		case toml::node_type::table:
			return "a table";
		case toml::node_type::array:
			return "an array";
		case toml::node_type::string:
			return "a string";
		case toml::node_type::integer:
			return "an integer";
		case toml::node_type::floating_point:
			return "a float";
		case toml::node_type::boolean:
			return "a boolean";
		case toml::node_type::date:
		case toml::node_type::time:
		case toml::node_type::date_time:
			return "a date or time";
		case toml::node_type::none:
			break;
	}
	return "nothing";
}

} // namespace

struct Config::Impl
{
	toml::table table;
	std::string name;
	std::set<std::string, std::less<>> requested;
	std::vector<std::string> warnings;

	template<typename T>
	const toml::value<T>* find(std::string_view key, std::string_view expected, std::string_view fallback_text)
	{
		requested.emplace(key);
		const toml::node* node = table.at_path(key).node();
		if (node == nullptr)
		{
			return nullptr;
		}
		if (const auto* value = node->as<T>())
		{
			return value;
		}
		warnings.push_back(std::format(
			"{}: {}: expected {}, found {}; using {}", name, key, expected, type_name(node->type()), fallback_text));
		return nullptr;
	}

	void collect_unknown(const toml::table& source, const std::string& prefix)
	{
		for (const auto& [key, node] : source)
		{
			const std::string path = prefix.empty() ? std::string(key.str()) : std::format("{}.{}", prefix, key.str());
			if (const auto* child = node.as_table())
			{
				collect_unknown(*child, path);
			}
			else if (!requested.contains(path))
			{
				warnings.push_back(std::format("{}: unknown key {}; ignored", name, path));
			}
		}
	}
};

Config::Config() : m_impl(std::make_unique<Impl>())
{}

Config::~Config() = default;
Config::Config(Config&&) noexcept = default;
Config& Config::operator=(Config&&) noexcept = default;

Config::Source Config::load(const std::filesystem::path& file)
{
	m_impl->name = text::to_utf8(file.filename());
	std::error_code error;
	if (!std::filesystem::exists(file, error))
	{
		return Source::defaults;
	}

	std::ifstream stream(file, std::ios::binary);
	if (!stream)
	{
		m_impl->warnings.push_back(std::format("{}: cannot be read; using defaults", text::to_utf8(file.filename())));
		return Source::defaults;
	}
	std::ostringstream text;
	text << stream.rdbuf();
	return load_text(text.str(), text::to_utf8(file.filename()));
}

Config::Source Config::load_text(std::string_view text, std::string_view name)
{
	m_impl->name = name;
	toml::parse_result result = toml::parse(text, name);
	if (!result)
	{
		const toml::parse_error& failure = result.error();
		m_impl->warnings.push_back(std::format("{}:{}:{}: {}; using defaults", name, failure.source().begin.line,
			failure.source().begin.column, failure.description()));
		return Source::defaults;
	}
	m_impl->table = std::move(result).table();
	return Source::file;
}

bool Config::get_bool(std::string_view key, bool fallback)
{
	const auto* value = m_impl->find<bool>(key, "a boolean", fallback ? "true" : "false");
	return value != nullptr ? value->get() : fallback;
}

std::int64_t Config::get_int(std::string_view key, std::int64_t fallback, std::int64_t min, std::int64_t max)
{
	const auto* value = m_impl->find<std::int64_t>(key, "an integer", std::to_string(fallback));
	if (value == nullptr)
	{
		return fallback;
	}
	if (value->get() < min || value->get() > max)
	{
		m_impl->warnings.push_back(
			std::format("{}: {}: {} is outside {}..{}; using {}", m_impl->name, key, value->get(), min, max, fallback));
		return fallback;
	}
	return value->get();
}

double Config::get_double(std::string_view key, double fallback, double min, double max)
{
	m_impl->requested.emplace(key);
	const toml::node* node = m_impl->table.at_path(key).node();
	if (node == nullptr)
	{
		return fallback;
	}

	double result = fallback;
	if (const auto* floating = node->as<double>())
	{
		result = floating->get();
	}
	else if (const auto* integer = node->as<std::int64_t>())
	{
		result = static_cast<double>(integer->get());
	}
	else
	{
		m_impl->warnings.push_back(std::format(
			"{}: {}: expected a number, found {}; using {}", m_impl->name, key, type_name(node->type()), fallback));
		return fallback;
	}
	if (result < min || result > max)
	{
		m_impl->warnings.push_back(
			std::format("{}: {}: {} is outside {}..{}; using {}", m_impl->name, key, result, min, max, fallback));
		return fallback;
	}
	return result;
}

std::string Config::get_string(std::string_view key, std::string_view fallback)
{
	const auto* value = m_impl->find<std::string>(key, "a string", std::format("\"{}\"", fallback));
	return value != nullptr ? value->get() : std::string(fallback);
}

std::size_t Config::get_choice(std::string_view key, std::span<const std::string_view> choices, std::size_t fallback)
{
	const auto* value = m_impl->find<std::string>(key, "a string", std::format("\"{}\"", choices[fallback]));
	if (value == nullptr)
	{
		return fallback;
	}

	const auto found = std::ranges::find(choices, std::string_view(value->get()));
	if (found != choices.end())
	{
		return static_cast<std::size_t>(found - choices.begin());
	}

	std::string allowed;
	for (const std::string_view choice : choices)
	{
		allowed += allowed.empty() ? std::format("\"{}\"", choice) : std::format(", \"{}\"", choice);
	}
	m_impl->warnings.push_back(std::format(
		"{}: {}: \"{}\" is not one of {}; using \"{}\"", m_impl->name, key, value->get(), allowed, choices[fallback]));
	return fallback;
}

void Config::add_warning(std::string message)
{
	m_impl->warnings.push_back(std::format("{}: {}", m_impl->name, message));
}

void Config::finish()
{
	m_impl->collect_unknown(m_impl->table, {});
}

std::span<const std::string> Config::warnings() const noexcept
{
	return m_impl->warnings;
}

} // namespace e33::core::config
