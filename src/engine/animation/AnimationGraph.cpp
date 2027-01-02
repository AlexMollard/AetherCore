#include "animation/AnimationGraph.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <format>
#include <sstream>
#include <unordered_map>
#include <utility>

#include "animation/AnimationSystem.hpp"
#include "animation/ClipCatalog.hpp"
#include "io/FileSystem.hpp"
#include "scene/Components.hpp"
#include "scene/World.hpp"
#include "utils/Logger.hpp"
#include "utils/TomlParse.hpp"

namespace aether
{
	namespace
	{
		constexpr std::array<std::string_view, 3> kTypeNames{"number", "flag", "trigger"};
		constexpr std::array<std::string_view, 4> kTestNames{">", "<", "on", "off"};
		constexpr std::int64_t kVersion = 1;
		constexpr std::uint32_t kNoClip = UINT32_MAX;

		[[nodiscard]] std::int32_t IndexOfName(const auto& items, std::string_view name)
		{
			const auto found = std::ranges::find(items, name, [](const auto& item) -> std::string_view { return item.name; });
			return found != items.end() ? static_cast<std::int32_t>(found - items.begin()) : AnimationGraph::kNone;
		}

		[[nodiscard]] std::int32_t IndexOf(const auto& names, std::string_view name)
		{
			const auto found = std::ranges::find(names, name);
			return found != names.end() ? static_cast<std::int32_t>(found - names.begin()) : AnimationGraph::kNone;
		}

		[[nodiscard]] std::string_view Text(const toml::table& table, std::string_view key)
		{
			return table[key].value_or(std::string_view{});
		}

		// A missing or unusable number becomes the fallback.
		[[nodiscard]] float Number(const toml::table& table, std::string_view key, float fallback)
		{
			const auto value = static_cast<float>(table[key].value_or(static_cast<double>(fallback)));
			return std::isfinite(value) ? value : fallback;
		}

		// Written as 0.2, not as 0.20000000298.
		[[nodiscard]] double Short(float value)
		{
			return std::strtod(std::format("{}", value).c_str(), nullptr);
		}

		[[nodiscard]] std::vector<const toml::table*> Tables(const toml::table& table, std::string_view key)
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

		// Shared by every component using a file, and gone with the last of them.
		std::unordered_map<std::string, std::weak_ptr<const AnimationGraph>>& Cache()
		{
			static std::unordered_map<std::string, std::weak_ptr<const AnimationGraph>> cache;
			return cache;
		}

		Expected<std::shared_ptr<const AnimationGraph>> Load(const std::string& path)
		{
			if (auto cached = Cache()[path].lock())
			{
				return cached;
			}
			AE_TRY(text, io::FileSystem::ReadFileText(path));
			AE_TRY(graph, AnimationGraph::Parse(*text));
			auto loaded = std::make_shared<const AnimationGraph>(std::move(*graph));
			Cache()[path] = loaded;
			return loaded;
		}

		void Adopt(AnimationGraphComponent& component, std::shared_ptr<const AnimationGraph> graph)
		{
			std::vector<float> parameters;
			for (const AnimationGraph::Parameter& parameter: graph->parameters)
			{
				const std::int32_t old = component.graph ? component.graph->FindParameter(parameter.name) : AnimationGraph::kNone;
				parameters.push_back(old >= 0 ? component.parameters[static_cast<std::size_t>(old)] : parameter.value);
			}
			if (component.state >= 0)
			{
				component.state = graph->FindState(component.graph->states[static_cast<std::size_t>(component.state)].name);
			}
			component.parameters = std::move(parameters);
			component.graph = std::move(graph);
			component.clipsChecked = false;
		}

		[[nodiscard]] std::uint32_t FindClip(const ClipSource& source, std::string_view name)
		{
			for (std::uint32_t clip = 0; clip < source.ClipCount(); ++clip)
			{
				if (source.ClipName(clip) == name)
				{
					return clip;
				}
			}
			return kNoClip;
		}
	} // namespace

	std::int32_t AnimationGraph::FindState(std::string_view name) const
	{
		return IndexOfName(states, name);
	}

	std::int32_t AnimationGraph::FindParameter(std::string_view name) const
	{
		return IndexOfName(parameters, name);
	}

