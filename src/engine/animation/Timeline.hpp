#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "utils/Expected.hpp"

namespace aether
{
	struct TimelineComponent;
	class World;

	// Keyframes for fields of an entity and its children, saved as .timeline.toml. Transforms are
	// relative to the parent, so that what plays moves along with whatever it is attached to.
	struct Timeline
	{
		// How a key moves on to the next one: the two handles of a curve from (0, 0) to (1, 1), as
		// in CSS's cubic-bezier. Time is x, so handles stay within 0 to 1 there.
		static constexpr glm::vec4 kLinear{0.0f, 0.0f, 1.0f, 1.0f};
		static constexpr glm::vec4 kSmooth{0.42f, 0.0f, 0.58f, 1.0f};
		static constexpr glm::vec4 kEaseIn{0.42f, 0.0f, 1.0f, 1.0f};
		static constexpr glm::vec4 kEaseOut{0.0f, 0.0f, 0.58f, 1.0f};
		static constexpr glm::vec4 kOvershoot{0.34f, 1.56f, 0.64f, 1.0f};
		static constexpr float kSameTime = 0.0005f; // keys of a track are further apart
		static constexpr std::string_view kBone = "Bone"; // stands in for a track's component

		struct Key
		{
			float time = 0.0f;
			glm::vec4 value{0.0f};
			glm::vec4 curve = kSmooth;
			bool hold = false; // jumps at the next key instead

			[[nodiscard]] bool operator==(const Key&) const = default;
		};

		struct Track
		{
			std::string child; // names joined by '/', empty for the entity itself
			std::string component;
			std::string field;
			std::int32_t channels = 1; // how much of each value is used
			std::vector<Key> keys;     // by time, never empty

			// Then `field` is a bone of the character, and the values are degrees that turn it from
			// wherever its animation has it.
			[[nodiscard]] bool IsBone() const { return component == kBone; }
			// With `steps`, every key holds until the next: a switch has no halfway.
			[[nodiscard]] glm::vec4 Sample(float time, bool steps = false) const;
			[[nodiscard]] std::int32_t FindKey(float time) const; // -1 if there is none
			// Changes the key at that time or adds one that moves on like the one before it.
			std::int32_t SetKey(float time, glm::vec4 value);
			[[nodiscard]] bool operator==(const Track&) const = default;
		};

		struct Event
		{
			float time = 0.0f;
			std::string name;

			[[nodiscard]] bool operator==(const Event&) const = default;
		};

		// A piece of an imported animation, played over whatever the character does otherwise.
		struct Clip
		{
			std::string name;
			float time = 0.0f; // where it starts on the timeline
			float seconds = 1.0f; // longer than the animation repeats it
			float from = 0.0f; // where it starts in the animation
			float speed = 1.0f;
			// Only next to a gap. Clips that overlap blend over the overlap, and touching ones cut.
			float fadeIn = 0.2f;
			float fadeOut = 0.2f;

			[[nodiscard]] float End() const { return time + seconds; }
			[[nodiscard]] bool operator==(const Clip&) const = default;
		};

		struct ClipTrack
		{
			struct Pose
			{
				std::size_t clip = 0;
				float time = 0.0f; // in the animation, not wrapped to its length
				float weight = 1.0f; // over the ones before it
			};

			std::string child;
			std::vector<Clip> clips; // by time, never empty

			[[nodiscard]] std::vector<Pose> Sample(float time) const;
			// How long a clip takes to come in and to leave, with its neighbours counted in.
			[[nodiscard]] std::pair<float, float> Fades(std::size_t index) const;
			[[nodiscard]] std::int32_t FindClip(float time) const; // the one starting there, or -1
			// Returns where it starts: a little later if that moment is taken.
			float Add(Clip clip);
			[[nodiscard]] bool operator==(const ClipTrack&) const = default;
		};

		float seconds = 1.0f;
		std::vector<Track> tracks;
		std::vector<ClipTrack> clipTracks; // one per child
		std::vector<Event> events; // by time

		[[nodiscard]] bool operator==(const Timeline&) const = default;

		[[nodiscard]] std::int32_t FindTrack(std::string_view child, std::string_view component, std::string_view field) const;
		[[nodiscard]] std::string ToToml() const;
		[[nodiscard]] static Expected<Timeline> Parse(std::string_view text);
	};

	// How far along the curve is at `x`, both from 0 to 1 (the result may overshoot).
	[[nodiscard]] float EvaluateCurve(const glm::vec4& curve, float x);

	// Loads the component's file on first use. Null when it has none or a broken one, which is
	// logged once.
	[[nodiscard]] const Timeline* ResolveTimeline(TimelineComponent& component);

	// Hands an edited timeline to every component that uses the file.
	void PublishTimeline(World& world, std::string_view path, Timeline timeline);

	// Goes on from where it is, or from the start when it had reached its end.
	void PlayTimeline(TimelineComponent& component);
	void StopTimeline(TimelineComponent& component);
	void SeekTimeline(TimelineComponent& component, float time);

	// Moves the clock on and adds the events it passes. True when the pose has to be written.
	[[nodiscard]] bool AdvanceTimeline(TimelineComponent& component, float dt, std::vector<Timeline::Event>& passed);
} // namespace aether
