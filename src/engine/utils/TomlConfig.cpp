#include "utils/TomlConfig.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <sstream>
#include <string>
#include <vector>

#include "io/FileSystem.hpp"
#include "io/FileUtil.hpp"
#include "utils/EngineSettings.hpp"
#include "utils/Logger.hpp"
#include "utils/TextIni.hpp"
#include "utils/TomlParse.hpp"
#include <toml++/toml.hpp>

namespace aether
{
	namespace
	{
		// Use the TOML formatter for string escaping, including control characters.
		std::string QuoteTomlString(std::string_view value)
		{
			std::ostringstream out;
			out << toml::toml_formatter{toml::value{std::string(value)}};
			return out.str();
		}

		struct TextEdit
		{
			std::size_t begin = 0;
			std::size_t end = 0;
			std::string text;
		};

		// toml++ reports one-based lines and columns, with columns counted in code points.
		std::size_t ByteOffset(std::string_view text, toml::source_position position)
		{
			std::size_t offset = text.starts_with("\xEF\xBB\xBF") ? 3 : 0;
			for (toml::source_index line = 1; line < position.line; ++line)
			{
				const std::size_t newline = text.find('\n', offset);
				if (newline == std::string_view::npos)
				{
					return text.size();
				}
				offset = newline + 1;
			}
			for (toml::source_index column = 1; column < position.column && offset < text.size(); ++column)
			{
				++offset;
				while (offset < text.size() && (static_cast<unsigned char>(text[offset]) & 0xC0) == 0x80)
				{
					++offset;
				}
			}
			return offset;
		}

		std::size_t NextLine(std::string_view text, std::size_t offset)
		{
			const std::size_t newline = text.find('\n', offset);
			return newline == std::string_view::npos ? text.size() : newline + 1;
		}

		struct TomlLayout
		{
			struct Entry
			{
				std::size_t keyBegin = 0;
				std::size_t valueBegin = 0;
				std::size_t valueEnd = 0;
			};
			std::map<std::string, Entry, std::less<>> entries;
			// Where a new key goes: after the section's last key, or its header when empty.
			std::map<std::string, std::size_t, std::less<>> sectionEnds;
			std::map<std::string, std::size_t, std::less<>> sectionBegins;
		};

		void ReadLayout(std::string_view text, const toml::table& table, const std::string& prefix, TomlLayout& layout)
		{
			for (const auto& [key, node]: table)
			{
				const std::string fullKey = prefix + (prefix.empty() ? "" : ".") + text::ToLowerAscii(std::string(key.str()));
				if (const auto* child = node.as_table(); child != nullptr && !child->is_inline())
				{
					layout.sectionBegins[fullKey] = ByteOffset(text, child->source().begin);
					layout.sectionEnds[fullKey] = NextLine(text, layout.sectionBegins[fullKey]);
					ReadLayout(text, *child, fullKey, layout);
					continue;
				}
				const TomlLayout::Entry entry{ByteOffset(text, key.source().begin), ByteOffset(text, node.source().begin), ByteOffset(text, node.source().end)};
				layout.entries[fullKey] = entry;
				if (!prefix.empty())
				{
					auto& end = layout.sectionEnds[prefix];
					end = std::max(end, NextLine(text, entry.valueEnd));
				}
			}
		}

	} // namespace

	bool TomlConfig::Load(std::string_view tomlText)
	{
		m_values.clear();
		m_serialized_values.clear();
		m_dirty = false;
		return text::ParseToml(tomlText, [this](const text::IniEntry& entry)
		        {
			        m_values[entry.fullKey] = entry.value;
			        m_serialized_values[entry.fullKey] = entry.tomlValue;
		        });
	}