	void AnimationGraph::RemoveState(std::int32_t index)
	{
		states.erase(states.begin() + index);
		std::erase_if(transitions, [index](const Transition& transition) { return transition.from == index || transition.to == index; });
		const auto shift = [index](std::int32_t& value) { value -= value > index ? 1 : 0; };
		for (Transition& transition: transitions)
		{
			shift(transition.from);
			shift(transition.to);
		}
		if (entry == index)
		{
			entry = 0;
		}
		shift(entry);
	}

	void AnimationGraph::RemoveParameter(std::int32_t index)
	{
		parameters.erase(parameters.begin() + index);
		const auto shift = [index](std::int32_t& value) { value -= value > index ? 1 : 0; };
		for (State& state: states)
		{
			if (state.speedParameter == index)
			{
				state.speedParameter = kNone;
			}
			shift(state.speedParameter);
		}
		std::erase_if(transitions,
		        [&](Transition& transition)
		        {
			        const bool lost = std::erase_if(transition.conditions, [index](const Condition& condition) { return condition.parameter == index; }) != 0;
			        for (Condition& condition: transition.conditions)
			        {
				        shift(condition.parameter);
			        }
			        // With nothing left to wait for it would start every time.
			        return lost && transition.conditions.empty() && transition.exitTime < 0.0f;
		        });
	}

	void AnimationGraph::SetParameterType(std::int32_t index, ParameterType type)
	{
		parameters[static_cast<std::size_t>(index)].type = type;
		for (Transition& transition: transitions)
		{
			for (Condition& condition: transition.conditions)
			{
				const bool compares = condition.test == Test::Greater || condition.test == Test::Less;
				if (condition.parameter == index && compares != (type == ParameterType::Number))
				{
					condition = {.parameter = index, .test = type == ParameterType::Number ? Test::Greater : Test::On};
				}
			}
		}
	}

	std::string AnimationGraph::ToToml() const
	{
		toml::array parameterList, stateList, transitionList;
		for (const Parameter& parameter: parameters)
		{
			parameterList.push_back(toml::table{{"name", parameter.name}, {"type", kTypeNames[static_cast<std::size_t>(parameter.type)]}, {"value", Short(parameter.value)}});
		}
		for (const State& state: states)
		{
			toml::table table{{"name", state.name}, {"clip", state.clip}, {"speed", Short(state.speed)}, {"loop", state.looping}, {"x", Short(state.position.x)}, {"y", Short(state.position.y)}};
			if (state.speedParameter >= 0)
			{
				table.insert("speed_parameter", parameters[static_cast<std::size_t>(state.speedParameter)].name);
			}
			stateList.push_back(std::move(table));
		}
		for (const Transition& transition: transitions)
		{
			toml::table table{{"to", states[static_cast<std::size_t>(transition.to)].name}, {"fade", Short(transition.fadeSeconds)}};
			if (transition.from >= 0)
			{
				table.insert("from", states[static_cast<std::size_t>(transition.from)].name);
			}
			if (transition.exitTime >= 0.0f)
			{
				table.insert("exit_time", Short(transition.exitTime));
			}
			toml::array conditions;
			for (const Condition& condition: transition.conditions)
			{
				toml::table row{{"parameter", parameters[static_cast<std::size_t>(condition.parameter)].name}, {"test", kTestNames[static_cast<std::size_t>(condition.test)]}};
				if (condition.test == Test::Greater || condition.test == Test::Less)
				{
					row.insert("value", Short(condition.value));
				}
				row.is_inline(true);
				conditions.push_back(std::move(row));
			}
			table.insert("conditions", std::move(conditions));
			transitionList.push_back(std::move(table));
		}
		toml::table graph{{"version", kVersion}, {"any_x", Short(anyPosition.x)}, {"any_y", Short(anyPosition.y)}};
		if (!states.empty())
		{
			graph.insert("entry", states[static_cast<std::size_t>(entry)].name);
		}
		toml::table root{{"graph", std::move(graph)}};
		const auto insert = [&root](std::string_view key, toml::array& list)
		{
			if (!list.empty())
			{
				root.insert(key, std::move(list));
			}
		};
		insert("parameter", parameterList);
		insert("state", stateList);
		insert("transition", transitionList);
		std::ostringstream out;
		out << root << '\n';
		return out.str();
	}

