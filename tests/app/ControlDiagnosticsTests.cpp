#include <doctest/doctest.h>

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "editor/ControlDiagnostics.hpp"
#include "editor/ControlMethods.hpp"
#include "editor/TileText.hpp"

using aether::editor::DescribeUnknownMethod;
using aether::editor::JsonMatchesDeclaredType;
using aether::editor::JsonTypeName;
using aether::editor::MethodIdentity;
using nlohmann::json;

namespace
{
	// A slice of the real table: two crowded namespaces, one leaf name that also exists
	// elsewhere, and the aliases dispatch takes too.
	const std::vector<MethodIdentity>& Methods()
	{
		static const std::vector<MethodIdentity> methods = {
		        {"scene.entities", "list_entities"},
		        {"scene.get", "get_entity"},
		        {"scene.add_component", "add_component"},
		        {"scene.lights", "list_lights"},
		        {"scene.load", "load_scene"},
		        {"settings.get", "get_setting"},
		        {"settings.set", "set_setting"},
		        {"assets.list", "list_assets"},
		        {"render.stats", "render_stats"},
		        {"ui.scroll", "ui_scroll"},
		        {"viewport.screenshot", "screenshot"},
		        {"editor.windows", "list_windows"},
		        {"engine.play", "play"},
		};
		return methods;
	}
} // namespace

TEST_CASE("A wrong parameter is named at the place it stands, however deep")
{
	const json position{{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}};
	const json item{{"type", "object"}, {"properties", {{"name", {{"type", "string"}}}, {"position", position}, {"fields", {{"type", "object"}}}}}, {"required", {"name"}}};
	const json schema{{"type", "object"}, {"properties", {{"items", {{"type", "array"}, {"items", item}}}}}, {"required", {"items"}}};
	const auto problem = [&schema](const json& params) { return aether::editor::DescribeParameterProblem(params, schema, "scene.create_many"); };

	CHECK(problem({{"items", {{{"name", "a"}, {"position", {1, 2, 3}}}}}, {"_meta", 1}}).empty());
	CHECK(problem({{"items", {{{"name", "a"}, {"fields", {{"anything", 1}}}}}}}).empty());
	CHECK(problem({{"items", {{{"name", "a"}}, {{"name", "b"}, {"position", {1, 2}}}}}}).contains("items[1].position"));
	CHECK(problem({{"items", {{{"name", "a"}, {"parnet", 4}}}}}).contains("parnet"));
	CHECK(problem({{"items", {{{"position", {1, 2, 3}}}}}}).contains("name"));
	CHECK(problem({{"items", "a"}}).contains("items"));
	CHECK_FALSE(problem(json::object()).empty());
}

TEST_CASE("An entity name stands in for an id wherever a method takes one")
{
	const json id{{"type", "integer"}};
	const json item{{"type", "object"}, {"properties", {{"id", id}, {"type", {{"type", "string"}}}}}};
	json schema{{"type", "object"}, {"properties", {{"id", id}, {"layer", id}, {"ids", {{"type", "array"}, {"items", id}}}, {"items", {{"type", "array"}, {"items", item}}}}}};
	const auto find = [](const std::string& name) { return name == "Door" ? std::vector<std::uint32_t>{7} : name == "Coin" ? std::vector<std::uint32_t>{1, 2} : std::vector<std::uint32_t>{}; };
	const auto resolve = [&](json params) { const std::string problem = aether::editor::ResolveEntityNames(params, schema, find); return problem.empty() ? params : json(problem); };

	CHECK(resolve({{"id", "Door"}, {"layer", "Door"}}) == json{{"id", 7}, {"layer", "Door"}});
	CHECK(resolve({{"ids", {"Door", 3}}}) == json{{"ids", {7, 3}}});
	CHECK(resolve({{"items", {{{"id", "Door"}, {"type", "Door"}}}}}) == json{{"items", {{{"id", 7}, {"type", "Door"}}}}});
	CHECK(resolve({{"id", "Coin"}}).get<std::string>().contains("2 entities"));
	CHECK(resolve({{"items", {{{"id", "Gone"}}}}}).get<std::string>().contains("\"Gone\""));
	CHECK(resolve({{"id", 4}}) == json{{"id", 4}});

	aether::editor::AdvertiseEntityNames(schema);
	CHECK(schema["properties"]["items"]["items"]["properties"]["id"]["type"] == json{"integer", "string"});
	CHECK(schema["properties"]["layer"] == id);
}

