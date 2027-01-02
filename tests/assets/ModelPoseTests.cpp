#include <algorithm>
#include <array>
#include <array>
#include <cmath>
#include <limits>
#include <type_traits>

#include <doctest/doctest.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "assets/GltfAsset.hpp"
#include "assets/ExternalAnimation.hpp"
#include "assets/ModelPose.hpp"
#include "assets/ModelPoseCache.hpp"
#include "scene/Components.hpp"

using namespace aether::assets;

static_assert(!std::is_copy_constructible_v<FrameModelPoseCache>);
static_assert(!std::is_copy_assignable_v<FrameModelPoseCache>);
static_assert(!std::is_move_constructible_v<FrameModelPoseCache>);
static_assert(!std::is_move_assignable_v<FrameModelPoseCache>);

TEST_CASE("procedural global pose overrides move descendants and skin palettes")
{
	GltfAsset asset;
	asset.nodes.resize(3);
	asset.nodes[0].parentIndex = -1;
	asset.nodes[1].parentIndex = 0;
	asset.nodes[1].translation = {0, 1, 0};
	asset.nodes[2].parentIndex = 1;
	asset.nodes[2].translation = {0, 1, 0};
	asset.skins.resize(1);
	asset.skins[0].joints = {0, 1, 2};
	const aether::JointPoseOverride correction{1, glm::translate(glm::mat4(1), glm::vec3(2, 3, 0))};
	const auto pose = EvaluateModelPose(asset, {}, 0, true, {}, {}, std::span(&correction, 1));
	REQUIRE(pose.has_value());
	CHECK(pose->nodeWorld[0][3].x == doctest::Approx(0));
	CHECK(pose->nodeWorld[1][3].x == doctest::Approx(2));
	CHECK(pose->nodeWorld[2][3].y == doctest::Approx(4));
	CHECK(pose->skins[0][2][3].x == doctest::Approx(2));
	const aether::JointPoseOverride invalid{99, glm::mat4(1)};
	CHECK_FALSE(EvaluateModelPose(asset, {}, 0, true, {}, {}, std::span(&invalid, 1)).has_value());
	const std::array<aether::JointPoseOverride, 2> duplicate{correction, correction};
	CHECK_FALSE(EvaluateModelPose(asset, {}, 0, true, {}, {}, duplicate).has_value());
	auto nonfinite = correction;
	nonfinite.transform[3].y = std::numeric_limits<float>::quiet_NaN();
	CHECK_FALSE(EvaluateModelPose(asset, {}, 0, true, {}, {}, std::span(&nonfinite, 1)).has_value());
	auto projective = correction;
	projective.transform[0].w = 1.0f;
	CHECK_FALSE(EvaluateModelPose(asset, {}, 0, true, {}, {}, std::span(&projective, 1)).has_value());
	auto roundoff = correction;
	roundoff.transform[0].w = 1e-7f;
	roundoff.transform[3].w = std::nextafter(1.0f, 2.0f);
	const auto affine = EvaluateModelPose(asset, {}, 0, true, {}, {}, std::span(&roundoff, 1));
	REQUIRE(affine.has_value());
	CHECK(affine->nodeWorld[1][0].w == 0.0f);
	CHECK(affine->nodeWorld[1][3].w == 1.0f);
	const auto cleared = EvaluateModelPose(asset);
	REQUIRE(cleared.has_value());
	CHECK(cleared->nodeWorld[2][3].y == doctest::Approx(2));
}

namespace native_sampling
{
	using uint = std::uint32_t;
	using float4 = glm::vec4;
	using std::abs;
	using std::max;

	// Only fields read by the pure shader sampler are needed. The offsets remain
	// byte offsets into the packed arrays, exactly as AnimationDatabase writes them.
	struct GpuChannel
	{
		uint interpolation = 0;
		uint timesOffset = 0;
		uint timesCount = 0;
		uint valuesOffset = 0;
	};

	float4 lerp(float4 start, float4 end, float alpha)
	{
		return glm::mix(start, end, alpha);
	}

#include "../../src/shaders/animation_sample.slang"
} // namespace native_sampling

namespace
{
	GltfAsset AnimatedTranslation(GltfInterpolation interpolation = GltfInterpolation::Linear)
	{
		GltfAsset asset;
		asset.nodes.resize(1);
		GltfAnimationChannel channel;
		channel.interpolation = interpolation;
		channel.times = {0.0f, 1.0f, 2.0f};
		channel.values = {{0.0f, 0.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f, 0.0f}, {4.0f, 0.0f, 0.0f, 0.0f}};
		asset.animations.push_back({.channels = {channel}});
		return asset;
	}

	float PositionX(const GltfAsset& asset, float time, bool looping = false)
	{
		const auto pose = EvaluateModelPose(asset, 0u, time, looping);
		REQUIRE(pose.has_value());
		return pose->nodeWorld[0][3].x;
	}
} // namespace