	Expected<AnimationGraph> AnimationGraph::Parse(std::string_view text)
	{
		AE_TRY(root, ParseTomlDocument(text));
		const auto* header = (*root)["graph"].as_table();
		if (header == nullptr || (*header)["version"].value_or(std::int64_t{0}) != kVersion)
		{
			AE_UNEXPECTED(AetherError::Asset("Not an animation graph, or one from a newer version"));
		}
		AnimationGraph graph;
		graph.anyPosition = {Number(*header, "any_x", 0.0f), Number(*header, "any_y", 0.0f)};
		for (const auto* table: Tables(*root, "parameter"))
		{
			const std::string_view name = Text(*table, "name");
			const std::int32_t type = IndexOf(kTypeNames, Text(*table, "type"));
			if (name.empty() || type < 0 || graph.FindParameter(name) >= 0)
			{
				AE_UNEXPECTED(AetherError::Asset(std::format("Parameter '{}' has no name, a name already used or an unknown type", name)));
			}
			graph.parameters.push_back({.name = std::string(name), .type = static_cast<ParameterType>(type), .value = Number(*table, "value", 0.0f)});
		}
		for (const auto* table: Tables(*root, "state"))
		{
			State state{.name = std::string(Text(*table, "name")),
			        .clip = std::string(Text(*table, "clip")),
			        .speed = Number(*table, "speed", 1.0f),
			        .looping = (*table)["loop"].value_or(true),
			        .position = {Number(*table, "x", 0.0f), Number(*table, "y", 0.0f)}};
			if (state.name.empty() || graph.FindState(state.name) >= 0)
			{
				AE_UNEXPECTED(AetherError::Asset(std::format("State '{}' has no name or a name already used", state.name)));
			}
			if (const std::string_view parameter = Text(*table, "speed_parameter"); !parameter.empty())
			{
				state.speedParameter = graph.FindParameter(parameter);
				if (state.speedParameter < 0)
				{
					AE_UNEXPECTED(AetherError::Asset(std::format("State '{}' uses the unknown parameter '{}'", state.name, parameter)));
				}
			}
			graph.states.push_back(std::move(state));
		}
		for (const auto* table: Tables(*root, "transition"))
		{
			const std::string_view from = Text(*table, "from");
			const std::string_view to = Text(*table, "to");
			Transition transition{.from = from.empty() ? kAnyState : graph.FindState(from), .to = graph.FindState(to), .fadeSeconds = std::max(0.0f, Number(*table, "fade", 0.0f)), .exitTime = Number(*table, "exit_time", -1.0f)};
			if (transition.to < 0 || (!from.empty() && transition.from < 0))
			{
				AE_UNEXPECTED(AetherError::Asset(std::format("A transition from '{}' to '{}' names an unknown state", from, to)));
			}
			for (const auto* row: Tables(*table, "conditions"))
			{
				const std::int32_t parameter = graph.FindParameter(Text(*row, "parameter"));
				const std::int32_t test = IndexOf(kTestNames, Text(*row, "test"));
				if (parameter < 0 || test < 0 || (graph.parameters[static_cast<std::size_t>(parameter)].type == ParameterType::Number) != (test <= static_cast<std::int32_t>(Test::Less)))
				{
					AE_UNEXPECTED(AetherError::Asset(std::format("The transition from '{}' to '{}' has a condition that does not fit its parameter", from, to)));
				}
				transition.conditions.push_back({.parameter = parameter, .test = static_cast<Test>(test), .value = Number(*row, "value", 0.0f)});
			}
			graph.transitions.push_back(std::move(transition));
		}
		if (!graph.states.empty())
		{
			graph.entry = graph.FindState(Text(*header, "entry"));
			if (graph.entry < 0)
			{
				AE_UNEXPECTED(AetherError::Asset("The graph does not say which state it starts in"));
			}
		}
		return graph;
	}

	const AnimationGraph* ResolveAnimationGraph(AnimationGraphComponent& component)
	{
		if (component.loadedPath != component.graphPath)
		{
			component.loadedPath = component.graphPath;
			component.graph.reset();
			component.parameters.clear();
			component.state = AnimationGraph::kNone;
			if (!component.graphPath.empty())
			{
				if (auto loaded = Load(io::FileSystem::ResolveAssetPath(component.graphPath)))
				{
					Adopt(component, std::move(*loaded));
				}
				else
				{
					AE_ERROR(LogCategory::Asset, "Animation graph '{}' could not be loaded: {}", component.graphPath, loaded.error().ToString());
				}
			}
		}
		return component.graph.get();
	}

