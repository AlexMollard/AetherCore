#include <cmath>
#include <map>
#include <string>
#include <vector>

#include <doctest/doctest.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "animation/SpringBoneSystem.hpp"
#include "assets/ExternalAnimation.hpp"

using namespace aether;
using namespace aether::assets;

namespace
{
	struct Skeleton
	{
		std::vector<std::string> names;
		std::vector<std::int32_t> parents;
		std::vector<glm::mat4> world;

		[[nodiscard]] std::uint32_t Find(const std::string& name) const
		{
			return static_cast<std::uint32_t>(std::ranges::find(names, name) - names.begin());
		}

		[[nodiscard]] std::vector<glm::mat4> Locals() const
		{
			std::vector<glm::mat4> locals;
			for (std::size_t i = 0; i < world.size(); ++i)
			{
				locals.push_back(parents[i] < 0 ? world[i] : glm::inverse(world[static_cast<std::size_t>(parents[i])]) * world[i]);
			}
			return locals;
		}
	};

	// A person built from canonical joint positions: `facing` turns them, `drop` lowers the arms from
	// a T-pose, `size` scales them and `axes` gives the bones an arbitrary orientation.
	Skeleton Person(const std::map<std::string, std::string>& names, float facing, float drop, float size, const glm::quat& axes)
	{
		struct Joint
		{
			const char* role;
			int parent;
			glm::vec3 position;
		};
		const glm::vec3 arm(std::cos(drop), -std::sin(drop), 0.0f);
		const auto mirror = [](glm::vec3 v) { return glm::vec3(-v.x, v.y, v.z); };
		const glm::vec3 shoulder(0.2f, 1.4f, 0.0f);
		const std::vector<Joint> joints{
		        {"hips", -1, {0, 1, 0}},
		        {"head", 0, {0, 1.6f, 0}},
		        {"leftupperarm", 0, shoulder},
		        {"leftlowerarm", 2, shoulder + arm * 0.3f},
		        {"lefthand", 3, shoulder + arm * 0.6f},
		        {"rightupperarm", 0, mirror(shoulder)},
		        {"rightlowerarm", 5, mirror(shoulder + arm * 0.3f)},
		        {"righthand", 6, mirror(shoulder + arm * 0.6f)},
		        {"leftupperleg", 0, {0.1f, 0.9f, 0}},
		        {"leftlowerleg", 8, {0.1f, 0.5f, 0}},
		        {"leftfoot", 9, {0.1f, 0.0f, 0}},
		        {"rightupperleg", 0, {-0.1f, 0.9f, 0}},
		        {"rightlowerleg", 11, {-0.1f, 0.5f, 0}},
		        {"rightfoot", 12, {-0.1f, 0.0f, 0}},
		};
		Skeleton out;
		const glm::quat turn = glm::angleAxis(facing, glm::vec3(0, 1, 0));
		for (const Joint& joint: joints)
		{
			out.names.push_back(names.contains(joint.role) ? names.at(joint.role) : joint.role);
			out.parents.push_back(joint.parent);
			out.world.push_back(glm::translate(glm::mat4(1.0f), turn * joint.position * size) * glm::mat4_cast(turn * axes));
		}
		return out;
	}
} // namespace

