// Character animation control methods: a model's clips, animation graph files, and driving a
// running graph.
#include "editor/ControlMethods.hpp"
#include "editor/ControlSchema.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "animation/AnimationGraph.hpp"
#include "animation/ClipCatalog.hpp"
#include "io/FileSystem.hpp"
#include "scene/Components.hpp"
#include "scene/SceneSubsystem.hpp"
#include "scene/World.hpp"
#include "scripting/Gameplay3D.hpp"
#include "utils/ServiceContainer.hpp"

namespace aether::editor
{
	using nlohmann::json;

	namespace
	{
		World* FindEntity(const json& params, MethodContext& ctx, Entity& entity)
		{
			auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			entity = Entity{params.value("id", std::uint32_t{0})};
			return scenes != nullptr && scenes->GetWorld().GetRegistry().valid(World::ToEntt(entity)) ? &scenes->GetWorld() : nullptr;
		}

		// The graph's state and parameter values on one character; empty until it has run.
		json LiveGraph(const AnimationGraphComponent& component)
		{
			if (component.graph == nullptr || component.state < 0)
			{
				return json::object();
			}
			json parameters = json::object();
			for (std::size_t index = 0; index < component.graph->parameters.size(); ++index)
			{
				parameters[component.graph->parameters[index].name] = component.parameters[index];
			}
			return json{{"state", component.graph->states[static_cast<std::size_t>(component.state)].name}, {"stateTime", component.stateTime}, {"parameters", std::move(parameters)}};
		}
	} // namespace

	void AppendAnimationMethods(std::vector<ControlMethod>& methods)
	{
		methods.push_back({"animation.info",
		        "get_animation",
		        "What a 3D character can play and is playing: its clips (name and seconds) and, when it has an Animation Graph component, the graph's path and text, plus its state and parameter values once it has run. Clip names feed set_animation_graph.",
		        false,
		        Obj({{"id", IntProp()}}, {"id"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        Entity entity;
			        World* world = FindEntity(p, ctx, entity);
			        if (world == nullptr)
			        {
				        return json{{"error", "entity not found"}};
			        }
			        json clips = json::array();
			        if (const auto animator = scripting::gameplay3d::FindAnimator(*world, entity.id); animator.smc != nullptr)
			        {
				        const ClipSource source(*animator.smc, animator.entity, nullptr);
				        for (std::uint32_t clip = 0; clip < source.ClipCount(); ++clip)
				        {
					        clips.push_back(json{{"name", source.ClipName(clip)}, {"seconds", source.Duration(clip)}});
				        }
			        }
			        json result{{"id", entity.id}, {"clips", std::move(clips)}};
			        if (const auto* component = world->TryGet<AnimationGraphComponent>(entity); component != nullptr && !component->graphPath.empty())
			        {
				        result["graph"] = json{{"path", component->graphPath}};
				        if (const auto text = io::FileSystem::ReadFileText(io::FileSystem::ResolveAssetPath(component->graphPath)))
				        {
					        result["graph"]["toml"] = *text;
				        }
				        result["graph"].update(LiveGraph(*component));
			        }
			        return result;
		        }});

		methods.push_back({"animation.graph_set",
		        "set_animation_graph",
		        "Write an animation graph file (.animgraph.toml), replacing it whole, and update every character and the Animation Graph window that use it, also in a running game. Nothing is written when it is not valid. The text: [graph] version = 1, entry = 'Idle'; [[parameter]] name, type ('number', 'flag' or 'trigger'), value; [[state]] name, clip, speed, loop, x, y (canvas position), speed_parameter; "
		        "[[transition]] from (omit for any state), to, fade (seconds), exit_time (1 waits for the clip's end, omit for no wait), conditions = [{ parameter = 'speed', test = '>', value = 0.1 }] with test '>' or '<' for numbers and 'on' or 'off' for the rest. States without x and y are laid out for you. Give a character the file with its Animation Graph component's 'graph' field.",
		        true,
		        Obj({{"path", json{{"type", "string"}, {"description", "such as project://animations/hero.animgraph.toml"}}}, {"toml", StrProp()}}, {"path", "toml"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        const std::string path = io::FileSystem::ResolveAssetPath(p.value("path", std::string{}));
			        if (!path.ends_with(".animgraph.toml"))
			        {
				        return json{{"error", "path must end in .animgraph.toml"}};
			        }
			        auto graph = AnimationGraph::Parse(p.value("toml", std::string{}));
			        if (!graph)
			        {
				        return json{{"error", graph.error().ToString()}};
			        }
			        if (graph->states.size() > 1 && std::ranges::all_of(graph->states, [](const AnimationGraph::State& state) { return state.position == glm::vec2(0.0f); }))
			        {
				        const auto columns = static_cast<std::size_t>(std::ceil(std::sqrt(static_cast<double>(graph->states.size()))));
				        for (std::size_t index = 0; index < graph->states.size(); ++index)
				        {
					        graph->states[index].position = glm::vec2(260.0f * static_cast<float>(index % columns + 1), 160.0f * static_cast<float>(index / columns));
				        }
			        }
			        if (const auto written = io::FileSystem::WriteFileText(path, graph->ToToml()); !written)
			        {
				        return json{{"error", written.error().ToString()}};
			        }
			        json result{{"path", path}, {"states", graph->states.size()}, {"transitions", graph->transitions.size()}, {"parameters", graph->parameters.size()}};
			        if (auto* scenes = ctx.services.TryGet<SceneSubsystem>())
			        {
				        PublishAnimationGraph(scenes->GetWorld(), path, std::move(*graph));
			        }
			        return result;
		        }});

		methods.push_back({"animation.set_parameter",
		        "set_animation_parameter",
		        "Set a parameter of a character's animation graph while the game runs, as a script would: a number, or 1 and 0 for a flag. 1 fires a trigger. Answers with the state and values as they are before the next frame; get_animation or a script shows what it led to. A script that sets the same parameter every frame wins.",
		        true,
		        Obj({{"id", IntProp()}, {"name", StrProp()}, {"value", NumProp()}}, {"id", "name", "value"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        Entity entity;
			        World* world = FindEntity(p, ctx, entity);
			        const auto* component = world != nullptr ? world->TryGet<AnimationGraphComponent>(entity) : nullptr;
			        if (component == nullptr)
			        {
				        return json{{"error", "no such entity with an Animation Graph component"}};
			        }
			        if (component->state < 0)
			        {
				        return json{{"error", "the graph is not running; play the game first"}};
			        }
			        const std::string name = p.value("name", std::string{});
			        if (scripting::gameplay3d::SetGraphParameter(*world, entity, name, p.value("value", 0.0f)) != AE_GAMEPLAY_OK)
			        {
				        return json{{"error", "the graph has no parameter '" + name + "'"}};
			        }
			        return LiveGraph(*component);
		        }});
	}
} // namespace aether::editor