	void TomlConfig::Save(std::ostream& out, std::string_view headerComment) const
	{
		if (!headerComment.empty())
		{
			out << "# " << headerComment << "\n";
		}

		// Section-less (top-level) keys MUST be emitted before any [section]
		bool wroteAny = !headerComment.empty();
		for (const auto& [fullKey, rawValue]: m_serialized_values)
		{
			if (fullKey.contains('.'))
			{
				continue;
			}
			out << fullKey << " = " << rawValue << "\n";
			wroteAny = true;
		}

		std::string currentSection;
		for (const auto& [fullKey, rawValue]: m_serialized_values)
		{
			const auto dot = fullKey.find('.');
			if (dot == std::string::npos)
			{
				continue;
			}
			const std::string_view section = std::string_view(fullKey).substr(0, dot);
			const std::string_view key = std::string_view(fullKey).substr(dot + 1);

			if (section != currentSection)
			{
				if (wroteAny)
				{
					out << "\n";
				}
				currentSection = std::string(section);
				out << "[" << section << "]\n";
				wroteAny = true;
			}

			out << key << " = " << rawValue << "\n";
		}
	}

	std::string TomlConfig::UpdateText(std::string_view original, std::string_view headerComment) const
	{
		const auto rewrite = [&]
		{
			std::ostringstream out;
			Save(out, headerComment);
			return out.str();
		};

		TomlConfig before;
		const auto document = ParseTomlDocument(original);
		if (original.empty() || !document || !before.Load(original))
		{
			return rewrite();
		}
		if (before.m_serialized_values == m_serialized_values)
		{
			return std::string(original);
		}

		TomlLayout layout;
		ReadLayout(original, *document, {}, layout);
		const std::string newline = original.contains("\r\n") ? "\r\n" : "\n";

		std::vector<TextEdit> edits;
		for (const auto& [key, entry]: layout.entries)
		{
			const auto value = m_serialized_values.find(key);
			if (value == m_serialized_values.end())
			{
				const std::size_t previousLine = original.substr(0, entry.keyBegin).rfind('\n');
				edits.push_back({previousLine == std::string_view::npos ? 0 : previousLine + 1, NextLine(original, entry.valueEnd), {}});
			}
			else if (const auto old = before.m_serialized_values.find(key); old == before.m_serialized_values.end() || old->second != value->second)
			{
				edits.push_back({entry.valueBegin, entry.valueEnd, value->second});
			}
		}

		// A section whose last key was just removed goes too, unless it still holds comments.
		for (const auto& [section, begin]: layout.sectionBegins)
		{
			const auto inSection = [&section](const auto& entry) { return entry.first.starts_with(section + "."); };
			const std::size_t end = layout.sectionEnds.at(section);
			if (std::ranges::any_of(layout.entries, inSection) && std::ranges::none_of(m_serialized_values, inSection)
			        && !original.substr(begin, end - begin).contains('#'))
			{
				edits.push_back({begin, NextLine(original, begin), {}});
			}
		}

		std::string appended;
		std::string appendedSection;
		for (const auto& [key, value]: m_serialized_values)
		{
			const auto dot = key.find('.');
			if (layout.entries.contains(key) || dot == std::string::npos)
			{
				continue;
			}
			const std::string section = key.substr(0, dot);
			const std::string line = key.substr(dot + 1) + " = " + value + newline;
			if (const auto end = layout.sectionEnds.find(section); end != layout.sectionEnds.end())
			{
				const bool needsNewline = end->second == original.size() && !original.ends_with('\n');
				edits.push_back({end->second, end->second, needsNewline ? newline + line.substr(0, line.size() - newline.size()) : line});
				continue;
			}
			if (section != appendedSection)
			{
				appendedSection = section;
				appended += newline + "[" + section + "]" + newline;
			}
			appended += line;
		}

		std::string updated(original);
		std::ranges::stable_sort(edits, {}, &TextEdit::begin);
		for (auto edit = edits.rbegin(); edit != edits.rend(); ++edit)
		{
			updated.replace(edit->begin, edit->end - edit->begin, edit->text);
		}
		if (!appended.empty())
		{
			updated += (updated.ends_with('\n') ? "" : newline) + appended;
		}

		// Layouts the line edits cannot express (dotted or inline tables, new top-level keys)
		// must still save the right values, so anything that reads back differently is rewritten.
		TomlConfig after;
		return after.Load(updated) && after.m_serialized_values == m_serialized_values ? updated : rewrite();
	}