TEST_CASE("A level drawn as text becomes cells and comes back the same")
{
	const json legend{{"1", 1}, {"0", 0}};
	const json cells = aether::editor::TileCellsFromRows({"111", "1 0"}, legend, -2, 5);
	REQUIRE(cells.size() == 5);
	CHECK(cells[0] == json{{"x", -2}, {"y", 5}, {"tile", 1}});
	CHECK(cells[4] == json{{"x", 0}, {"y", 4}, {"tile", 0}});
	const json back = aether::editor::TileRowsFromCells(cells, -2, 4, 0, 5);
	CHECK(back["rows"] == json{"111", "1 0"});
	CHECK(back["legend"] == legend);
	CHECK(back["topLeft"] == json{-2, 5});

	CHECK_FALSE(aether::editor::TileCellsFromRows({"."}, {{".", nullptr}}, 0, 0)[0].contains("tile"));
	CHECK(aether::editor::TileCellsFromRows({"#"}, legend, 0, 0)["error"].get<std::string>().contains("rows[0] column 0"));
	CHECK(aether::editor::TileCellsFromRows({"1"}, {{"ab", 1}}, 0, 0).contains("error"));
}

TEST_CASE("DescribeUnknownMethod suggests a near miss the caller can act on")
{
	// entity/entities and scrol/scroll are the shape a caller actually produces, and
	// neither is a subsequence of the name it was reaching for - a subsequence matcher
	// alone finds nothing here.
	const std::string entity = DescribeUnknownMethod("scene.entity", Methods());
	CHECK(entity.find("scene.entities") != std::string::npos);

	const std::string scroll = DescribeUnknownMethod("ui.scrol", Methods());
	CHECK(scroll.find("ui.scroll") != std::string::npos);

	const std::string stats = DescribeUnknownMethod("render.stat", Methods());
	CHECK(stats.find("render.stats") != std::string::npos);
}

TEST_CASE("DescribeUnknownMethod finds a leaf that lives in another namespace")
{
	// The caller guessed the wrong namespace, not the wrong verb.
	const std::string shot = DescribeUnknownMethod("editor.screenshot", Methods());
	CHECK(shot.find("viewport.screenshot") != std::string::npos);
}

TEST_CASE("DescribeUnknownMethod puts a near miss of an MCP alias first")
{
	CHECK(DescribeUnknownMethod("list_entity", Methods()).find("Closest: scene.entities") != std::string::npos);
	CHECK(DescribeUnknownMethod("scene.list_entities", Methods()).find("Closest: scene.entities") != std::string::npos);
}

TEST_CASE("DescribeUnknownMethod sees a noun and verb the wrong way round")
{
	CHECK(DescribeUnknownMethod("windows.list", Methods()).find("Closest: editor.windows") != std::string::npos);
	CHECK(DescribeUnknownMethod("play.start", Methods()).find("Closest: engine.play") != std::string::npos);
}

TEST_CASE("DescribeUnknownMethod does not treat a shared namespace as a suggestion")
{
	// Nothing in settings. resembles "list", so the reply must not rank the namespace
	// and print its members - that is noise wearing the shape of an answer. It should
	// still say the namespace exists and how big it is.
	const std::string listed = DescribeUnknownMethod("settings.list", Methods());
	CHECK(listed.find("settings.get") == std::string::npos);
	CHECK(listed.find("settings.set") == std::string::npos);
	CHECK(listed.find("'settings.' namespace has 2 methods") != std::string::npos);
	// And two shared leading letters is not a resemblance: "li" alone drags in lights,
	// line and list, which is how a suggestion list stops being worth reading.
	CHECK(listed.find("scene.lights") == std::string::npos);
	// A genuine leaf match elsewhere is still worth offering.
	CHECK(listed.find("assets.list") != std::string::npos);
}

TEST_CASE("DescribeUnknownMethod invents nothing for a name unlike anything")
{
	const std::string nonsense = DescribeUnknownMethod("totally_bogus", Methods());
	CHECK(nonsense.find("Closest:") == std::string::npos);
	CHECK(nonsense.find("describe") != std::string::npos);
}

TEST_CASE("JsonTypeName spells the type as a refusal should")
{
	CHECK(JsonTypeName(json("x")) == "string");
	CHECK(JsonTypeName(json(true)) == "boolean");
	CHECK(JsonTypeName(json(3)) == "integer");
	CHECK(JsonTypeName(json(3.5)) == "number");
	CHECK(JsonTypeName(json::array()) == "array");
	CHECK(JsonTypeName(json::object()) == "object");
	CHECK(JsonTypeName(json()) == "null");
}

