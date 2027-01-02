#include "animation/SpringBoneSystem.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "animation/AnimationDatabase.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/World.hpp"
#include "utils/Profiler.hpp"

namespace aether
{
	std::vector<JointRotationOffset> ApplyNodeConstraints(std::span<const assets::NodeConstraint> constraints, std::span<const std::int32_t> parents, std::span<const glm::quat> restRotations, std::vector<glm::mat4>& pose)
	{
		const auto rotationOf = [](const glm::mat4& m) { return glm::normalize(glm::quat_cast(glm::mat3(glm::normalize(glm::vec3(m[0])), glm::normalize(glm::vec3(m[1])), glm::normalize(glm::vec3(m[2]))))); };
		const auto parentRotation = [&](std::uint32_t node) { return parents[node] < 0 ? glm::quat(1.0f, 0.0f, 0.0f, 0.0f) : rotationOf(pose[static_cast<std::size_t>(parents[node])]); };
		const auto isBelow = [&](std::size_t node, std::uint32_t ancestor)
		{
			for (std::int32_t i = parents[node]; i >= 0; i = parents[static_cast<std::size_t>(i)])
			{
				if (static_cast<std::uint32_t>(i) == ancestor)
				{
					return true;
				}
			}
			return false;
		};

		std::vector<JointRotationOffset> offsets;
		offsets.reserve(constraints.size());
		for (const assets::NodeConstraint& constraint: constraints)
		{
			const std::uint32_t node = constraint.node;
			const glm::quat& rest = restRotations[node];
			const glm::quat parent = parentRotation(node);
			glm::quat target = rest;
			if (constraint.kind == assets::NodeConstraintKind::Aim)
			{
				const glm::vec3 to(pose[constraint.source][3] - pose[node][3]);
				if (glm::dot(to, to) < 1e-12f)
				{
					continue;
				}
				target = glm::inverse(parent) * glm::quat(parent * rest * constraint.axis, glm::normalize(to)) * parent * rest;
			}
			else
			{
				const glm::quat& sourceRest = restRotations[constraint.source];
				const glm::quat turn = glm::inverse(sourceRest) * glm::inverse(parentRotation(constraint.source)) * rotationOf(pose[constraint.source]);
				if (constraint.kind == assets::NodeConstraintKind::Rotation)
				{
					target = rest * turn;
				}
				else
				{
					// The source's turn seen from the constrained bone, less whatever moves the axis itself.
					const glm::quat here = glm::inverse(rest) * sourceRest * turn * glm::inverse(sourceRest) * rest;
					target = rest * glm::inverse(glm::quat(constraint.axis, glm::normalize(here * constraint.axis))) * here;
				}
			}
			target = glm::slerp(rest, glm::normalize(target), constraint.weight);

			const glm::quat offset = glm::normalize(glm::inverse(rotationOf(pose[node])) * parent * target);
			const glm::mat4 turned = pose[node] * glm::mat4_cast(offset);
			const glm::mat4 carry = turned * glm::inverse(pose[node]);
			for (std::size_t i = 0; i < pose.size(); ++i)
			{
				if (isBelow(i, node))
				{
					pose[i] = carry * pose[i];
				}
			}
			pose[node] = turned;
			offsets.push_back({.node = node, .rotation = offset});
		}
		return offsets;
	}