	bool TomlConfig::LoadFile(std::string_view fileName)
	{
#if defined(AETHERCORE_WEB_RUNTIME)
		return false;
#else
		const std::string virtualPath = std::format("config://{}.toml", fileName);

		if (io::FileSystem::IsInitialized())
		{
			try
			{
				if (io::FileSystem::Exists(virtualPath))
				{
					AE_EXPECT_OR_THROW(bytes, io::FileSystem::ReadFile(virtualPath));
					std::string text;
					text.resize(bytes.size());
					for (std::size_t i = 0; i < bytes.size(); ++i)
					{
						text[i] = static_cast<char>(bytes[i]);
					}
					return Load(text);
				}
			}
			catch (const std::exception& e)
			{
				AE_WARN(LogCategory::Engine, "VFS read failed ({}): {}", virtualPath, e.what());
			}
		}

		const std::string tomlName = std::format("{}.toml", fileName);
		const std::filesystem::path path = EngineSettingsIO::ResolvePath(tomlName);
		auto text = io::file_util::ReadText(path);
		if (!text)
		{
			return false;
		}

		return Load(*text);
#endif
	}

	bool TomlConfig::SaveIfDirty(std::string_view fileName, std::string_view headerComment)
	{
		if (!m_dirty)
		{
			return false;
		}
		if (!SaveFile(fileName, headerComment))
		{
			return false;
		}
		m_dirty = false;
		return true;
	}

	bool TomlConfig::SaveFile(std::string_view fileName, std::string_view headerComment) const
	{
#if defined(AETHERCORE_WEB_RUNTIME)
		return false;
#else
		const std::string tomlName = std::format("{}.toml", fileName);
		const std::filesystem::path path = EngineSettingsIO::ResolvePath(tomlName);

		std::ostringstream buffer;
		Save(buffer, headerComment);

		auto result = io::file_util::WriteText(path, buffer.str());
		if (!result)
		{
			AE_WARN(LogCategory::Engine, "Failed to write config file: {} - {}", path.string(), result.error().message);
			return false;
		}

		return true;
#endif
	}

	bool TomlConfig::LoadFromPath(const std::filesystem::path& path)
	{
#if defined(AETHERCORE_WEB_RUNTIME)
		auto text = io::FileSystem::ReadFileText(path.generic_string());
		return text && Load(*text);
#else
		auto text = io::file_util::ReadText(path);
		if (!text)
		{
			return false;
		}
		return Load(*text);
#endif
	}

	bool TomlConfig::SaveToPath(const std::filesystem::path& path, std::string_view headerComment) const
	{
#if defined(AETHERCORE_WEB_RUNTIME)
		std::ostringstream buffer;
		Save(buffer, headerComment);
		return io::FileSystem::WriteFileText(path.generic_string(), buffer.str()).has_value();
#else
		std::ostringstream buffer;
		Save(buffer, headerComment);
		if (auto result = io::file_util::WriteText(path, buffer.str()); !result)
		{
			AE_WARN(LogCategory::Engine, "Failed to write config file: {} - {}", path.string(), result.error().message);
			return false;
		}
		return true;
#endif
	}

	bool TomlConfig::GetBool(std::string_view key, bool defaultValue) const
	{
		const auto it = m_values.find(text::ToLowerAscii(std::string(key)));
		if (it == m_values.end())
		{
			return defaultValue;
		}
		const auto parsed = text::ParseBool(it->second);
		return parsed.has_value() ? *parsed : defaultValue;
	}

