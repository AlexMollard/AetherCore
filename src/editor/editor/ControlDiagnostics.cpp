#include "editor/ControlDiagnostics.hpp"

#include <algorithm>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "utils/FuzzyMatch.hpp"

namespace aether::editor
{
	using nlohmann::json;

	namespace
	{
		std::string_view NamespaceOf(std::string_view name)
		{
			const auto dot = name.rfind('.');
			return dot == std::string_view::npos ? std::string_view{} : name.substr(0, dot);
		}

		std::string_view LeafOf(std::string_view name)
		{
			const auto dot = name.rfind('.');
			return dot == std::string_view::npos ? name : name.substr(dot + 1);
		}
	} // namespace

	std::string_view JsonTypeName(const json& value)
	{
		if (value.is_string()) { return "string"; }
		if (value.is_boolean()) { return "boolean"; }
		if (value.is_number_integer()) { return "integer"; }
		if (value.is_number()) { return "number"; }
		if (value.is_array()) { return "array"; }
		if (value.is_object()) { return "object"; }
		if (value.is_null()) { return "null"; }
		return "unknown";
	}

	// Handlers read declared fields with p["key"].get<T>(), which throws when the
	// caller passed the wrong type - and the raw nlohmann message names neither the
	// method nor the parameter, so a caller saw "type must be number, but is string"
	// with no way to tell which argument it meant.
	bool JsonMatchesDeclaredType(const json& value, std::string_view declared)
	{
		if (declared == "number") { return value.is_number(); }
		if (declared == "integer") { return value.is_number_integer(); }
		if (declared == "string") { return value.is_string(); }
		if (declared == "boolean") { return value.is_boolean(); }
		if (declared == "array") { return value.is_array(); }
		if (declared == "object") { return value.is_object(); }
		return true; // no declared type, or one we do not model - leave it to the handler
	}

	namespace
	{
		// `path` is where in the request this value sits, such as "items[2].position".
		std::string ProblemAt(const json& value, const json& schema, const std::string& path, std::string_view method)
		{
			const std::string owner(method);
			if (const auto type = schema.find("type"); type != schema.end() && type->is_string() && !JsonMatchesDeclaredType(value, type->get<std::string>()))
			{
				return "parameter '" + path + "' of " + owner + " must be " + type->get<std::string>() + ", got " + std::string(JsonTypeName(value));
			}
			if (value.is_array())
			{
				const std::size_t least = schema.value("minItems", std::size_t{0});
				const std::size_t most = schema.value("maxItems", value.size());
				if (value.size() < least || value.size() > most)
				{
					return "parameter '" + path + "' of " + owner + " must have " + (least == most ? std::to_string(least) : std::to_string(least) + " to " + std::to_string(most)) + " entries, got " + std::to_string(value.size());
				}
				if (const auto items = schema.find("items"); items != schema.end())
				{
					for (std::size_t i = 0; i < value.size(); ++i)
					{
						if (std::string problem = ProblemAt(value[i], *items, path + "[" + std::to_string(i) + "]", method); !problem.empty())
						{
							return problem;
						}
					}
				}
				return {};
			}
			if (!value.is_object())
			{
				return {};
			}
			const std::string prefix = path.empty() ? std::string{} : path + ".";
			if (const auto required = schema.find("required"); required != schema.end())
			{
				for (const json& key: *required)
				{
					if (!value.contains(key.get<std::string>()))
					{
						return "missing required parameter: " + prefix + key.get<std::string>();
					}
				}
			}
			// An object that declares no properties takes any.
			const auto props = schema.find("properties");
			if (props == schema.end() || !props->is_object())
			{
				return {};
			}
			for (const auto& [key, child]: value.items())
			{
				if (key.starts_with('_'))
				{
					continue;
				}
				const auto declared = props->find(key);
				if (declared == props->end())
				{
					std::string accepted;
					for (const auto& [name, ignored]: props->items())
					{
						accepted += (accepted.empty() ? "" : ", ") + name;
					}
					return "unknown parameter: " + prefix + key + " (" + (path.empty() ? owner : path) + " accepts: " + (accepted.empty() ? "none" : accepted) + ")";
				}
				if (std::string problem = ProblemAt(child, *declared, prefix + key, method); !problem.empty())
				{
					return problem;
				}
			}
			return {};
		}
	} // namespace

	std::string DescribeParameterProblem(const json& params, const json& schema, std::string_view method)
	{
		return ProblemAt(params.is_object() ? params : json::object(), schema, {}, method);
	}

	namespace
	{
		bool TakesEntityId(std::string_view key, const json& schema)
		{
			return (key == "id" || key == "parent") && schema.value("type", json{}) == "integer";
		}

		bool TakesEntityIds(std::string_view key, const json& schema)
		{
			return key == "ids" && schema.value("type", json{}) == "array";
		}

		bool TakesItems(const json& schema)
		{
			const auto items = schema.find("items");
			return items != schema.end() && items->contains("properties");
		}
	} // namespace

	std::string ResolveEntityNames(json& params, const json& schema, const std::function<std::vector<std::uint32_t>(const std::string&)>& find)
	{
		const auto resolve = [&find](json& value) -> std::string
		{
			if (!value.is_string())
			{
				return {};
			}
			const std::vector<std::uint32_t> found = find(value.get_ref<const std::string&>());
			if (found.size() != 1)
			{
				return (found.empty() ? std::string("no entity is") : std::to_string(found.size()) + " entities are") + " named " + value.dump() + (found.empty() ? "; list_entities shows them" : "; use an id from list_entities");
			}
			value = found.front();
			return {};
		};
		const auto props = schema.find("properties");
		if (!params.is_object() || props == schema.end() || !props->is_object())
		{
			return {};
		}
		for (auto& [key, value]: params.items())
		{
			const auto declared = props->find(key);
			if (declared == props->end())
			{
				continue;
			}
			std::string problem = TakesEntityId(key, *declared) ? resolve(value) : std::string{};
			if (value.is_array() && (TakesEntityIds(key, *declared) || TakesItems(*declared)))
			{
				for (json& each: value)
				{
					problem = each.is_object() ? ResolveEntityNames(each, (*declared)["items"], find) : resolve(each);
					if (!problem.empty())
					{
						break;
					}
				}
			}
			if (!problem.empty())
			{
				return problem;
			}
		}
		return {};
	}