TEST_CASE("external animation parser validates disk data and drives an overriding pose")
{
	std::vector<std::byte> bytes;
	const auto append = [&bytes](const auto& value) {
		const auto* first = reinterpret_cast<const std::byte*>(&value);
		bytes.insert(bytes.end(), first, first + sizeof(value));
	};
	AnimHeaderDisk header;
	header.channelCount = 1;
	header.nameLen = 4;
	header.flags = ANIM_FLAG_HAS_BONE_NAMES;
	append(header);
	for (char c : std::string_view("Walk")) append(c);
	ChannelHeaderDiskV5 channel;
	channel.channel.keyCount = 2;
	append(channel);
	const std::uint16_t nameLength = 4;
	append(nameLength);
	for (char c : std::string_view("Bone")) append(c);
	const float t0 = 0.0f, t1 = 1.0f;
	append(t0); append(t1);
	const float values[] = {0, 0, 0, 0, 4, 0, 0, 0};
	for (float value : values) append(value);
	for (std::size_t n = 0; n < bytes.size(); ++n)
	{
		auto truncated = bytes;
		truncated.resize(n);
		CHECK_FALSE(ParseExternalAnimation(truncated).has_value());
	}
	auto parsed = ParseExternalAnimation(bytes);
	REQUIRE(parsed.has_value());
	CHECK(parsed->name == "Walk");
	GltfAsset asset;
	asset.nodes.resize(2);
	asset.nodes[1].name = "mixamorig:Bone";
	const std::vector<std::uint32_t> joints{1};
	RemapExternalAnimation(*parsed, joints, [&](std::uint32_t node) -> std::string_view { return asset.nodes[node].name; });
	CHECK(parsed->channels[0].nodeIndex == 1);
	asset.animations.push_back(std::move(*parsed));
	const auto pose = EvaluateModelPose(asset, 0u, 0.5f, false);
	REQUIRE(pose.has_value());
	CHECK(pose->nodeWorld[1][3].x == doctest::Approx(2.0f));
	GltfAnimation unmatched;
	GltfAnimationChannel missing;
	missing.nodeIndex = 0;
	missing.boneName = "missing";
	unmatched.channels.push_back(missing);
	RemapExternalAnimation(unmatched, joints, [&](std::uint32_t node) -> std::string_view { return asset.nodes[node].name; });
	CHECK(unmatched.channels[0].nodeIndex == UINT32_MAX);
	bytes[0] = std::byte{0};
	CHECK_FALSE(ParseExternalAnimation(bytes).has_value());
}

TEST_CASE("external animation remaps Mixamo humanoid names onto VRM joints")
{
	GltfAsset asset;
	asset.nodes.resize(6);
	asset.nodes[0].name = "J_Bip_C_Hips";
	asset.nodes[1].name = "J_Bip_C_UpperChest";
	asset.nodes[2].name = "J_Bip_L_UpperArm";
	asset.nodes[3].name = "J_Bip_R_LowerLeg";
	asset.nodes[4].name = "J_Bip_L_Hand";
	asset.nodes[5].name = "J_Bip_L_Index2";
	const std::vector<std::uint32_t> joints{0, 1, 2, 3, 4, 5};

	GltfAnimation animation;
	for (const char* name: {"mixamorig:Hips", "mixamorig:Spine2", "mixamorig:LeftArm", "mixamorig:RightLeg", "mixamorig:LeftHand", "mixamorig:LeftHandIndex2"})
	{
		animation.channels.push_back({.boneName = name});
	}
	RemapExternalAnimation(animation, joints, [&](std::uint32_t node) -> std::string_view { return asset.nodes[node].name; });

	REQUIRE(animation.channels.size() == joints.size());
	for (std::size_t i = 0; i < joints.size(); ++i)
	{
		CHECK(animation.channels[i].nodeIndex == joints[i]);
	}
}

TEST_CASE("external cubic clips retain tangent triples and reject truncated values")
{
	std::vector<std::byte> bytes;
	const auto append = [&bytes](const auto& value)
	{
		const auto* first = reinterpret_cast<const std::byte*>(&value);
		bytes.insert(bytes.end(), first, first + sizeof(value));
	};
	AnimHeaderDisk header;
	header.channelCount = 1;
	append(header);
	ChannelHeaderDiskV5 channel;
	channel.channel.keyCount = 2;
	channel.channel.interp = static_cast<std::uint8_t>(AnimInterpDisk::CubicSpline);
	append(channel);
	append(0.0f);
	append(1.0f);
	for (const glm::vec4 value: {glm::vec4(0), glm::vec4(0), glm::vec4(0), glm::vec4(0), glm::vec4(2, 0, 0, 0), glm::vec4(0)})
	{
		append(value);
	}
	auto clip = ParseExternalAnimation(bytes);
	REQUIRE(clip.has_value());
	GltfAsset asset;
	asset.nodes.resize(1);
	asset.animations.push_back(std::move(*clip));
	const auto pose = EvaluateModelPose(asset, 0u, 0.25f, false);
	REQUIRE(pose.has_value());
	CHECK(pose->nodeWorld[0][3].x == doctest::Approx(0.3125f));
	bytes.pop_back();
	CHECK_FALSE(ParseExternalAnimation(bytes).has_value());
}

