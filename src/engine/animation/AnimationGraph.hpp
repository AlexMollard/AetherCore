#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "utils/Expected.hpp"

namespace aether
{
	class ClipSource;
	class World;
	struct AnimationGraphComponent;
	struct SkinnedMeshComponent;

	// A character's states, each playing one clip, and when to fade from one to the next. Saved as
	// .animgraph.toml, where states and parameters go by name; in memory they go by index.
	struct AnimationGraph
	{
		static constexpr std::int32_t kAnyState = -1;
		static constexpr std::int32_t kNone = -1;

		enum class ParameterType : std::uint8_t
		{
			Number,
			Flag,
			Trigger, // a flag that the transition it starts turns off again
		};

		struct Parameter
		{
			std::string name;
			ParameterType type = ParameterType::Number;
			float value = 0.0f; // at the start; a flag is on when it is not 0

			[[nodiscard]] bool operator==(const Parameter&) const = default;
		};

		struct State
		{
			std::string name;
			std::string clip;
			float speed = 1.0f;
			std::int32_t speedParameter = kNone; // multiplies speed
			bool looping = true;
			glm::vec2 position{0.0f}; // on the editor's canvas

			[[nodiscard]] bool operator==(const State&) const = default;
		};

		enum class Test : std::uint8_t
		{
			Greater,
			Less,
			On,
			Off,
		};

		struct Condition
		{
			std::int32_t parameter = 0;
			Test test = Test::On;
			float value = 0.0f; // Greater and Less only

			[[nodiscard]] bool operator==(const Condition&) const = default;
		};

		struct Transition
		{
			std::int32_t from = kAnyState;
			std::int32_t to = 0;
			float fadeSeconds = 0.2f;
			// How many lengths of the clip must have played; 1 is its end. Below 0, no wait.
			float exitTime = -1.0f;
			std::vector<Condition> conditions; // all must hold

			[[nodiscard]] bool operator==(const Transition&) const = default;
		};

		std::vector<Parameter> parameters;
		std::vector<State> states;
		std::vector<Transition> transitions; // the first that can start wins, those from any state before the rest
		std::int32_t entry = 0;
		glm::vec2 anyPosition{0.0f};

		[[nodiscard]] bool operator==(const AnimationGraph&) const = default;

		[[nodiscard]] std::int32_t FindState(std::string_view name) const;
		[[nodiscard]] std::int32_t FindParameter(std::string_view name) const;
		// Both take whatever pointed at it along, such as a transition that waited only for it.
		void RemoveState(std::int32_t index);
		void RemoveParameter(std::int32_t index);
		// Switches the type and keeps the conditions on it meaningful.
		void SetParameterType(std::int32_t index, ParameterType type);

		[[nodiscard]] std::string ToToml() const;
		[[nodiscard]] static Expected<AnimationGraph> Parse(std::string_view text);
	};

	// The component's graph, loading it on first use. Null when it has no file or a broken one,
	// which is logged once.
	[[nodiscard]] const AnimationGraph* ResolveAnimationGraph(AnimationGraphComponent& component);

	// Hands an edited graph to every component that uses the file. They keep their state and
	// parameters where the names still exist.
	void PublishAnimationGraph(World& world, std::string_view path, AnimationGraph graph);

	// Starts at most one transition and sets the clip and speed of `animators`, which play in step;
	// `source` is the first one's. Call it before their clocks advance by dt.
	void UpdateAnimationGraph(AnimationGraphComponent& component, std::span<SkinnedMeshComponent* const> animators, const ClipSource& source, float dt);
} // namespace aether
