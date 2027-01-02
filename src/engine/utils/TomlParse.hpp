#pragma once

#include <cmath>
#include <cstdlib>
#include <format>
#include <string_view>
#include <vector>

#include <toml++/toml.hpp>
#include "utils/Expected.hpp"

namespace aether
{
	inline Expected<toml::table> ParseTomlDocument(std::string_view text)
	{
#if TOML_EXCEPTIONS
		try
		{
			return toml::parse(text);
		}
		catch (const toml::parse_error& error)
		{
			AE_UNEXPECTED(AetherError::Asset(error.description()));
		}
#else
		auto parsed = toml::parse(text);
		if (!parsed)
		{
			AE_UNEXPECTED(AetherError::Asset(parsed.error().description()));
		}
		return std::move(parsed).table();
#endif
	}

	namespace toml_fields
	{
		[[nodiscard]] inline std::string_view Text(const toml::table& table, std::string_view key)
		{
			return table[key].value_or(std::string_view{});
		}

		// A missing or unusable number becomes the fallback.
		[[nodiscard]] inline float Number(const toml::table& table, std::string_view key, float fallback)
		{
			const auto value = static_cast<float>(table[key].value_or(static_cast<double>(fallback)));
			return std::isfinite(value) ? value : fallback;
		}

		// Written as 0.2, not as 0.20000000298.
		[[nodiscard]] inline double Short(float value)
		{
			return std::strtod(std::format("{}", value).c_str(), nullptr);
		}

		[[nodiscard]] inline std::vector<const toml::table*> Tables(const toml::table& table, std::string_view key)
		{
			std::vector<const toml::table*> out;
			if (const auto* array = table[key].as_array())
			{
				for (const auto& item: *array)
				{
					if (const auto* entry = item.as_table())
					{
						out.push_back(entry);
					}
				}
			}
			return out;
		}
	} // namespace toml_fields
} // namespace aether
