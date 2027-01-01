#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace aether::editor
{
	// The pieces of a refusal that are pure text over pure data, kept out of the server
	// so they can be tested without standing an editor up. Both exist because the
	// original refusals named a symptom the caller could not act on: "unknown method"
	// with no hint what the real one was, and a raw nlohmann type error naming neither
	// the method nor the parameter.

	// One entry of the method table, reduced to what a refusal needs.
	struct MethodIdentity
	{
		std::string name; // the dotted name
		std::string tool; // the MCP alias, which dispatch takes as well
	};

	// Message for a method name that does not exist: the closest real names, and how many
	// methods the requested namespace holds. A shared namespace ALONE is never a suggestion - it
	// ranks every method in the namespace equally and prints the first few alphabetically.
	[[nodiscard]] std::string DescribeUnknownMethod(std::string_view requested, const std::vector<MethodIdentity>& known);

	// The JSON type name as a refusal should spell it.
	[[nodiscard]] std::string_view JsonTypeName(const nlohmann::json& value);

	// Whether a value satisfies the type its schema declares. An unmodelled or absent
	// declared type passes: the handler is left to judge what the schema did not say.
	[[nodiscard]] bool JsonMatchesDeclaredType(const nlohmann::json& value, std::string_view declared);

	// What is wrong with a request's parameters against the schema its method declares, at any
	// depth, or empty. Names starting with '_' are client metadata and pass.
	[[nodiscard]] std::string DescribeParameterProblem(const nlohmann::json& params, const nlohmann::json& schema, std::string_view method);

	// Wherever a method takes an entity id ('id', 'parent' or 'ids', also inside a list of
	// items), a caller may give the entity's name. Resolve swaps names for ids before the
	// request is checked, and says what is wrong when a name does not pick out one entity.
	[[nodiscard]] std::string ResolveEntityNames(nlohmann::json& params, const nlohmann::json& schema, const std::function<std::vector<std::uint32_t>(const std::string&)>& find);

	// The same schema as callers should see it.
	void AdvertiseEntityNames(nlohmann::json& schema);

	// One short line on what a request was aimed at, for the log a person reads. Says
	// nothing of a request that mentions a password.
	[[nodiscard]] std::string DescribeParams(const nlohmann::json& params);

	// The same for why one failed.
	[[nodiscard]] std::string DescribeError(const nlohmann::json& error);
} // namespace aether::editor