	std::vector<JointRotationOffset> StepSpringBones(const assets::SpringRig& rig, std::span<const std::int32_t> parents, std::vector<glm::mat4> pose, const glm::mat4& modelToWorld, float dt, SpringBoneState& state)
	{
		constexpr float kStep = 1.0f / 60.0f; // VRM tunes stiffness and drag for 60 Hz frames
		constexpr float kLongestFrame = 0.1f;
		constexpr float kTravelMemory = 0.1f;
		constexpr float kTeleportDistance = 2.0f;

		const std::size_t count = rig.bones.size();
		for (glm::mat4& node: pose)
		{
			node = modelToWorld * node;
		}
		const std::vector<glm::mat4> target = pose;
		dt = std::min(dt, kLongestFrame);

		const glm::vec3 origin(modelToWorld[3]);
		if (state.tails.size() != count || state.pose.size() != pose.size() || glm::distance(origin, state.origin) > kTeleportDistance)
		{
			state = {};
			state.centers.resize(count, glm::mat4(1.0f));
			for (const assets::SpringBone& bone: rig.bones)
			{
				state.tails.push_back(glm::vec3(pose[bone.node] * glm::vec4(bone.tail, 1.0f)));
				if (bone.center != assets::kNoSpringCenter)
				{
					state.centers[state.tails.size() - 1] = pose[bone.center];
				}
			}
			state.previousTails = state.tails;
			state.turns.assign(count, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
			state.previousTurns = state.turns;
			state.pose = pose;
			state.origin = origin;
		}

		// Physics moves a character by the previous frame's time, so one frame's movement over its own
		// time is a noisy speed. Let the springs feel the recent average and carry them over the rest.
		const glm::vec3 moved = origin - state.origin;
		const float memory = std::exp(-dt / kTravelMemory);
		state.travel = state.travel * memory + moved;
		state.travelTime = state.travelTime * memory + dt;
		const glm::vec3 carried = moved - state.travel / state.travelTime * dt;
		for (std::size_t i = 0; i < count; ++i)
		{
			state.tails[i] += carried;
			state.previousTails[i] += carried;
			state.centers[i][3] += glm::vec4(carried, 0.0f);
		}
		for (glm::mat4& node: state.pose)
		{
			node[3] += glm::vec4(carried, 0.0f);
		}
		state.origin = origin;

		const float alreadyPending = state.pending;
		state.pending += dt;
		std::vector<glm::mat4> clip(pose.size());
		std::vector<std::uint8_t> swung(pose.size()); // whose `pose` no longer equals `clip`
		for (float at = kStep; state.pending > kStep * 0.999f; at += kStep)
		{
			state.pending = std::max(state.pending - kStep, 0.0f);
			const float along = std::clamp((at - alreadyPending) / dt, 0.0f, 1.0f);
			for (std::size_t n = 0; n < pose.size(); ++n)
			{
				clip[n] = state.pose[n] * (1.0f - along) + target[n] * along;
			}
			pose = clip;
			std::ranges::fill(swung, std::uint8_t{0});
			state.previousTurns = state.turns;
			for (std::size_t i = 0; i < count; ++i)
			{
				if (rig.bones[i].center != assets::kNoSpringCenter)
				{
					const glm::mat4& center = clip[rig.bones[i].center];
					const glm::mat4 carry = center * glm::affineInverse(state.centers[i]);
					state.tails[i] = glm::vec3(carry * glm::vec4(state.tails[i], 1.0f));
					state.previousTails[i] = glm::vec3(carry * glm::vec4(state.previousTails[i], 1.0f));
					state.centers[i] = center;
				}
				const assets::SpringBone& bone = rig.bones[i];
				const std::int32_t parent = parents[bone.node];
				// The parent may itself have swung: carry this bone along with it first.
				glm::mat4 rest = clip[bone.node];
				if (parent >= 0 && swung[static_cast<std::size_t>(parent)] != 0)
				{
					rest = pose[static_cast<std::size_t>(parent)] * glm::affineInverse(clip[static_cast<std::size_t>(parent)]) * rest;
				}
				const glm::vec3 head(rest[3]);
				const glm::vec3 restTail = glm::vec3(rest * glm::vec4(bone.tail, 1.0f)) - head;
				const float length = glm::length(restTail);
				const auto keepLength = [&](const glm::vec3& tail)
				{
					const glm::vec3 d = tail - head;
					return glm::dot(d, d) > 1e-12f ? head + glm::normalize(d) * length : head + restTail;
				};

				const glm::vec3 velocity = (state.tails[i] - state.previousTails[i]) * (1.0f - bone.drag);
				glm::vec3 tail = keepLength(state.tails[i] + velocity + (restTail / std::max(length, 1e-6f) * bone.stiffness + bone.gravity) * kStep);
				for (const assets::SpringCollider& collider: rig.colliders)
				{
					if ((bone.colliderGroups >> collider.group & 1u) == 0)
					{
						continue;
					}
					const glm::mat4& node = pose[collider.node];
					const glm::vec3 start(node * glm::vec4(collider.offset, 1.0f));
					const glm::vec3 along = glm::vec3(node * glm::vec4(collider.tail, 1.0f)) - start;
					const glm::vec3 centre = start + along * std::clamp(glm::dot(tail - start, along) / std::max(glm::dot(along, along), 1e-12f), 0.0f, 1.0f);
					const float reach = (collider.radius + bone.radius) * glm::length(glm::vec3(node[0]));
					const glm::vec3 away = tail - centre;
					if (glm::dot(away, away) < reach * reach && glm::dot(away, away) > 1e-12f)
					{
						tail = keepLength(centre + glm::normalize(away) * reach);
					}
				}
				state.previousTails[i] = std::exchange(state.tails[i], tail);

				const glm::vec3 local = glm::inverse(glm::mat3(rest)) * (tail - head);
				state.turns[i] = glm::normalize(glm::quat(glm::normalize(bone.tail), glm::normalize(local)));
				pose[bone.node] = rest * glm::mat4_cast(state.turns[i]);
				swung[bone.node] = 1;
			}
		}
		state.pose = target;

		std::vector<JointRotationOffset> offsets(count);
		for (std::size_t i = 0; i < count; ++i)
		{
			// Shown a step late, between the last two steps, so frames that fall between them stay smooth.
			offsets[i] = {.node = rig.bones[i].node, .rotation = glm::slerp(state.previousTurns[i], state.turns[i], state.pending / kStep)};
		}
		return offsets;
	}

	void SpringBoneSystem::Update(World& world, float dt)
	{
		AE_PROFILE_ZONE();
		if (dt <= 0.0f)
		{
			return;
		}

		// shortcut: one spring skeleton per root entity, split the key when a character wears a second one.
		std::map<std::uint32_t, std::vector<Entity>> characters;
		for (const auto handle: world.View<SkinnedMeshComponent, TransformComponent>())
		{
			const Entity entity = World::FromEntt(handle);
			const auto* db = world.Get<SkinnedMeshComponent>(entity).animDb;
			if (db == nullptr || !db->IsAlive() || !db->IsValid() || (db->GetSprings().bones.empty() && db->GetSprings().constraints.empty()) || ecs::HasDisabledAncestor(world, entity))
			{
				continue;
			}
			const auto* hierarchy = world.TryGet<HierarchyComponent>(entity);
			characters[hierarchy != nullptr && hierarchy->parent.IsValid() ? hierarchy->parent.id : entity.id].push_back(entity);
		}
		std::erase_if(m_states, [&characters](const auto& entry) { return !characters.contains(entry.first); });

		// The world and the map of states are only touched on this thread.
		struct Job
		{
			const SkinnedMeshComponent* lead = nullptr;
			const glm::mat4* modelToWorld = nullptr;
			SpringBoneState* state = nullptr;
			const std::vector<Entity>* primitives = nullptr;
			std::shared_ptr<const std::vector<JointRotationOffset>> offsets;
		};
		std::vector<Job> jobs;
		jobs.reserve(characters.size());
		for (const auto& [root, primitives]: characters)
		{
			jobs.push_back({.lead = &world.Get<SkinnedMeshComponent>(primitives.front()), .modelToWorld = &world.Get<TransformComponent>(primitives.front()).localToWorld, .state = &m_states[root], .primitives = &primitives});
		}
		m_workers.Run(jobs.size(), [&jobs, dt](std::size_t index)
		{
			Job& job = jobs[index];
			const AnimationDatabase& db = *job.lead->animDb;
			auto pose = db.SampleNodeWorld(*job.lead);
			if (!pose)
			{
				return;
			}
			const assets::SpringRig& rig = db.GetSprings();
			std::vector<JointRotationOffset> offsets;
			if (!rig.constraints.empty())
			{
				std::vector<glm::quat> rest;
				for (const glm::vec4& q: db.GetBindRotations())
				{
					rest.emplace_back(q.w, q.x, q.y, q.z);
				}
				offsets = ApplyNodeConstraints(rig.constraints, db.GetNodeParents(), rest, *pose);
			}
			const auto swings = StepSpringBones(rig, db.GetNodeParents(), std::move(*pose), *job.modelToWorld, dt, *job.state);
			offsets.insert(offsets.end(), swings.begin(), swings.end());
			job.offsets = std::make_shared<const std::vector<JointRotationOffset>>(std::move(offsets));
		});
		for (const Job& job: jobs)
		{
			if (!job.offsets)
			{
				continue;
			}
			for (const Entity primitive: *job.primitives)
			{
				world.Get<SkinnedMeshComponent>(primitive).springOffsets = job.offsets;
			}
		}
	}
} // namespace aether