TEST_CASE("JsonMatchesDeclaredType accepts what a handler can read and refuses what it cannot")
{
	CHECK(JsonMatchesDeclaredType(json(3), "integer"));
	CHECK(JsonMatchesDeclaredType(json(3), "number"));   // an int is a number
	CHECK_FALSE(JsonMatchesDeclaredType(json(3.5), "integer")); // but 3.5 is not an int
	CHECK(JsonMatchesDeclaredType(json("x"), "string"));
	CHECK_FALSE(JsonMatchesDeclaredType(json("x"), "number"));
	CHECK_FALSE(JsonMatchesDeclaredType(json("3"), "integer")); // a quoted number is a string
	CHECK(JsonMatchesDeclaredType(json(true), "boolean"));
	CHECK_FALSE(JsonMatchesDeclaredType(json(1), "boolean")); // 1 is not true
	CHECK(JsonMatchesDeclaredType(json::array({1, 2, 3}), "array"));
	CHECK_FALSE(JsonMatchesDeclaredType(json("here"), "array"));
	CHECK(JsonMatchesDeclaredType(json::object(), "object"));

	// A type the schema does not model, or does not declare, is the handler's business.
	CHECK(JsonMatchesDeclaredType(json("anything"), "someFutureType"));
	CHECK(JsonMatchesDeclaredType(json(7), ""));
}

TEST_CASE("Only targets on the render graph's heap are captured from memory of their own")
{
	using aether::editor::ParseHeapTransient;
	CHECK(ParseHeapTransient("RenderGraph.Transient.Aliased[15]") == 15u);
	CHECK(ParseHeapTransient("RenderGraph.Transient.Pooled[7]") == 7u);
	CHECK_FALSE(ParseHeapTransient("RenderGraph.Transient.Buffer.Aliased[15]"));
	CHECK_FALSE(ParseHeapTransient("RenderGraph.Transient.Aliased[]"));
	CHECK_FALSE(ParseHeapTransient("RenderGraph.Transient.Aliased[1x]"));
	CHECK_FALSE(ParseHeapTransient("PostProcess.FinalColor"));
}

TEST_CASE("A request is summed up by what it was aimed at")
{
	using aether::editor::DescribeError;
	using aether::editor::DescribeParams;
	CHECK(DescribeParams(json{{"name", "Textures"}, {"visible", true}}) == "Textures, visible");
	CHECK(DescribeParams(json{{"name", "Textures"}, {"visible", false}}) == "Textures, not visible");
	CHECK(DescribeParams(json{{"path", "C:/shots/Textures.png"}}) == "Textures.png");
	CHECK(DescribeParams(json{{"id", 5}, {"values", json::object()}}) == "id 5, values");
	CHECK(DescribeParams(json::object()).empty());
	CHECK(DescribeParams(json{{"key", "network.turnPassword"}, {"value", "hunter2"}}).empty());
	CHECK(DescribeError(json("two\nlines")) == "two lines");

	// 159 letters and then characters of two bytes each: the cut may not split one.
	const std::string longText = DescribeError(json(std::string(159, 'a') + "\xC3\xA9\xC3\xA9"));
	CHECK(longText == std::string(159, 'a') + "...");
}

TEST_CASE("A capture reply is held until the picture is saved")
{
	std::promise<std::string> saved;
	const auto poll = aether::editor::ReplyWhenCaptured(saved.get_future(), "a.png", "failed");
	CHECK_FALSE(poll().has_value());
	saved.set_value("a.png");
	CHECK(poll().value() == json{{"path", "a.png"}});

	std::promise<std::string> small;
	const auto withPreview = aether::editor::ReplyWhenCaptured(small.get_future(), "a.png", "failed", /*preview=*/true);
	small.set_value("a.png");
	CHECK(withPreview().value() == json{{"path", "a.png"}, {"preview", "a.png.jpg"}});

	std::promise<std::string> broken;
	const auto failing = aether::editor::ReplyWhenCaptured(broken.get_future(), "a.png", "failed");
	broken.set_value("");
	CHECK(failing().value() == json{{"error", "failed"}});

	std::promise<std::string> never;
	const auto late = aether::editor::ReplyWhenCaptured(never.get_future(), "a.png", "failed", /*preview=*/false, std::chrono::milliseconds(0));
	CHECK(late().value().value("status", "") == "requested (still saving)");
}