TEST_CASE("A humanoid clip keeps its meaning on a rig with other names, axes, facing, size and rest pose")
{
	const Skeleton source = Person({{"hips", "mixamorig:Hips"}, {"leftupperarm", "mixamorig:LeftArm"}, {"leftlowerarm", "mixamorig:LeftForeArm"}}, 0.0f, 0.0f, 100.0f, glm::normalize(glm::quat(0.5f, 0.1f, -0.7f, 0.3f)));
	const Skeleton target = Person({{"hips", "J_Bip_C_Hips"}, {"leftupperarm", "J_Bip_L_UpperArm"}, {"leftlowerarm", "lowerarm_l"}}, glm::pi<float>(), 0.8f, 1.5f, glm::quat(1, 0, 0, 0));
	const auto sourceLocals = source.Locals();
	const auto targetLocals = target.Locals();
	const HumanoidRig from(source.names, source.parents, sourceLocals);
	const HumanoidRig to(target.names, target.parents, targetLocals);
	REQUIRE(from.IsValid());
	REQUIRE(to.IsValid());

	// The source raises its left arm to point up and forward, bends its elbow, and squats and steps left.
	const glm::vec3 armAim = glm::normalize(glm::vec3(0.3f, 0.8f, 0.5f));
	const glm::quat raise(glm::vec3(1, 0, 0), armAim);
	const glm::quat bend = glm::angleAxis(1.1f, glm::vec3(0, 0, 1));
	const auto hips = source.Find("mixamorig:Hips");
	const auto upper = source.Find("mixamorig:LeftArm");
	const auto lower = source.Find("mixamorig:LeftForeArm");
	const auto rest = [](const Skeleton& s, std::uint32_t node) { return glm::quat_cast(glm::mat3(s.world[node])); };
	const glm::quat upperWorld = raise * rest(source, upper);
	const glm::quat lowerWorld = raise * bend * rest(source, lower);
	const auto key = [](const glm::quat& q) { return std::vector<glm::vec4>{{q.x, q.y, q.z, q.w}}; };

	GltfAnimation clip;
	clip.channels.push_back({.boneName = "mixamorig:LeftArm", .path = GltfAnimationPath::Rotation, .times = {0.0f}, .values = key(glm::inverse(rest(source, hips)) * upperWorld), .humanoid = from.Bind(upper)});
	clip.channels.push_back({.boneName = "mixamorig:LeftForeArm", .path = GltfAnimationPath::Rotation, .times = {0.0f}, .values = key(glm::inverse(upperWorld) * lowerWorld), .humanoid = from.Bind(lower)});
	clip.channels.push_back({.boneName = "mixamorig:Hips", .path = GltfAnimationPath::Translation, .times = {0.0f}, .values = {glm::vec4(10.0f, 80.0f, 0.0f, 0.0f)}, .humanoid = from.Bind(hips)});
	// The source's bone lengths must not come along.
	clip.channels.push_back({.boneName = "mixamorig:LeftForeArm", .path = GltfAnimationPath::Translation, .times = {0.0f}, .values = {glm::vec4(30.0f, 0.0f, 0.0f, 0.0f)}, .humanoid = from.Bind(lower)});

	std::vector<std::uint32_t> joints(target.names.size());
	for (std::uint32_t i = 0; i < joints.size(); ++i)
	{
		joints[i] = i;
	}
	RemapExternalAnimation(clip, joints, [&](std::uint32_t node) -> std::string_view { return target.names[node]; }, to);
	REQUIRE(clip.channels.size() == 3);

	const auto rotation = [&](std::size_t channel) { const auto& v = clip.channels[channel].values[0]; return glm::quat(v.w, v.x, v.y, v.z); };
	const auto targetUpper = clip.channels[0].nodeIndex;
	const auto targetLower = clip.channels[1].nodeIndex;
	REQUIRE(targetUpper == target.Find("J_Bip_L_UpperArm"));
	REQUIRE(targetLower == target.Find("lowerarm_l"));
	const glm::quat newUpper = rest(target, 0) * rotation(0);
	const glm::quat newLower = newUpper * rotation(1);
	// The target faces the other way, so its forward and left are mirrored through that turn.
	const glm::quat turn = glm::angleAxis(glm::pi<float>(), glm::vec3(0, 1, 0));
	const glm::vec3 upperBone(targetLocals[targetLower][3]);
	const glm::vec3 lowerBone(targetLocals[target.Find("lefthand")][3]);
	CHECK(glm::distance(glm::normalize(newUpper * upperBone), turn * armAim) < 1e-3f);
	CHECK(glm::distance(glm::normalize(newLower * lowerBone), turn * (raise * bend * glm::vec3(1, 0, 0))) < 1e-3f);

	// 10 of 100 left and 20 of 100 down, on hips 1.5 high, for a character turned half round.
	CHECK(glm::distance(glm::vec3(clip.channels[2].values[0]), glm::vec3(-0.15f, 1.2f, 0.0f)) < 1e-3f);
}

