#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "animation/AnimationGraph.hpp"
#include "animation/AnimationSystem.hpp"
#include "animation/ClipCatalog.hpp"
#include "assets/GltfAsset.hpp"
#include "io/FileSystem.hpp"
#include "scene/Components.hpp"
#include "scene/World.hpp"

using namespace aether;
using Graph = AnimationGraph;

namespace
{
	enum Clip : std::uint32_t
	{
		kIdle, // 2 s
		kWalk, // 1 s
		kJump, // 1 s
	};

	struct Catalog final : ClipCatalog
	{
		std::uint32_t ClipCount(Entity) const override { return 3; }
		std::string_view ClipName(Entity, std::uint32_t index) const override { return index == kIdle ? "Idle" : index == kWalk ? "Walk" : index == kJump ? "Jump" : ""; }
		float ClipDuration(Entity, std::uint32_t index) const override { return index == kIdle ? 2.0f : 1.0f; }
		std::optional<std::uint32_t> FindNode(Entity, std::string_view) const override { return {}; }
		void Remap(Entity, assets::GltfAnimation&) const override {}
		void Compile(World&, Entity) const override {}
	};

	// Idle <-> Walk by speed, Jump from anywhere by trigger, back to Idle when it ends.
	Graph Locomotion()
	{
		Graph graph;
		graph.parameters = {{.name = "speed"}, {.name = "jump", .type = Graph::ParameterType::Trigger}, {.name = "pace", .value = 2.0f}};
		graph.states = {{.name = "Standing", .clip = "Idle"}, {.name = "Walking", .clip = "Walk", .speed = 0.5f, .speedParameter = 2}, {.name = "Jumping", .clip = "Jump", .looping = false, .position = {12.5f, -40.0f}}};
		graph.transitions = {
			{.from = 0, .to = 1, .fadeSeconds = 0.2f, .conditions = {{.parameter = 0, .test = Graph::Test::Greater, .value = 0.1f}}},
			{.from = 1, .to = 0, .fadeSeconds = 0.3f, .conditions = {{.parameter = 0, .test = Graph::Test::Less, .value = 0.1f}}},
			{.from = Graph::kAnyState, .to = 2, .fadeSeconds = 0.0f, .conditions = {{.parameter = 1, .test = Graph::Test::On}}},
			{.from = 2, .to = 0, .fadeSeconds = 0.25f, .exitTime = 1.0f},
		};
		return graph;
	}

	struct Scene
	{
		Catalog catalog;
		World world;
		AnimationSystem system;
		Entity actor;

		explicit Scene(Graph graph = Locomotion())
		{
			system.SetClipCatalog(&catalog);
			actor = world.Create();
			world.Emplace<TransformComponent>(actor);
			world.Emplace<SkinnedMeshComponent>(actor).clipIndex = kJump;
			world.Emplace<AnimationGraphComponent>(actor).graphPath = "test.animgraph.toml";
			PublishAnimationGraph(world, "test.animgraph.toml", std::move(graph));
		}

		[[nodiscard]] SkinnedMeshComponent& Skin() { return world.Get<SkinnedMeshComponent>(actor); }
		[[nodiscard]] AnimationGraphComponent& State() { return world.Get<AnimationGraphComponent>(actor); }
		[[nodiscard]] std::string_view Name() { return State().graph->states[static_cast<std::size_t>(State().state)].name; }
		void Set(std::string_view name, float value) { State().parameters[static_cast<std::size_t>(State().graph->FindParameter(name))] = value; }
		void Step(float dt = 0.1f) { system.Update(world, dt); }
	};
} // namespace

TEST_CASE("An animation graph survives being written and read")
{
	const Graph graph = Locomotion();
	const std::string text = graph.ToToml();
	const auto read = Graph::Parse(text);
	REQUIRE_MESSAGE(read.has_value(), text);
	CHECK(*read == graph);
	CHECK(text.contains("fade = 0.2\n"));

	const auto empty = Graph::Parse(Graph{}.ToToml());
	REQUIRE(empty.has_value());
	CHECK(*empty == Graph{});
}

