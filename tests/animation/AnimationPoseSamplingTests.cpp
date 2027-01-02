#include <cmath>
#include <limits>

#include <doctest/doctest.h>
#include <glm/gtc/quaternion.hpp>

#include "animation/AnimationDatabase.hpp"
#include "assets/GltfAsset.hpp"
#include "assets/ModelPose.hpp"
#include "assets/AnimationStatePose.hpp"
#include "scene/Components.hpp"

TEST_CASE("packed animation CPU pose preserves hierarchy and outgoing partial clip")
{
	using aether::AnimationDatabase;
	const std::vector<std::int32_t> parents{2, 0, -1};
	const std::vector<glm::vec4> translations{{0, 1, 0, 0}, {0, 1, 0, 0}, {3, 0, 0, 0}};
	const std::vector<glm::vec4> rotations(3, {0, 0, 0, 1});
	const std::vector<glm::vec4> scales(3, {1, 1, 1, 0});
	const std::vector<float> times{99, 0, 1, 0, 1};
	const std::vector<glm::vec4> values{{99, 0, 0, 0}, {0, 1, 0, 0}, {0, 3, 0, 0}, {0, 5, 0, 0}, {0, 7, 0, 0}};
	const std::vector<AnimationDatabase::GpuChannel> channels{
		{.nodeIndex = 0, .animPath = 0, .interpolation = 0, .timesOffset = 4, .timesCount = 2, .valuesOffset = 16, .valuesCount = 2},
		{.nodeIndex = 0, .animPath = 0, .interpolation = 0, .timesOffset = 12, .timesCount = 2, .valuesOffset = 48, .valuesCount = 2}};
	const std::vector<AnimationDatabase::GpuClip> clips{{.channelOffset = 0, .channelCount = 1, .duration = 1}, {.channelOffset = 1, .channelCount = 1, .duration = 1}};
	const aether::AnimationPoseSource source{clips, channels, times, values, translations, rotations, scales, parents};
	aether::SkinnedMeshComponent state;
	state.animTime = .5f;
	state.blends = {{.clipIndex = 1, .time = .5f, .weight = .25f}};
	const auto pose = aether::SampleAnimationNodeWorld(source, state);
	REQUIRE(pose.has_value());
	CHECK((*pose)[0][3].x == doctest::Approx(3));
	CHECK((*pose)[0][3].y == doctest::Approx(3));
	CHECK((*pose)[1][3].y == doctest::Approx(4));
	CHECK((*pose)[1][0].x == doctest::Approx(1));
	state.blends[0].weight = 1;
	const auto layered = aether::SampleAnimationNodeWorld(source, state);
	REQUIRE(layered.has_value());
	CHECK((*layered)[1][3].y == doctest::Approx(7));
	state.jointOffsets.push_back({.node = 0, .rotation = glm::angleAxis(1.5707963268f, glm::vec3{0, 0, 1})});
	const auto rotated = aether::SampleAnimationNodeWorld(source, state);
	REQUIRE(rotated.has_value());
	CHECK((*rotated)[1][3].x == doctest::Approx(2));
	CHECK((*rotated)[1][3].y == doctest::Approx(6));
}