TEST_CASE("Locking a humanoid clip's root removes its travel but keeps the hips' bob and sway")
{
	const Skeleton person = Person({}, 0.0f, 0.0f, 1.0f, glm::quat(1, 0, 0, 0));
	const auto locals = person.Locals();
	const HumanoidRig rig(person.names, person.parents, locals);
	std::vector<std::uint32_t> joints(person.names.size());
	for (std::uint32_t i = 0; i < joints.size(); ++i)
	{
		joints[i] = i;
	}
	const auto load = [&](bool locked, GltfInterpolation interpolation)
	{
		GltfAnimationChannel hips{.boneName = "hips", .path = GltfAnimationPath::Translation, .interpolation = interpolation, .times = {0.0f, 1.0f, 2.0f}, .humanoid = rig.Bind(0)};
		for (const glm::vec4& key: {glm::vec4(0, 1.0f, 0, 0), glm::vec4(0.02f, 1.05f, 1.5f, 0), glm::vec4(0, 1.0f, 3.0f, 0)})
		{
			if (interpolation == GltfInterpolation::CubicSpline)
			{
				hips.values.insert(hips.values.end(), {glm::vec4(0, 0, 1.5f, 0), key, glm::vec4(0, 0, 1.5f, 0)});
			}
			else
			{
				hips.values.push_back(key);
			}
		}
		GltfAnimation clip;
		clip.rootLocked = locked;
		clip.channels.push_back(hips);
		RemapExternalAnimation(clip, joints, [&](std::uint32_t node) -> std::string_view { return person.names[node]; }, rig);
		return clip.channels.at(0);
	};
	const auto near = [](const glm::vec4& a, const glm::vec4& b) { return glm::distance(a, b) < 1e-4f; };

	CHECK(near(load(false, GltfInterpolation::Linear).values[2], {0, 1.0f, 3.0f, 0}));

	const auto linear = load(true, GltfInterpolation::Linear);
	CHECK(linear.inPlace);
	CHECK(near(linear.values[0], {0, 1.0f, 0, 0}));
	CHECK(near(linear.values[1], {0.02f, 1.05f, 0, 0}));
	CHECK(near(linear.values[2], linear.values[0]));

	const auto cubic = load(true, GltfInterpolation::CubicSpline);
	CHECK(near(cubic.values[4], {0.02f, 1.05f, 0, 0}));
	CHECK(near(cubic.values[3], glm::vec4(0)));
	CHECK(near(cubic.values[7], cubic.values[1]));
}

