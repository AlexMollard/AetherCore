#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>

namespace aether
{
	class TomlConfig
	{
	public:
		// False when the text does not parse, leaving the config EMPTY. Anything that loads,
		// edits and writes the same file must refuse to save on false: saving would replace
		// the file with only the keys it explicitly Set, destroying every other section.
		[[nodiscard]] bool Load(std::string_view tomlText);
		void Save(std::ostream& out, std::string_view headerComment = {}) const;

		// Applies this config to the text it was loaded from, touching only the lines whose
		// values changed, so comments, order and layout survive. For files people also edit.
		[[nodiscard]] std::string UpdateText(std::string_view original, std::string_view headerComment = {}) const;

		[[nodiscard]] bool LoadFile(std::string_view fileName);
		[[nodiscard]] bool SaveFile(std::string_view fileName, std::string_view headerComment = {}) const;
		bool SaveIfDirty(std::string_view fileName, std::string_view headerComment = {});

		[[nodiscard]] bool LoadFromPath(const std::filesystem::path& path);
		[[nodiscard]] bool SaveToPath(const std::filesystem::path& path, std::string_view headerComment = {}) const;

		[[nodiscard]] bool GetBool(std::string_view key, bool defaultValue) const;
		[[nodiscard]] float GetFloat(std::string_view key, float defaultValue) const;
		// Only TOML integer and floating-point nodes are accepted, not numeric strings.
		[[nodiscard]] std::optional<double> GetNumber(std::string_view key) const;
		[[nodiscard]] std::string GetString(std::string_view key, std::string_view defaultValue = {}) const;
		[[nodiscard]] std::string GetRawString(std::string_view key, std::string_view defaultValue = {}) const;

		void Set(std::string_view key, bool value);
		void Set(std::string_view key, float value);
		// Preserve integer type instead of routing through the float overload.
		void Set(std::string_view key, int value);
		void Set(std::string_view key, std::string_view value);

		// Without this, Set(key, "some string") silently writes `true`: a const char*
		// converts to bool by a standard conversion, which beats the user-defined
		// conversion to string_view during overload resolution. Every string literal
		// passed to Set would land in the bool overload and destroy the value.
		void Set(std::string_view key, const char* value)
		{
			Set(key, std::string_view(value != nullptr ? value : ""));
		}

		[[nodiscard]] bool IsDirty() const
		{
			return m_dirty;
		}

		void MarkClean()
		{
			m_dirty = false;
		}

		[[nodiscard]] bool Has(std::string_view key) const;

		// True when both hold the same value however it was written: 40 and 40.0, or an
		// asset's path and its uid.
		[[nodiscard]] bool SameValue(const TomlConfig& other, std::string_view key) const;

		// Removes a key if present. Used to drop settings that have been retired, so a file
		// heals on the next write instead of carrying dead keys forever.
		void Erase(std::string_view key);

		void Clear();

	private:
		void SetValue(std::string_view key, std::string value, std::string serialized);
		std::map<std::string, std::string, std::less<>> m_values;
		std::map<std::string, std::string, std::less<>> m_serialized_values;
		bool m_dirty = false;
	};
} // namespace aether