TEST_CASE("a fading clip returns joints it does not animate to bind, a layer leaves them alone")
{
	using aether::AnimationDatabase;
	using namespace aether::assets;
	// Clip 0 moves node 0, clip 1 turns and scales node 1.
	GltfAsset asset;
	asset.nodes.resize(2);
	asset.nodes[0].translation = {1, 0, 0};
	asset.nodes[1].parentIndex = 0;
	asset.animations = {
		{.channels = {{.nodeIndex = 0, .path = GltfAnimationPath::Translation, .times = {0}, .values = {{9, 0, 0, 0}}}}},
		{.channels = {{.nodeIndex = 1, .path = GltfAnimationPath::Rotation, .times = {0}, .values = {{0, 0, 1, 0}}},
		        {.nodeIndex = 1, .path = GltfAnimationPath::Scale, .times = {0}, .values = {{3, 3, 3, 0}}}}}};
	const std::vector<AnimationDatabase::GpuClip> clips{{.channelOffset = 0, .channelCount = 1, .duration = 1}, {.channelOffset = 1, .channelCount = 2, .duration = 1}};
	const std::vector<AnimationDatabase::GpuChannel> channels{
		{.nodeIndex = 0, .animPath = 0, .timesCount = 1, .valuesCount = 1},
		{.nodeIndex = 1, .animPath = 1, .timesCount = 1, .valuesOffset = 16, .valuesCount = 1},
		{.nodeIndex = 1, .animPath = 2, .timesCount = 1, .valuesOffset = 32, .valuesCount = 1}};
	const std::vector<float> times{0};
	const std::vector<glm::vec4> values{{9, 0, 0, 0}, {0, 0, 1, 0}, {3, 3, 3, 0}};
	const std::vector<glm::vec4> translations{{1, 0, 0, 0}, {0, 0, 0, 0}}, rotations(2, {0, 0, 0, 1}), scales(2, {1, 1, 1, 0});
	const std::vector<std::int32_t> parents{-1, 0};
	const aether::AnimationPoseSource source{clips, channels, times, values, translations, rotations, scales, parents};
	for (const std::int32_t layer: {aether::AnimationBlend::kBaseFade, 0})
	{
		for (const float weight: {.25f, 1.0f})
		{
			CAPTURE(layer);
			CAPTURE(weight);
			aether::SkinnedMeshComponent state;
			state.blends = {{.clipIndex = 1, .weight = weight, .layer = layer}};
			const auto native = aether::SampleAnimationNodeWorld(source, state);
			const auto portable = EvaluateAnimationStatePose(asset, state);
			REQUIRE(native.has_value());
			REQUIRE(portable.has_value());
			CHECK((*native)[0][3].x == doctest::Approx(layer == 0 ? 9.0f : glm::mix(9.0f, 1.0f, weight)));
			for (std::size_t node = 0; node < 2; ++node)
			{
				for (int column = 0; column < 4; ++column)
				{
					for (int row = 0; row < 4; ++row)
					{
						CHECK((*native)[node][column][row] == doctest::Approx(portable->nodeWorld[node][column][row]).epsilon(.00001f));
					}
				}
			}
		}
	}
}

TEST_CASE("packed animation CPU pose rejects malformed spans and cyclic hierarchy")
{
	std::vector<std::int32_t> parents{-1, 0};
	std::vector<glm::vec4> translations(2, glm::vec4{0});
	std::vector<glm::vec4> rotations(2, {0, 0, 0, 1});
	std::vector<glm::vec4> scales(2, {1, 1, 1, 0});
	aether::AnimationPoseSource source{{}, {}, {}, {}, translations, rotations, scales, parents};
	aether::SkinnedMeshComponent state;
	CHECK(aether::SampleAnimationNodeWorld(source, state).has_value());
	SUBCASE("cycle") { parents[0] = 1; }
	SUBCASE("negative parent") { parents[0] = -2; }
	SUBCASE("missing bind scale") { source.bindScales = {}; }
	SUBCASE("nonfinite time") { state.animTime = std::numeric_limits<float>::quiet_NaN(); }
	CHECK_FALSE(aether::SampleAnimationNodeWorld(source, state).has_value());
}

TEST_CASE("packed animation CPU pose matches portable evaluation across every channel interpolation")
{
	using namespace aether::assets;
	using aether::AnimationDatabase;
	for (const auto interpolation: {GltfInterpolation::Linear, GltfInterpolation::Step, GltfInterpolation::CubicSpline})
	{
		for (const auto path: {GltfAnimationPath::Translation, GltfAnimationPath::Rotation, GltfAnimationPath::Scale})
		{
			GltfAsset asset;
			asset.nodes.resize(2);
			asset.nodes[1].parentIndex = 0;
			asset.nodes[1].translation = {0, 1, 0};
			GltfAnimationChannel channel;
			channel.path = path;
			channel.interpolation = interpolation;
			channel.times = {0, .5f, 1};
			const auto keyValues = path == GltfAnimationPath::Rotation
			        ? std::vector<glm::vec4>{{0, 0, 0, 1}, {0, 0, -.70710678f, -.70710678f}, {0, 0, 1, 0}}
			        : std::vector<glm::vec4>{{1, 2, 3, 0}, {2, 3, 4, 0}, {3, 4, 5, 0}};
			for (const auto value: keyValues)
			{
				if (interpolation == GltfInterpolation::CubicSpline) { channel.values.push_back({.1f, .2f, .3f, 0}); }
				channel.values.push_back(value);
				if (interpolation == GltfInterpolation::CubicSpline) { channel.values.push_back({.3f, .2f, .1f, 0}); }
			}
			asset.animations.push_back({.channels = {channel}});
			const std::vector<std::int32_t> parents{-1, 0};
			const std::vector<glm::vec4> translations{{0, 0, 0, 0}, {0, 1, 0, 0}};
			const std::vector<glm::vec4> rotations(2, {0, 0, 0, 1});
			const std::vector<glm::vec4> scales(2, {1, 1, 1, 0});
			const std::vector<AnimationDatabase::GpuChannel> channels{{.nodeIndex = 0, .animPath = static_cast<std::uint8_t>(path), .interpolation = static_cast<std::uint8_t>(interpolation), .timesCount = 3, .valuesCount = static_cast<std::uint32_t>(channel.values.size())}};
			const std::vector<AnimationDatabase::GpuClip> clips{{.channelCount = 1, .duration = 1}};
			const aether::AnimationPoseSource source{clips, channels, channel.times, channel.values, translations, rotations, scales, parents};
			for (const auto time: {-.5f, 0.0f, .25f, .5f, .75f, 1.0f, 1.5f})
			{
				aether::SkinnedMeshComponent state;
				state.animTime = time;
				const auto native = aether::SampleAnimationNodeWorld(source, state);
				const auto portable = EvaluateModelPose(asset, 0u, time, false);
				REQUIRE(native.has_value());
				REQUIRE(portable.has_value());
				for (std::size_t node = 0; node < 2; ++node)
				{
					for (int column = 0; column < 4; ++column)
					{
						for (int row = 0; row < 4; ++row)
						{
							CHECK((*native)[node][column][row] == doctest::Approx(portable->nodeWorld[node][column][row]).epsilon(.00001f));
						}
					}
				}
			}
		}
	}
}