TEST_CASE("Spring bones trail a moving character, stay their length and settle back to rest")
{
	SpringRig rig;
	rig.bones = {{.node = 1, .tail = {0, -0.2f, 0}, .stiffness = 0.5f, .drag = 0.4f}, {.node = 2, .tail = {0, -0.2f, 0}, .stiffness = 0.5f, .drag = 0.4f}};
	const std::vector<std::int32_t> parents{-1, 0, 1};
	const auto at = [](const glm::vec3& p) { return glm::translate(glm::mat4(1.0f), p); };
	const std::vector<glm::mat4> pose{at({0, 0, 0}), at({0, 1, 0}), at({0, 0.8f, 0})};

	SpringBoneState state;
	float x = 0.0f;
	std::vector<JointRotationOffset> offsets;
	for (int frame = 0; frame < 30; ++frame)
	{
		x += 2.0f / 60.0f;
		offsets = StepSpringBones(rig, parents, pose, at({x, 0, 0}), 1.0f / 60.0f, state);
	}
	REQUIRE(offsets.size() == 2);
	const glm::vec3 tail = offsets[0].rotation * rig.bones[0].tail;
	CHECK(tail.x < -0.02f);
	CHECK(glm::length(tail) == doctest::Approx(0.2f));
	CHECK(glm::distance(state.tails[0], glm::vec3(x, 1, 0)) == doctest::Approx(0.2f));

	for (int frame = 0; frame < 300; ++frame)
	{
		offsets = StepSpringBones(rig, parents, pose, at({x, 0, 0}), 1.0f / 60.0f, state);
	}
	CHECK(std::abs(offsets[0].rotation.w) > 0.9999f);

	// A teleport must not whip the chain across the level.
	offsets = StepSpringBones(rig, parents, pose, at({x + 50.0f, 0, 0}), 1.0f / 60.0f, state);
	CHECK(std::abs(offsets[0].rotation.w) > 0.9999f);

	rig.colliders = {{.node = 0, .group = 3, .offset = {0, 0.8f, 0.05f}, .tail = {0, 0.8f, 0.05f}, .radius = 0.1f}};
	rig.bones[0].colliderGroups = 1u << 3;
	for (int frame = 0; frame < 120; ++frame)
	{
		offsets = StepSpringBones(rig, parents, pose, at({x + 50.0f, 0, 0}), 1.0f / 60.0f, state);
	}
	CHECK(glm::distance(state.tails[0], glm::vec3(x + 50.0f, 0.8f, 0.05f)) > 0.095f);

	// A capsule pushes along its whole length, not just at its ends.
	rig.colliders[0].offset = {-1.0f, 0.8f, 0.05f};
	rig.colliders[0].tail = {1.0f, 0.8f, 0.05f};
	for (int frame = 0; frame < 120; ++frame)
	{
		offsets = StepSpringBones(rig, parents, pose, at({x + 50.0f, 0, 0}), 1.0f / 60.0f, state);
	}
	CHECK(glm::length(glm::vec2(state.tails[0].y - 0.8f, state.tails[0].z - 0.05f)) > 0.095f);
}

TEST_CASE("Spring bones hang the same at any frame rate and do not shake on uneven frames")
{
	SpringRig rig;
	rig.bones = {{.node = 0, .tail = {0, -0.07f, 0}, .stiffness = 0.4f, .drag = 0.4f}};
	const std::vector<std::int32_t> parents{-1};
	struct Lean
	{
		float mean = 0.0f;
		float shake = 0.0f; // largest change from one frame to the next, in degrees
	};
	// Walks at an even speed, moved by the previous frame's time as the physics does.
	const auto walk = [&](std::initializer_list<float> frames)
	{
		SpringBoneState state;
		float x = 0.0f;
		float late = *frames.begin();
		float before = 0.0f;
		Lean lean;
		for (int i = 0; i < 600; ++i)
		{
			const float dt = frames.begin()[static_cast<std::size_t>(i) % frames.size()];
			x += 1.45f * late;
			late = dt;
			const auto offsets = StepSpringBones(rig, parents, {glm::mat4(1.0f)}, glm::translate(glm::mat4(1.0f), {x, 0, 0}), dt, state);
			const float angle = glm::degrees(glm::angle(offsets.at(0).rotation));
			if (i >= 300)
			{
				lean.mean += angle / 300.0f;
				lean.shake = std::max(lean.shake, std::abs(angle - before));
			}
			before = angle;
		}
		return lean;
	};
	const Lean even = walk({1.0f / 60.0f});
	CHECK(even.mean > 20.0f);
	CHECK(even.shake < 0.05f);
	CHECK(walk({1.0f / 120.0f}).mean == doctest::Approx(even.mean).epsilon(0.02));
	const Lean uneven = walk({0.0203f, 0.0144f, 0.0216f, 0.0151f, 0.0199f, 0.0228f, 0.0143f});
	CHECK(uneven.mean == doctest::Approx(even.mean).epsilon(0.03));
	CHECK(uneven.shake < 2.0f);
}