	void PublishAnimationGraph(World& world, std::string_view path, AnimationGraph graph)
	{
		const std::string resolved = io::FileSystem::ResolveAssetPath(path);
		const auto shared = std::make_shared<const AnimationGraph>(std::move(graph));
		Cache()[resolved] = shared;
		for (const auto entity: world.View<AnimationGraphComponent>())
		{
			auto& component = world.Get<AnimationGraphComponent>(World::FromEntt(entity));
			if (io::FileSystem::ResolveAssetPath(component.graphPath) == resolved)
			{
				component.loadedPath = component.graphPath;
				Adopt(component, shared);
			}
		}
	}

	void UpdateAnimationGraph(AnimationGraphComponent& component, std::span<SkinnedMeshComponent* const> animators, const ClipSource& source, float dt)
	{
		const AnimationGraph* graph = ResolveAnimationGraph(component);
		if (graph == nullptr || graph->states.empty() || animators.empty() || !source.HasClips())
		{
			return;
		}
		if (!std::exchange(component.clipsChecked, true))
		{
			for (const AnimationGraph::State& state: graph->states)
			{
				if (FindClip(source, state.clip) == kNoClip)
				{
					AE_WARN(LogCategory::Animation, "Animation graph '{}': the model has no clip '{}' for state '{}'", component.graphPath, state.clip, state.name);
				}
			}
			if (component.state >= 0)
			{
				component.clip = FindClip(source, graph->states[static_cast<std::size_t>(component.state)].clip);
			}
		}

		const auto value = [&](std::int32_t parameter) -> float& { return component.parameters[static_cast<std::size_t>(parameter)]; };
		const auto isTrigger = [&](const AnimationGraph::Condition& condition) { return graph->parameters[static_cast<std::size_t>(condition.parameter)].type == AnimationGraph::ParameterType::Trigger; };
		const auto enter = [&](std::int32_t state, float fadeSeconds)
		{
			component.state = state;
			component.stateTime = 0.0f;
			component.clip = FindClip(source, graph->states[static_cast<std::size_t>(state)].clip);
			if (component.clip != kNoClip)
			{
				for (SkinnedMeshComponent* smc: animators)
				{
					CrossFadeTo(*smc, component.clip, fadeSeconds);
				}
			}
		};

		bool entered = false;
		if (component.state < 0)
		{
			enter(graph->entry, 0.0f);
			entered = true;
		}
		else
		{
			const float length = component.clip != kNoClip ? source.Duration(component.clip) : 0.0f;
			const auto canStart = [&](const AnimationGraph::Transition& transition)
			{
				// From any state into the one it is in: only a trigger starts that again.
				if (transition.from == AnimationGraph::kAnyState && transition.to == component.state && std::ranges::none_of(transition.conditions, isTrigger))
				{
					return false;
				}
				return component.stateTime >= transition.exitTime * length
				       && std::ranges::all_of(transition.conditions,
				               [&](const AnimationGraph::Condition& condition)
				               {
					               const float current = value(condition.parameter);
					               switch (condition.test)
					               {
						               case AnimationGraph::Test::Greater:
							               return current > condition.value;
						               case AnimationGraph::Test::Less:
							               return current < condition.value;
						               case AnimationGraph::Test::On:
							               return current != 0.0f;
						               case AnimationGraph::Test::Off:
							               return current == 0.0f;
					               }
					               return false;
				               });
			};
			for (const std::int32_t from: {AnimationGraph::kAnyState, component.state})
			{
				const auto next = std::ranges::find_if(graph->transitions, [&](const AnimationGraph::Transition& transition) { return transition.from == from && canStart(transition); });
				if (next == graph->transitions.end())
				{
					continue;
				}
				for (const AnimationGraph::Condition& condition: next->conditions)
				{
					if (isTrigger(condition))
					{
						value(condition.parameter) = 0.0f;
					}
				}
				enter(next->to, next->fadeSeconds);
				entered = true;
				break;
			}
		}

		const AnimationGraph::State& state = graph->states[static_cast<std::size_t>(component.state)];
		const float speed = state.speed * (state.speedParameter >= 0 ? value(state.speedParameter) : 1.0f);
		for (SkinnedMeshComponent* smc: animators)
		{
			if (component.clip != kNoClip && (entered || smc->clipIndex != component.clip))
			{
				// A part that loads late, or whose clip something else changed, falls back in step.
				smc->clipIndex = component.clip;
				smc->animTime = speed < 0.0f ? source.Duration(component.clip) - component.stateTime : component.stateTime;
			}
			smc->playbackSpeed = speed;
			smc->looping = state.looping;
		}
		component.stateTime += dt * std::abs(speed);
	}
} // namespace aether