TEST_CASE("legacy animation versions retain their header layouts and cubic rotations match native sampling")
{
	for (std::uint32_t version: {1u, 2u, 3u, 4u})
	{
		std::vector<std::byte> bytes;
		const auto append = [&bytes](const auto& value)
		{
			const auto* first = reinterpret_cast<const std::byte*>(&value);
			bytes.insert(bytes.end(), first, first + sizeof(value));
		};
		AnimHeaderDisk header;
		header.version = version;
		header.channelCount = 1;
		const auto* raw = reinterpret_cast<const std::byte*>(&header);
		bytes.insert(bytes.end(), raw, raw + (version < 3 ? 14 : sizeof(header)));
		ChannelHeaderDisk channel;
		channel.path = static_cast<std::uint8_t>(AnimPathDisk::Rotation);
		channel.interp = version == 4 ? 2 : 0;
		channel.keyCount = 2;
		append(channel);
		append(0.f);
		append(1.f);
		std::vector<glm::vec4> values;
		if (version == 4)
			values = {{0, 0, 0, 0}, {0, 0, 0, 2}, {0, 0, 1, 0}, {0, 0, -1, 0}, {0, 0, 2, 0}, {0, 0, 0, 0}};
		else
			values = {{0, 0, 0, 2}, {0, 0, 2, 0}};
		for (const auto& value: values) append(value);
		auto parsed = ParseExternalAnimation(bytes);
		REQUIRE(parsed.has_value());
		GltfAsset asset;
		asset.nodes.resize(1);
		asset.animations.push_back(std::move(*parsed));
		const auto pose = EvaluateModelPose(asset, 0u, 0.25f, false);
		REQUIRE(pose.has_value());
		float times[] = {0.f, 1.f};
		native_sampling::GpuChannel gpu;
		gpu.interpolation = channel.interp;
		gpu.timesCount = 2;
		const auto rotation = native_sampling::SampleRotation(gpu, 0.25f, times, values.data());
		CHECK(glm::length(rotation) == doctest::Approx(1.f));
		const auto expected = glm::mat4_cast(glm::quat(rotation.w, rotation.x, rotation.y, rotation.z));
		for (int column = 0; column < 3; ++column)
			for (int row = 0; row < 3; ++row)
				CHECK(pose->nodeWorld[0][column][row] == doctest::Approx(expected[column][row]));
	}
}

TEST_CASE("model pose composes matrix and TRS nodes in parent order")
{
	GltfAsset asset;
	asset.nodes.resize(3);
	asset.nodes[0].parentIndex = 2; // Parent need not precede child in the asset.
	asset.nodes[0].translation = {1.0f, 0.0f, 0.0f};
	asset.nodes[1].parentIndex = 0;
	asset.nodes[1].translation = {0.0f, 3.0f, 0.0f};
	asset.nodes[2].hasMatrix = true;
	asset.nodes[2].matrix = glm::scale(glm::translate(glm::mat4{1.0f}, {10.0f, 0.0f, 0.0f}), {2.0f, 2.0f, 2.0f});
	const auto pose = EvaluateModelPose(asset);
	REQUIRE(pose.has_value());
	CHECK(pose->nodeWorld[0][3].x == doctest::Approx(12.0f));
	CHECK(pose->nodeWorld[1][3].y == doctest::Approx(6.0f));
	CHECK(pose->nodeWorld[2][0].x == doctest::Approx(2.0f));
}

TEST_CASE("model pose builds all global-joint inverse-bind skin palettes")
{
	GltfAsset asset;
	asset.nodes.resize(2);
	asset.nodes[0].translation = {2.0f, 0.0f, 0.0f};
	asset.nodes[1].parentIndex = 0;
	asset.nodes[1].translation = {0.0f, 3.0f, 0.0f};
	asset.skins.push_back({.joints = {1}, .inverseBindMatrices = {glm::translate(glm::mat4{1.0f}, {0.0f, -1.0f, 0.0f})}});
	asset.skins.push_back({.joints = {0}}); // Absent inverse binds are identity.
	const auto pose = EvaluateModelPose(asset);
	REQUIRE(pose.has_value());
	REQUIRE(pose->skins.size() == 2);
	const glm::vec4 position = pose->skins[0][0] * glm::vec4{1.0f, 0.0f, 0.0f, 1.0f};
	CHECK(position.x == doctest::Approx(3.0f));
	CHECK(position.y == doctest::Approx(2.0f));
	CHECK(pose->skins[1][0][3].x == doctest::Approx(2.0f));
}

TEST_CASE("joint offsets apply after animation and propagate to child skin matrices")
{
	auto asset = AnimatedTranslation();
	asset.nodes.resize(2);
	asset.nodes[1].parentIndex = 0;
	asset.nodes[1].translation = {1.0f, 0.0f, 0.0f};
	asset.skins.push_back({.joints = {1}});
	const std::vector<aether::JointRotationOffset> offsets{{.node = 0, .rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3{0.0f, 0.0f, 1.0f})}};
	const auto pose = EvaluateModelPose(asset, 0u, 0.5f, false, {}, offsets);
	REQUIRE(pose.has_value());
	CHECK(pose->nodeWorld[1][3].x == doctest::Approx(1.0f));
	CHECK(pose->nodeWorld[1][3].y == doctest::Approx(1.0f));
	CHECK(pose->skins[0][0][3].y == doctest::Approx(1.0f));
}

TEST_CASE("model pose translation loops and clamps across clip bounds")
{
	const auto asset = AnimatedTranslation();
	CHECK(PositionX(asset, 0.5f) == doctest::Approx(1.0f));
	CHECK(PositionX(asset, 2.5f) == doctest::Approx(4.0f));
	CHECK(PositionX(asset, -0.5f) == doctest::Approx(0.0f));
	CHECK(PositionX(asset, 2.5f, true) == doctest::Approx(1.0f));
	CHECK(PositionX(asset, -0.5f, true) == doctest::Approx(3.0f));
	CHECK(PositionX(asset, 2.0f, true) == doctest::Approx(0.0f));
	CHECK(EvaluateModelPose(asset)->nodeWorld[0][3].x == doctest::Approx(0.0f));
}