	void AdvertiseEntityNames(json& schema)
	{
		const auto props = schema.find("properties");
		if (props == schema.end() || !props->is_object())
		{
			return;
		}
		for (auto& [key, declared]: props->items())
		{
			if (TakesEntityId(key, declared))
			{
				declared["type"] = {"integer", "string"};
				declared["description"] = "entity id or name";
			}
			else if (TakesEntityIds(key, declared))
			{
				declared["items"] = {{"type", {"integer", "string"}}};
			}
			else if (TakesItems(declared))
			{
				AdvertiseEntityNames(declared["items"]);
			}
		}
	}

	// A bare "unknown method" hands back nothing the caller can act on, even though
	// the server knows every name it would have accepted. Callers reach for a
	// plausible-but-wrong name far more often than they misspell one, so the useful
	// signals are the namespace and the leaf, not edit distance alone.
	std::string DescribeUnknownMethod(std::string_view requested, const std::vector<MethodIdentity>& methods)
	{
		const std::string_view wantNamespace = NamespaceOf(requested);
		const std::string_view wantLeaf = LeafOf(requested);

		const auto sharedPrefix = [](std::string_view a, std::string_view b)
		{
			return static_cast<std::size_t>(std::ranges::mismatch(a, b).in1 - a.begin());
		};

		std::vector<std::pair<int, std::string>> scored;
		std::size_t inNamespace = 0;
		for (const MethodIdentity& m: methods)
		{
			const std::string_view leaf = LeafOf(m.name);
			if (!wantNamespace.empty() && NamespaceOf(m.name) == wantNamespace)
			{
				++inNamespace;
			}

			// Shared leading characters, so a near-miss like entity/entities or
			// scrol/scroll ranks first. Plain subsequence matching misses both of
			// those: neither is a subsequence of the name it was reaching for.
			// An undotted name was reaching for the tool alias, which dispatch takes too.
			const std::size_t prefix = std::max(sharedPrefix(leaf, wantLeaf), wantNamespace.empty() ? sharedPrefix(m.tool, requested) : 0);

			// Noun and verb the other way round: windows.list for editor.windows, play.start
			// for engine.play.
			const bool swapped = leaf == wantNamespace;

			// A tool's name behind a namespace: scene.create_entities for scene.create_many.
			const bool alias = m.tool == wantLeaf;

			const auto fuzzy = FuzzyMatch(requested, m.name);
			// Three characters, not two: "li" alone pulls in line/lights/list and turns
			// the suggestion into noise, while every real near-miss shares more.
			const bool similar = leaf == wantLeaf || swapped || alias || prefix >= 3 || fuzzy.has_value();
			if (!similar)
			{
				continue;
			}

			// A shared namespace alone is not a suggestion - it would rank every
			// method in the namespace equally and print the first few alphabetically.
			int score = static_cast<int>(prefix) * 5 + (leaf == wantLeaf ? 100 : 0) + (swapped ? 200 : 0) + (alias ? 300 : 0) + (fuzzy ? *fuzzy / 10 : 0);
			if (!wantNamespace.empty() && NamespaceOf(m.name) == wantNamespace)
			{
				score += 10;
			}
			scored.emplace_back(score, m.name);
		}

		std::string message = "unknown method: " + std::string(requested);
		if (!scored.empty())
		{
			std::sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
			scored.resize(std::min<std::size_t>(scored.size(), 5));

			std::string suggestion;
			for (const auto& [ignored, name]: scored)
			{
				suggestion += suggestion.empty() ? "" : ", ";
				suggestion += name;
			}
			message += ". Closest: " + suggestion;
		}
		if (inNamespace > 0)
		{
			message += ". The '" + std::string(wantNamespace) + ".' namespace has " + std::to_string(inNamespace) + " methods; list them with describe {\"filter\": \"" + std::string(wantNamespace) + ".\"}";
		}
		return message + ". Call 'describe' for the full list.";
	}

	namespace
	{
		std::string OneShortLine(std::string text)
		{
			constexpr std::size_t kMost = 160;
			std::replace(text.begin(), text.end(), '\n', ' ');
			if (text.size() > kMost)
			{
				std::size_t end = kMost;
				while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U)
				{
					--end; // not through the middle of a UTF-8 character
				}
				text.resize(end);
				text += "...";
			}
			return text;
		}
	} // namespace

	std::string DescribeParams(const nlohmann::json& params)
	{
		if (!params.is_object() || params.dump().find("assword") != std::string::npos)
		{
			return {};
		}
		std::string line;
		for (const auto& [key, value]: params.items())
		{
			line += line.empty() ? "" : ", ";
			if (value.is_string())
			{
				const auto& text = value.get_ref<const std::string&>();
				line += text.substr(text.find_last_of("/\\") + 1);
			}
			else if (value.is_boolean())
			{
				line += (value.get<bool>() ? "" : "not ") + key;
			}
			else
			{
				line += value.is_number() ? key + " " + value.dump() : key;
			}
		}
		return OneShortLine(std::move(line));
	}

	std::string DescribeError(const nlohmann::json& error)
	{
		return OneShortLine(error.is_string() ? error.get<std::string>() : error.dump());
	}
} // namespace aether::editor