TEST_CASE("An animation graph that does not add up is refused")
{
	const std::string header = "[graph]\nversion = 1\nentry = \"A\"\n[[parameter]]\nname = \"p\"\ntype = \"number\"\n[[state]]\nname = \"A\"\n";
	CHECK(Graph::Parse(header).has_value());
	for (const std::string& text: {
	             std::string("nonsense ="),
	             std::string("[material]\nname = \"x\"\n"),
	             std::string("[graph]\nversion = 2\n"),
	             std::string("[graph]\nversion = 1\nentry = \"B\"\n[[state]]\nname = \"A\"\n"),
	             header + "[[state]]\nname = \"A\"\n",
	             header + "[[state]]\nclip = \"Idle\"\n",
	             header + "[[state]]\nname = \"B\"\nspeed_parameter = \"q\"\n",
	             header + "[[parameter]]\nname = \"p\"\ntype = \"flag\"\n",
	             header + "[[parameter]]\nname = \"q\"\ntype = \"colour\"\n",
	             header + "[[transition]]\nfrom = \"A\"\nto = \"B\"\n",
	             header + "[[transition]]\nfrom = \"B\"\nto = \"A\"\n",
	             header + "[[transition]]\nto = \"A\"\nconditions = [{parameter = \"q\", test = \"on\"}]\n",
	             header + "[[transition]]\nto = \"A\"\nconditions = [{parameter = \"p\", test = \"on\"}]\n",
	     })
	{
		CAPTURE(text);
		CHECK_FALSE(Graph::Parse(text).has_value());
	}
}

TEST_CASE("An animation graph starts in its entry state and follows its conditions")
{
	Scene scene;
	scene.Step();
	CHECK(scene.Name() == "Standing");
	CHECK(scene.Skin().clipIndex == kIdle);
	CHECK(scene.Skin().blends.empty()); // nothing was showing to fade from
	CHECK(scene.Skin().animTime == doctest::Approx(0.1f));

	scene.Step();
	scene.Set("speed", 1.0f);
	scene.Step();
	CHECK(scene.Name() == "Walking");
	CHECK(scene.Skin().clipIndex == kWalk);
	CHECK(scene.Skin().playbackSpeed == 1.0f); // 0.5 x pace
	REQUIRE(scene.Skin().blends.size() == 1);
	CHECK(scene.Skin().blends[0].clipIndex == kIdle);
	CHECK(scene.Skin().blends[0].time == doctest::Approx(0.3f)); // goes on from where it was
	scene.Set("pace", 3.0f);
	scene.Step();
	CHECK(scene.Skin().playbackSpeed == 1.5f);
	scene.Set("speed", 0.0f);
	scene.Step();
	CHECK(scene.Name() == "Standing");
}

TEST_CASE("A trigger starts one transition from any state, and the state ends with its clip")
{
	Scene scene;
	scene.Step();
	scene.Set("jump", 1.0f);
	scene.Step();
	CHECK(scene.Name() == "Jumping");
	CHECK_FALSE(scene.Skin().looping);
	CHECK(scene.State().parameters[1] == 0.0f);
	for (int i = 0; i < 8; ++i)
	{
		scene.Step();
	}
	CHECK(scene.Name() == "Jumping");
	scene.Set("jump", 1.0f); // again, before it ends
	scene.Step();
	CHECK(scene.Name() == "Jumping");
	CHECK(scene.Skin().animTime == doctest::Approx(0.1f));
	scene.Step(0.95f);
	scene.Step();
	CHECK(scene.Name() == "Standing");
	CHECK(scene.Skin().looping);
}

TEST_CASE("A flag from any state does not restart the state it leads to")
{
	Graph graph = Locomotion();
	graph.SetParameterType(1, Graph::ParameterType::Flag);
	graph.transitions.pop_back();
	Scene scene(graph);
	scene.Step();
	scene.Set("jump", 1.0f);
	scene.Step();
	scene.Step();
	CHECK(scene.Name() == "Jumping");
	CHECK(scene.Skin().animTime == doctest::Approx(0.2f));
	CHECK(scene.State().parameters[1] == 1.0f);
}

TEST_CASE("An exit time past one waits for several rounds of a looping clip")
{
	Graph graph = Locomotion();
	graph.entry = 1;
	graph.transitions = {{.from = 1, .to = 0, .exitTime = 2.0f}};
	Scene scene(graph);
	scene.Step(0.0f);
	scene.Step(0.75f);
	scene.Step(0.75f);
	scene.Step(0.75f);
	CHECK(scene.Name() == "Walking");
	scene.Step(0.0f);
	CHECK(scene.Name() == "Standing");
}