TEST_CASE("Spring bones with a center ignore the center's own travel")
{
	SpringRig rig;
	rig.bones = {{.node = 1, .tail = {0, -0.2f, 0}, .stiffness = 0.5f, .drag = 0.4f, .center = 0}};
	const std::vector<std::int32_t> parents{-1, 0};
	const auto at = [](const glm::vec3& p) { return glm::translate(glm::mat4(1.0f), p); };
	const std::vector<glm::mat4> pose{at({0, 0, 0}), at({0, 1, 0})};
	SpringBoneState state;
	std::vector<JointRotationOffset> offsets;
	for (int frame = 0; frame < 30; ++frame)
	{
		offsets = StepSpringBones(rig, parents, pose, at({static_cast<float>(frame) / 30.0f, 0, 0}), 1.0f / 60.0f, state);
	}
	CHECK(std::abs(offsets.at(0).rotation.w) > 0.9999f);
}

TEST_CASE("Node constraints roll, aim and copy as VRM 1.0 defines them")
{
	// 0 root, 1 source, 2 constrained, 3 child of the constrained bone.
	const std::vector<std::int32_t> parents{-1, 0, 0, 2};
	const auto turn = [](float degrees, const glm::vec3& axis) { return glm::angleAxis(glm::radians(degrees), axis); };
	const glm::vec3 x(1, 0, 0);
	const glm::vec3 z(0, 0, 1);
	const std::vector<glm::quat> rest{glm::quat(1, 0, 0, 0), turn(30.0f, z), turn(30.0f, z), glm::quat(1, 0, 0, 0)};
	const auto run = [&](const NodeConstraint& constraint, const glm::quat& sourceTurn)
	{
		std::vector<glm::mat4> pose(4, glm::mat4(1.0f));
		pose[1] = glm::translate(glm::mat4(1.0f), {2, 0, 0}) * glm::mat4_cast(rest[1] * sourceTurn);
		pose[2] = glm::mat4_cast(rest[2]);
		pose[3] = pose[2] * glm::translate(glm::mat4(1.0f), {0, 1, 0});
		const auto offsets = ApplyNodeConstraints(std::span(&constraint, 1), parents, rest, pose);
		REQUIRE(offsets.size() == 1);
		CHECK(offsets[0].node == 2);
		// The offset goes on top of the pose, and the child rides along.
		const glm::quat turned = rest[2] * offsets[0].rotation;
		CHECK(glm::distance(glm::vec3(pose[3][3]), turned * glm::vec3(0, 1, 0)) < 1e-4f);
		return turned;
	};
	const auto same = [](const glm::quat& a, const glm::quat& b) { return std::abs(glm::dot(a, b)) > 0.99999f; };

	NodeConstraint constraint{.node = 2, .source = 1, .kind = NodeConstraintKind::Roll, .axis = x};
	CHECK(same(run(constraint, turn(60.0f, x)), rest[2] * turn(60.0f, x)));
	// Swinging the source must not swing the bone: only the twist comes along.
	CHECK(glm::distance(run(constraint, turn(40.0f, z) * turn(60.0f, x)) * x, rest[2] * x) < 1e-4f);
	constraint.weight = 0.5f;
	CHECK(same(run(constraint, turn(60.0f, x)), rest[2] * turn(30.0f, x)));

	constraint = {.node = 2, .source = 1, .kind = NodeConstraintKind::Rotation};
	const glm::quat both = turn(40.0f, z) * turn(60.0f, x);
	CHECK(same(run(constraint, both), rest[2] * both));

	constraint = {.node = 2, .source = 1, .kind = NodeConstraintKind::Aim, .axis = z};
	CHECK(glm::distance(run(constraint, glm::quat(1, 0, 0, 0)) * z, x) < 1e-4f);
}

TEST_CASE("Expression names mean the same in both VRM versions")
{
	CHECK(SharedExpressionName("Joy") == "happy");
	CHECK(SharedExpressionName("A") == "aa");
	CHECK(SharedExpressionName("blink_L") == "blinkLeft");
	CHECK(SharedExpressionName("blink") == "blink");
	CHECK(SharedExpressionName("happy") == "happy");
}