TEST_CASE("Web animator state pose matches native clocks at loop boundaries and explicit SetTime")
{
	using aether::AnimationDatabase;
	using namespace aether::assets;
	GltfAsset asset;
	asset.nodes.resize(1);
	asset.animations = {
		{.channels = {{.nodeIndex = 0, .path = GltfAnimationPath::Translation, .times = {0, 1}, .values = {{0, 0, 0, 0}, {10, 0, 0, 0}}}}},
		{.channels = {{.nodeIndex = 0, .path = GltfAnimationPath::Translation, .times = {0, 2}, .values = {{0, 4, 0, 0}, {0, 8, 0, 0}}}}}};
	const std::vector<AnimationDatabase::GpuClip> clips{{.channelOffset = 0, .channelCount = 1, .duration = 1}, {.channelOffset = 1, .channelCount = 1, .duration = 2}};
	const std::vector<AnimationDatabase::GpuChannel> channels{
		{.nodeIndex = 0, .animPath = 0, .timesCount = 2, .valuesCount = 2},
		{.nodeIndex = 0, .animPath = 0, .timesOffset = 8, .timesCount = 2, .valuesOffset = 32, .valuesCount = 2}};
	const std::vector<float> times{0, 1, 0, 2};
	const std::vector<glm::vec4> values{{0, 0, 0, 0}, {10, 0, 0, 0}, {0, 4, 0, 0}, {0, 8, 0, 0}};
	const std::vector<glm::vec4> translations{{0, 0, 0, 0}}, rotations{{0, 0, 0, 1}}, scales{{1, 1, 1, 0}};
	const std::vector<std::int32_t> parents{-1};
	const aether::AnimationPoseSource source{clips, channels, times, values, translations, rotations, scales, parents};
	for (const auto time: {-1.0f, 0.0f, .5f, 1.0f, 1.5f})
	{
		for (const auto fadeTime: {-1.0f, 0.0f, 1.0f, 2.0f, 3.0f})
		{
			for (const auto weight: {0.0f, .25f, 1.0f})
			{
				aether::SkinnedMeshComponent state;
				state.animTime = time;
				state.looping = true;
				// A second blend over the first, one that leaves this node out, one past the last clip.
				state.blends = {{.clipIndex = 1, .time = fadeTime, .weight = weight},
				        {.clipIndex = 0, .time = .25f, .weight = .5f, .layer = 0, .mask = std::make_shared<const aether::NodeMask>(1, 1u)},
				        {.clipIndex = 1, .time = .5f, .layer = 1, .mask =std::make_shared<const aether::NodeMask>(1, 2u)},
				        {.clipIndex = 9, .time = .5f}};
				state.rootOffset = {.node = 0, .translation = {0, 0, 3}};
				const auto native = aether::SampleAnimationNodeWorld(source, state);
				const auto portable = EvaluateAnimationStatePose(asset, state);
				REQUIRE(native.has_value());
				REQUIRE(portable.has_value());
				CHECK((*native)[0][3].z == doctest::Approx(3));
				const float below = glm::mix(glm::clamp(time, 0.0f, 1.0f) * 10, 0.0f, weight);
				CHECK((*native)[0][3].x == doctest::Approx(glm::mix(below, 2.5f, .5f)));
				for (int column = 0; column < 4; ++column)
				{
					for (int row = 0; row < 4; ++row)
					{
						CHECK((*native)[0][column][row] == doctest::Approx(portable->nodeWorld[0][column][row]).epsilon(.00001f));
					}
				}
			}
		}
	}
}