TEST_CASE("An animation graph on a parent keeps every mesh in step, also one that arrives late")
{
	Scene scene;
	scene.Step();
	const Entity parent = scene.world.Create();
	scene.world.Emplace<AnimationGraphComponent>(parent) = scene.State();
	scene.world.Remove<AnimationGraphComponent>(scene.actor);
	scene.world.Emplace<HierarchyComponent>(parent, HierarchyComponent{.children = {scene.actor}});
	scene.Step();
	const Entity late = scene.world.Create();
	scene.world.Emplace<SkinnedMeshComponent>(late).clipIndex = kWalk;
	scene.world.Get<HierarchyComponent>(parent).children.push_back(late);
	scene.Step();
	CHECK(scene.world.Get<SkinnedMeshComponent>(late).clipIndex == kIdle);
	CHECK(scene.world.Get<SkinnedMeshComponent>(late).animTime == doctest::Approx(scene.Skin().animTime));
}

TEST_CASE("A state whose clip the model lacks is passed through instead of freezing the graph")
{
	Graph graph = Locomotion();
	graph.states[2].clip = "Backflip";
	Scene scene(graph);
	scene.Step();
	scene.Set("jump", 1.0f);
	scene.Step();
	CHECK(scene.Name() == "Jumping");
	CHECK(scene.Skin().clipIndex == kIdle);
	scene.Step();
	CHECK(scene.Name() == "Standing");
}

TEST_CASE("Editing a graph keeps the state and parameters of who uses it")
{
	Scene scene;
	scene.Set("speed", 1.0f);
	scene.Step();
	scene.Step();
	REQUIRE(scene.Name() == "Walking");
	const float time = scene.Skin().animTime;
	Graph edited = *scene.State().graph;
	edited.RemoveParameter(1);
	edited.RemoveState(0);
	PublishAnimationGraph(scene.world, "test.animgraph.toml", edited);
	CHECK(scene.Name() == "Walking");
	CHECK(scene.State().parameters == std::vector{1.0f, 2.0f});
	scene.Step();
	CHECK(scene.Name() == "Walking");
	CHECK(scene.Skin().animTime == doctest::Approx(time + 0.1f));
	edited.RemoveState(0);
	PublishAnimationGraph(scene.world, "test.animgraph.toml", edited);
	scene.Step();
	CHECK(scene.Name() == "Jumping"); // its state is gone, so it starts over
}

TEST_CASE("Removing states and parameters keeps the rest of the graph pointing at the same things")
{
	Graph graph = Locomotion();
	graph.entry = 2;
	graph.RemoveState(0);
	CHECK(graph.entry == 1);
	REQUIRE(graph.transitions.size() == 1);
	CHECK(graph.transitions[0].from == Graph::kAnyState);
	CHECK(graph.transitions[0].to == 1);
	graph.RemoveParameter(0);
	CHECK(graph.states[0].speedParameter == 1);
	REQUIRE(graph.transitions.size() == 1);
	CHECK(graph.transitions[0].conditions[0].parameter == 0);
	graph.RemoveParameter(0);
	CHECK(graph.transitions.empty()); // it waited only for that trigger
	graph.RemoveParameter(0);
	CHECK(graph.states[0].speedParameter == Graph::kNone);
	CHECK(Graph::Parse(graph.ToToml()).has_value());
	graph.RemoveState(1);
	graph.RemoveState(0);
	CHECK(graph.entry == 0);
	CHECK(graph == [&] { Graph left; left.parameters = graph.parameters; return left; }());
}

TEST_CASE("An animation graph loads from its file, and a broken file leaves the animation alone")
{
	const auto dir = std::filesystem::temp_directory_path() / "aether-animgraph-tests";
	std::filesystem::create_directories(dir);
	std::ofstream(dir / "good.animgraph.toml") << Locomotion().ToToml();
	std::ofstream(dir / "bad.animgraph.toml") << "[graph]\nversion = 9\n";
	if (!io::FileSystem::IsInitialized())
	{
		io::FileSystem::Initialize();
	}
	io::FileSystem::Mount("animgraph_fixture", dir);
	Scene scene;
	scene.State() = {.graphPath = "animgraph_fixture://good.animgraph.toml"};
	scene.Step();
	REQUIRE(scene.State().graph != nullptr);
	CHECK(scene.Name() == "Standing");
	scene.State().graphPath = "animgraph_fixture://bad.animgraph.toml";
	scene.Skin().clipIndex = kWalk;
	scene.Step();
	CHECK(scene.State().graph == nullptr);
	CHECK(scene.Skin().clipIndex == kWalk);
	std::filesystem::remove_all(dir);
}