TEST_CASE("model pose step selects the preceding key including exact key boundaries")
{
	const auto asset = AnimatedTranslation(GltfInterpolation::Step);
	CHECK(PositionX(asset, 0.9f) == doctest::Approx(0.0f));
	CHECK(PositionX(asset, 1.0f) == doctest::Approx(2.0f));
	CHECK(PositionX(asset, 1.9f) == doctest::Approx(2.0f));
	CHECK(PositionX(asset, 2.0f) == doctest::Approx(4.0f));
}

TEST_CASE("model pose rotation uses normalized shortest-path linear interpolation")
{
	auto asset = AnimatedTranslation();
	auto& channel = asset.animations[0].channels[0];
	channel.path = GltfAnimationPath::Rotation;
	channel.times = {0.0f, 1.0f};
	const float halfRoot = std::sqrt(0.5f);
	channel.values = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, -halfRoot, -halfRoot}};
	const auto pose = EvaluateModelPose(asset, 0u, 0.5f, false);
	REQUIRE(pose.has_value());
	const glm::vec4 rotated = pose->nodeWorld[0] * glm::vec4{1.0f, 0.0f, 0.0f, 0.0f};
	CHECK(rotated.x == doctest::Approx(halfRoot));
	CHECK(rotated.y == doctest::Approx(halfRoot));
	CHECK(glm::length(glm::vec3(rotated)) == doctest::Approx(1.0f));
}