	float TomlConfig::GetFloat(std::string_view key, float defaultValue) const
	{
		const auto it = m_values.find(text::ToLowerAscii(std::string(key)));
		if (it == m_values.end())
		{
			return defaultValue;
		}
		const auto parsed = text::ParseFloat(it->second);
		return parsed.has_value() ? *parsed : defaultValue;
	}

	std::optional<double> TomlConfig::GetNumber(std::string_view key) const
	{
		const auto it = m_serialized_values.find(text::ToLowerAscii(std::string(key)));
		if (it == m_serialized_values.end())
		{
			return std::nullopt;
		}
		const auto table = ParseTomlDocument("value = " + it->second);
		if (!table)
		{
			return std::nullopt;
		}
		if (const auto* integer = (*table)["value"].as_integer())
		{
			return static_cast<double>(integer->get());
		}
		if (const auto* floating = (*table)["value"].as_floating_point())
		{
			return floating->get();
		}
		return std::nullopt;
	}

	std::string TomlConfig::GetRawString(std::string_view key, std::string_view defaultValue) const
	{
		const auto it = m_values.find(text::ToLowerAscii(std::string(key)));
		return it == m_values.end() ? std::string(defaultValue) : it->second;
	}

	std::string TomlConfig::GetString(std::string_view key, std::string_view defaultValue) const
	{
		const auto it = m_values.find(text::ToLowerAscii(std::string(key)));
		if (it == m_values.end())
		{
			return std::string(defaultValue);
		}
		return it->second.starts_with("uid://") ? io::FileSystem::ResolveAssetPath(it->second) : it->second;
	}

	void TomlConfig::SetValue(std::string_view key, std::string value, std::string serialized)
	{
		const std::string lowerKey = text::ToLowerAscii(std::string(key));
		auto& decoded = m_values[lowerKey];
		auto& encoded = m_serialized_values[lowerKey];
		if (decoded != value || encoded != serialized)
		{
			decoded = std::move(value);
			encoded = std::move(serialized);
			m_dirty = true;
		}
	}

	void TomlConfig::Set(std::string_view key, bool value)
	{
		const std::string str = value ? "true" : "false";
		SetValue(key, str, str);
	}

	void TomlConfig::Set(std::string_view key, float value)
	{
		std::string str = std::format("{}", value);
		if (str.find_first_of(".eE") == std::string::npos && str != "inf" && str != "-inf" && str != "nan" && str != "-nan")
		{
			str += ".0";
		}
		SetValue(key, str, str);
	}

	void TomlConfig::Set(std::string_view key, int value)
	{
		const std::string str = std::to_string(value);
		SetValue(key, str, str);
	}

	void TomlConfig::Set(std::string_view key, std::string_view value)
	{
		const std::string reference = io::FileSystem::AssetReference(value);
		SetValue(key, reference, QuoteTomlString(reference));
	}

	bool TomlConfig::Has(std::string_view key) const
	{
		return m_values.contains(text::ToLowerAscii(std::string(key)));
	}

	bool TomlConfig::SameValue(const TomlConfig& other, std::string_view key) const
	{
		if (!Has(key) || !other.Has(key))
		{
			return false;
		}
		const auto number = GetNumber(key);
		const auto otherNumber = other.GetNumber(key);
		if (number && otherNumber)
		{
			return static_cast<float>(*number) == static_cast<float>(*otherNumber);
		}
		return number.has_value() == otherNumber.has_value() && GetString(key) == other.GetString(key);
	}

	void TomlConfig::Erase(std::string_view key)
	{
		const std::string lowerKey = text::ToLowerAscii(std::string(key));
		m_serialized_values.erase(lowerKey);
		if (m_values.erase(lowerKey) > 0)
		{
			m_dirty = true;
		}
	}

	void TomlConfig::Clear()
	{
		m_values.clear();
		m_serialized_values.clear();
		m_dirty = false;
	}
} // namespace aether