TEST_CASE("model pose cubic spline uses key tangent triplets scaled by key interval")
{
	auto asset = AnimatedTranslation(GltfInterpolation::CubicSpline);
	auto& channel = asset.animations[0].channels[0];
	channel.times = {0.0f, 2.0f};
	channel.values = {glm::vec4{0.0f}, glm::vec4{0.0f}, {4.0f, 0.0f, 0.0f, 0.0f}, glm::vec4{0.0f}, {2.0f, 0.0f, 0.0f, 0.0f}, glm::vec4{0.0f}};
	CHECK(PositionX(asset, 0.0f) == doctest::Approx(0.0f));
	CHECK(PositionX(asset, 1.0f) == doctest::Approx(2.0f));
	CHECK(PositionX(asset, 2.0f) == doctest::Approx(2.0f));
	channel.path = GltfAnimationPath::Rotation;
	channel.values = {glm::vec4{0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, glm::vec4{0.0f}, glm::vec4{0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, glm::vec4{0.0f}};
	const auto pose = EvaluateModelPose(asset, 0u, 1.0f, false);
	REQUIRE(pose.has_value());
	const glm::vec4 rotated = pose->nodeWorld[0] * glm::vec4{1.0f, 0.0f, 0.0f, 0.0f};
	CHECK(rotated.x == doctest::Approx(0.0f).epsilon(0.00001f));
	CHECK(rotated.y == doctest::Approx(1.0f));
}

TEST_CASE("model pose root lock preserves translation on children of node zero")
{
	auto asset = AnimatedTranslation();
	asset.nodes.resize(2);
	asset.nodes[1].parentIndex = 0;
	asset.nodes[1].translation = {7.0f, 0.0f, 0.0f};
	asset.animations[0].channels[0].nodeIndex = 1;
	asset.animations[0].rootLocked = true;
	const auto pose = EvaluateModelPose(asset, 0u, 0.5f, false);
	REQUIRE(pose.has_value());
	CHECK(pose->nodeWorld[1][3].x == doctest::Approx(7.0f));
}

TEST_CASE("model pose rejects malformed hierarchy skin and animation data")
{
	auto asset = AnimatedTranslation();
	SUBCASE("cycle")
	{
		asset.nodes[0].parentIndex = 0;
	}
	SUBCASE("invalid parent")
	{
		asset.nodes[0].parentIndex = 1;
	}
	SUBCASE("invalid negative parent")
	{
		asset.nodes[0].parentIndex = -2;
	}
	SUBCASE("invalid child")
	{
		asset.nodes[0].children = {1};
	}
	SUBCASE("invalid joint")
	{
		asset.skins.push_back({.joints = {1}});
	}
	SUBCASE("mismatched inverse binds")
	{
		asset.skins.push_back({.joints = {0, 0}, .inverseBindMatrices = {glm::mat4{1.0f}}});
	}
	SUBCASE("invalid channel target")
	{
		asset.animations[0].channels[0].nodeIndex = 1;
	}
	SUBCASE("matrix channel target")
	{
		asset.nodes[0].hasMatrix = true;
	}
	SUBCASE("missing keys")
	{
		asset.animations[0].channels[0].times.clear();
	}
	SUBCASE("missing values")
	{
		asset.animations[0].channels[0].values.pop_back();
	}
	SUBCASE("missing cubic triplets")
	{
		asset.animations[0].channels[0].interpolation = GltfInterpolation::CubicSpline;
	}
	SUBCASE("repeated keys")
	{
		asset.animations[0].channels[0].times[1] = 0.0f;
	}
	SUBCASE("non-finite keys")
	{
		asset.animations[0].channels[0].times[1] = std::numeric_limits<float>::infinity();
	}
	SUBCASE("non-finite values")
	{
		asset.animations[0].channels[0].values[0].x = std::numeric_limits<float>::quiet_NaN();
	}
	SUBCASE("invalid morph target count")
	{
		asset.animations[0].channels[0].path = GltfAnimationPath::Weights;
	}
	CHECK_FALSE(EvaluateModelPose(asset, 0u).has_value());
}

TEST_CASE("model pose samples morph target weights with ordinary key interpolation")
{
	GltfAsset asset;
	asset.nodes.resize(1);
	GltfPrimitive primitive;
	primitive.nodeIndex = 0;
	primitive.morphTargets = {{.defaultWeight = 0.0f}, {.defaultWeight = 0.2f}};
	asset.primitives.push_back(std::move(primitive));
	GltfAnimationChannel channel;
	channel.path = GltfAnimationPath::Weights;
	channel.morphTargetCount = 2;
	channel.times = {0.0f, 1.0f};
	channel.values = {{0.0f, 0.0f, 0.0f, 0.0f}, {0.2f, 0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {0.8f, 0.0f, 0.0f, 0.0f}};
	asset.animations.push_back({.channels = {std::move(channel)}});

	const auto pose = EvaluateModelPose(asset, 0u, 0.5f, false);
	REQUIRE(pose.has_value());
	REQUIRE(pose->morphWeights.size() == 1);
	REQUIRE(pose->morphWeights[0].size() == 2);
	CHECK(pose->morphWeights[0][0] == doctest::Approx(0.5f));
	CHECK(pose->morphWeights[0][1] == doctest::Approx(0.5f));
}

TEST_CASE("model pose rejects invalid clip indices and non-finite evaluation time")
{
	const auto asset = AnimatedTranslation();
	CHECK_FALSE(EvaluateModelPose(asset, 1u).has_value());
	CHECK_FALSE(EvaluateModelPose(asset, 0u, std::numeric_limits<float>::infinity()).has_value());
	CHECK_FALSE(EvaluateModelPose(asset, {}, std::numeric_limits<float>::quiet_NaN()).has_value());
}

TEST_CASE("actual native shader sampling matches portable model pose for every TRS interpolation")
{
	for (const auto interpolation: {GltfInterpolation::Step, GltfInterpolation::Linear, GltfInterpolation::CubicSpline})
	{
		for (const auto path: {GltfAnimationPath::Translation, GltfAnimationPath::Scale, GltfAnimationPath::Rotation})
		{
			GltfAsset asset;
			asset.nodes.resize(1);
			GltfAnimationChannel channel;
			channel.path = path;
			channel.interpolation = interpolation;
			channel.times = {0.25f, 0.75f, 2.25f};
			const std::vector<glm::vec4> keyValues = path == GltfAnimationPath::Rotation ? std::vector<glm::vec4>{{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, -0.70710678f, -0.70710678f}, {0.0f, 0.0f, 1.0f, 0.0f}}
			                                                                             : std::vector<glm::vec4>{{1.0f, 2.0f, 3.0f, 0.0f}, {3.0f, -2.0f, 1.0f, 0.0f}, {2.0f, 3.0f, 4.0f, 0.0f}};
			for (const auto& value: keyValues)
			{
				if (interpolation == GltfInterpolation::CubicSpline)
				{
					channel.values.push_back({0.2f, -0.3f, 0.5f, 0.0f});
				}
				channel.values.push_back(value);
				if (interpolation == GltfInterpolation::CubicSpline)
				{
					channel.values.push_back({-0.5f, 0.6f, 0.1f, 0.0f});
				}
			}
			asset.animations.push_back({.channels = {channel}});
			// Nonzero prefixes catch accidental treatment of byte offsets as indices.
			std::vector<float> packedTimes{99.0f, 99.0f};
			packedTimes.insert(packedTimes.end(), channel.times.begin(), channel.times.end());
			std::vector<glm::vec4> packedValues{glm::vec4{99.0f}};
			packedValues.insert(packedValues.end(), channel.values.begin(), channel.values.end());
			native_sampling::GpuChannel gpuChannel;
			gpuChannel.interpolation = static_cast<std::uint32_t>(interpolation);
			gpuChannel.timesOffset = 2u * sizeof(float);
			gpuChannel.timesCount = static_cast<std::uint32_t>(channel.times.size());
			gpuChannel.valuesOffset = sizeof(glm::vec4);
			for (const float time: {-1.0f, 0.0f, 0.25f, 0.5f, 0.75f, 1.5f, 2.25f, 3.0f})
			{
				INFO("interpolation=" << static_cast<int>(interpolation) << " path=" << static_cast<int>(path) << " time=" << time);
				const auto pose = EvaluateModelPose(asset, 0u, time, false);
				REQUIRE(pose.has_value());
				glm::mat4 nativeMatrix{1.0f};
				if (path == GltfAnimationPath::Rotation)
				{
					const auto sample = native_sampling::SampleRotation(gpuChannel, time, packedTimes.data(), packedValues.data());
					nativeMatrix = glm::mat4_cast(glm::quat{sample.w, sample.x, sample.y, sample.z});
				}
				else
				{
					const auto sample = native_sampling::SampleChannelValue(gpuChannel, time, packedTimes.data(), packedValues.data());
					nativeMatrix = path == GltfAnimationPath::Translation ? glm::translate(nativeMatrix, glm::vec3(sample)) : glm::scale(nativeMatrix, glm::vec3(sample));
				}
				for (int column = 0; column < 4; ++column)
				{
					for (int row = 0; row < 4; ++row)
					{
						CHECK(pose->nodeWorld[0][column][row] == doctest::Approx(nativeMatrix[column][row]).epsilon(0.00001f));
					}
				}
			}
		}
	}
}

TEST_CASE("actual native shader handles one-key cubic triplets and sub-microsecond key intervals")
{
	auto asset = AnimatedTranslation(GltfInterpolation::CubicSpline);
	auto& channel = asset.animations[0].channels[0];
	channel.times = {0.0f};
	channel.values = {{10.0f, 0.0f, 0.0f, 0.0f}, {3.0f, 0.0f, 0.0f, 0.0f}, {20.0f, 0.0f, 0.0f, 0.0f}};
	native_sampling::GpuChannel gpuChannel;
	gpuChannel.interpolation = static_cast<std::uint32_t>(channel.interpolation);
	gpuChannel.timesCount = 1;
	CHECK(native_sampling::SampleChannelValue(gpuChannel, 0.0f, channel.times.data(), channel.values.data()).x == doctest::Approx(PositionX(asset, 0.0f)));

	channel.interpolation = GltfInterpolation::Linear;
	channel.times = {0.0f, 0.0000005f};
	channel.values = {glm::vec4{0.0f}, {4.0f, 0.0f, 0.0f, 0.0f}};
	gpuChannel.interpolation = static_cast<std::uint32_t>(channel.interpolation);
	gpuChannel.timesCount = 2;
	CHECK(native_sampling::SampleChannelValue(gpuChannel, 0.00000025f, channel.times.data(), channel.values.data()).x == doctest::Approx(2.0f));
	CHECK(PositionX(asset, 0.00000025f) == doctest::Approx(2.0f));
}

TEST_CASE("frame pose cache shares copied modular states and preserves every skin palette")
{
	auto asset = AnimatedTranslation();
	asset.nodes.resize(2);
	asset.nodes[0].children.push_back(1);
	asset.nodes[1].parentIndex = 0;
	asset.nodes[1].translation = {0, 2, 0};
	asset.skins.push_back({.joints = {0, 1}, .inverseBindMatrices = {glm::mat4{1.0f}, glm::mat4{1.0f}}});
	asset.skins.push_back({.joints = {0}, .inverseBindMatrices = {glm::translate(glm::mat4{1.0f}, glm::vec3{-3.0f, 0.0f, 0.0f})}});
	aether::SkinnedMeshComponent first;
	first.animTime = .5f;
	first.jointOffsets.push_back({.node = 0, .rotation = glm::angleAxis(.2f, glm::vec3{0, 1, 0})});
	first.jointPoseOverrides.push_back({.node = 0, .transform = glm::translate(glm::mat4{1.0f}, glm::vec3{4, 2, 1})});
	aether::SkinnedMeshComponent sibling = first;
	REQUIRE(first.jointOffsets.data() != sibling.jointOffsets.data());
	REQUIRE(first.jointPoseOverrides.data() != sibling.jointPoseOverrides.data());
	FrameModelPoseCache cache;
	const auto one = cache.FindOrEvaluate(asset, &first);
	const auto two = cache.FindOrEvaluate(asset, &sibling);
	REQUIRE(one.has_value()); REQUIRE(two.has_value());
	CHECK(*one == *two);
	CHECK(cache.EvaluationCount() == 1);
	CHECK(cache.HitCount() == 1);
	const auto& pose = cache.GetPose(*one);
	REQUIRE(pose.skins.size() == 2);
	CHECK(pose.skins[0][0][3].x == doctest::Approx(4));
	CHECK(pose.skins[0][1][3].x == doctest::Approx(4));
	CHECK(pose.skins[0][1][3].y == doctest::Approx(4));
	CHECK(pose.skins[1][0][3].x == doctest::Approx(1));
}

TEST_CASE("frame pose cache distinguishes effective clocks fades and correction contents")
{
	auto asset = AnimatedTranslation();
	auto alternate = asset.animations[0];
	for (auto& value: alternate.channels[0].values) { value.x += 10; }
	asset.animations.push_back(std::move(alternate));
	std::vector<aether::SkinnedMeshComponent> states(10);
	for (auto& state: states) { state.animTime = .5f; }
	states[1].animTime = .75f;
	states[2].clipIndex = 1;
	states[3].blends = {{.clipIndex = 1, .time = .4f, .weight = .3f}};
	states[4] = states[3]; states[4].blends[0].time = .8f;
	states[5] = states[3]; states[5].blends[0].weight = .7f;
	states[8] = states[3]; states[8].blends[0].mask = std::make_shared<const aether::NodeMask>(1, 0u);
	states[9].rootOffset = {.node = 0, .translation = {0, 0, 1}};
	states[6].jointOffsets.push_back({.node = 0, .rotation = glm::angleAxis(.2f, glm::vec3{0, 0, 1})});
	states[7].jointPoseOverrides.push_back({.node = 0, .transform = glm::translate(glm::mat4{1.0f}, glm::vec3{8, 0, 0})});
	FrameModelPoseCache cache;
	for (std::size_t index = 0; index < states.size(); ++index)
	{
		const auto result = cache.FindOrEvaluate(asset, &states[index]);
		REQUIRE(result.has_value());
		CHECK(*result == index);
	}
	CHECK(cache.EvaluationCount() == states.size());
	aether::SkinnedMeshComponent samePose = states[0];
	samePose.looping = false; samePose.playbackSpeed = 3;
	samePose.blends = {{.clipIndex = UINT32_MAX, .time = std::numeric_limits<float>::quiet_NaN(), .weight = .8f, .rate = 5}};
	const auto same = cache.FindOrEvaluate(asset, &samePose);
	REQUIRE(same.has_value()); CHECK(*same == 0);
	CHECK(cache.EvaluationCount() == states.size());
	auto differentAsset = asset;
	const auto distinct = cache.FindOrEvaluate(differentAsset, &states[0]);
	REQUIRE(distinct.has_value()); CHECK(*distinct == states.size());
	CHECK(cache.EvaluationCount() == states.size() + 1);
}

TEST_CASE("frame pose cache does not hide invalid correction batches behind a prior hit")
{
	auto asset = AnimatedTranslation();
	aether::SkinnedMeshComponent valid;
	valid.animTime = .5f;
	FrameModelPoseCache cache;
	REQUIRE(cache.FindOrEvaluate(asset, &valid).has_value());
	aether::SkinnedMeshComponent invalid = valid;
	invalid.jointPoseOverrides.push_back({.node = 0, .transform = glm::mat4{1.0f}});
	SUBCASE("projective") { invalid.jointPoseOverrides[0].transform[0].w = .1f; }
	SUBCASE("non-finite") { invalid.jointPoseOverrides[0].transform[0].x = std::numeric_limits<float>::infinity(); }
	SUBCASE("duplicate") { invalid.jointPoseOverrides.push_back(invalid.jointPoseOverrides[0]); }
	SUBCASE("missing node") { invalid.jointPoseOverrides[0].node = 1; }
	SUBCASE("oversized batch") { invalid.jointPoseOverrides.resize(129, invalid.jointPoseOverrides[0]); }
	SUBCASE("non-finite clock") { invalid.animTime = std::numeric_limits<float>::quiet_NaN(); }
	CHECK_FALSE(cache.FindOrEvaluate(asset, &invalid).has_value());
	CHECK_FALSE(cache.FindOrEvaluate(asset, &invalid).has_value());
	CHECK(cache.EvaluationCount() == 3);
	const auto same = cache.FindOrEvaluate(asset, &valid);
	REQUIRE(same.has_value()); CHECK(*same == 0);
}

TEST_CASE("frame pose cache clear invalidates model edits and rest poses remain distinct from animation")
{
	auto asset = AnimatedTranslation();
	aether::SkinnedMeshComponent state;
	state.animTime = .5f;
	FrameModelPoseCache cache;
	const auto animated = cache.FindOrEvaluate(asset, &state);
	const auto rest = cache.FindOrEvaluate(asset);
	REQUIRE(animated.has_value()); REQUIRE(rest.has_value());
	CHECK(*animated != *rest);
	CHECK(cache.GetPose(*animated).nodeWorld[0][3].x == doctest::Approx(1));
	CHECK(cache.GetPose(*rest).nodeWorld[0][3].x == doctest::Approx(0));
	cache.Clear();
	for (auto& value: asset.animations[0].channels[0].values) { value.x += 7; }
	const auto changed = cache.FindOrEvaluate(asset, &state);
	REQUIRE(changed.has_value()); CHECK(*changed == 0);
	CHECK(cache.EvaluationCount() == 1);
	CHECK(cache.GetPose(*changed).nodeWorld[0][3].x == doctest::Approx(8));
}

TEST_CASE("frame pose cache cannot alias rest pose with an invalid clip or clock")
{
	auto asset = AnimatedTranslation();
	FrameModelPoseCache cache;
	REQUIRE(cache.FindOrEvaluate(asset).has_value());
	aether::SkinnedMeshComponent invalid;
	invalid.clipIndex = UINT32_MAX;
	CHECK_FALSE(cache.FindOrEvaluate(asset, &invalid).has_value());
	GltfAsset staticAsset;
	staticAsset.nodes.resize(1);
	REQUIRE(cache.FindOrEvaluate(staticAsset).has_value());
	invalid.animTime = std::numeric_limits<float>::quiet_NaN();
	CHECK_FALSE(cache.FindOrEvaluate(staticAsset, &invalid).has_value());
}

TEST_CASE("frame pose cache snapshots mutable correction vectors even across hash bucket collisions")
{
	auto asset = AnimatedTranslation();
	aether::SkinnedMeshComponent state;
	state.animTime = .5f;
	state.jointPoseOverrides.push_back({.node = 0, .transform = glm::mat4{1.0f}});
	state.jointPoseOverrides[0].transform[3].x = 1;
	FrameModelPoseCache cache;
	const auto first = cache.FindOrEvaluate(asset, &state);
	REQUIRE(first.has_value());
	const auto firstBucket = ModelPoseKey::From(asset, &state).Hash() & 255u;
	bool collision = false;
	for (int value = 2; value < 100000; ++value)
	{
		state.jointPoseOverrides[0].transform[3].x = static_cast<float>(value);
		if ((ModelPoseKey::From(asset, &state).Hash() & 255u) == firstBucket) { collision = true; break; }
	}
	REQUIRE(collision);
	const float changedPosition = state.jointPoseOverrides[0].transform[3].x;
	const auto changed = cache.FindOrEvaluate(asset, &state);
	REQUIRE(changed.has_value()); CHECK(*changed != *first);
	CHECK(cache.GetPose(*changed).nodeWorld[0][3].x == changedPosition);
	CHECK(cache.GetPose(*first).nodeWorld[0][3].x == 1);
	state.jointPoseOverrides.clear(); state.jointPoseOverrides.shrink_to_fit();
	state.jointOffsets.push_back({.node = 0, .rotation = glm::angleAxis(.2f, glm::vec3{0, 1, 0})});
	const auto manual = cache.FindOrEvaluate(asset, &state);
	REQUIRE(manual.has_value());
	state.jointOffsets[0].rotation = glm::angleAxis(.7f, glm::vec3{0, 1, 0});
	const auto turned = cache.FindOrEvaluate(asset, &state);
	REQUIRE(turned.has_value()); CHECK(*turned != *manual);
	CHECK(cache.GetPose(*turned).nodeWorld[0][0][0] != cache.GetPose(*manual).nodeWorld[0][0][0]);
	state.timelineOffsets.push_back({.node = 0, .rotation = glm::angleAxis(.5f, glm::vec3{0, 1, 0})});
	const auto timeline = cache.FindOrEvaluate(asset, &state);
	REQUIRE(timeline.has_value()); CHECK(*timeline != *turned);
}

TEST_CASE("frame pose cache owns corrections across key table growth and source vector retirement")
{
	auto asset = AnimatedTranslation();
	aether::SkinnedMeshComponent state;
	state.animTime = .5f;
	state.jointPoseOverrides.push_back({.node = 0, .transform = glm::mat4{1.0f}});
	FrameModelPoseCache cache;
	for (std::uint32_t index = 0; index < 180; ++index)
	{
		state.jointPoseOverrides[0].transform[3].x = static_cast<float>(index + 1);
		const auto result = cache.FindOrEvaluate(asset, &state);
		REQUIRE(result.has_value()); CHECK(*result == index);
	}
	state.jointPoseOverrides.clear(); state.jointPoseOverrides.shrink_to_fit();
	aether::SkinnedMeshComponent query;
	query.animTime = .5f;
	query.jointPoseOverrides.push_back({.node = 0, .transform = glm::mat4{1.0f}});
	for (std::uint32_t index = 0; index < 180; ++index)
	{
		query.jointPoseOverrides[0].transform[3].x = static_cast<float>(index + 1);
		const auto result = cache.FindOrEvaluate(asset, &query);
		REQUIRE(result.has_value()); CHECK(*result == index);
		CHECK(cache.GetPose(*result).nodeWorld[0][3].x == static_cast<float>(index + 1));
	}
	CHECK(cache.EvaluationCount() == 180);
	CHECK(cache.HitCount() == 180);
}

TEST_CASE("frame pose cache preserves uncached validation for non-finite state inputs")
{
	auto asset = AnimatedTranslation();
	aether::SkinnedMeshComponent valid;
	valid.animTime = .5f;
	FrameModelPoseCache cache;
	REQUIRE(cache.FindOrEvaluate(asset, &valid).has_value());
	aether::SkinnedMeshComponent invalid = valid;
	const float nan = std::numeric_limits<float>::quiet_NaN(), infinity = std::numeric_limits<float>::infinity();
	SUBCASE("NaN clock") { invalid.animTime = nan; }
	SUBCASE("infinite clock") { invalid.animTime = infinity; }
	SUBCASE("NaN active fade clock") { invalid.blends = {{.time = nan, .weight = .5f}}; }
	SUBCASE("infinite active fade clock") { invalid.blends = {{.time = infinity, .weight = .5f}}; }
	SUBCASE("infinite fade weight") { invalid.blends = {{.time = .75f, .weight = infinity}}; }
	SUBCASE("NaN inactive fade weight") { invalid.blends = {{.time = nan, .weight = nan}}; }
	SUBCASE("NaN manual rotation") { invalid.jointOffsets.push_back({.node = 0, .rotation = glm::quat{1, nan, 0, 0}}); }
	SUBCASE("infinite manual rotation") { invalid.jointOffsets.push_back({.node = 0, .rotation = glm::quat{1, infinity, 0, 0}}); }
	SUBCASE("NaN global correction")
	{
		invalid.jointPoseOverrides.push_back({.node = 0, .transform = glm::mat4{1}});
		invalid.jointPoseOverrides[0].transform[3].y = nan;
	}
	const auto uncached = EvaluateAnimationStatePose(asset, invalid, invalid.jointPoseOverrides);
	const auto cached = cache.FindOrEvaluate(asset, &invalid);
	CHECK(cached.has_value() == uncached.has_value());
	if (!uncached)
	{
		REQUIRE_FALSE(cached.has_value());
		CHECK(cached.error().message == uncached.error().message);
	}
	CHECK(cache.FindOrEvaluate(asset, &valid).has_value());
}
