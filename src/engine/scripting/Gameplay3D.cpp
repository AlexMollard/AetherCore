#include "scripting/Gameplay3D.hpp"

#include <cmath>
#include <cstring>
#include <limits>
#include <string>

#if !defined(AETHERCORE_WEB_RUNTIME)
#	include "animation/AnimationDatabase.hpp"
#endif
#include "animation/AnimationGraph.hpp"
#include "animation/AnimationSystem.hpp"
#include "animation/Timeline.hpp"
#include "assets/GltfAsset.hpp"
#include "physics/PhysicsComponents.hpp"
#include "physics/PhysicsSystem.hpp"
#include "physics/RagdollBuilder.hpp"
#include "utils/LogCategory.hpp"
#include "utils/Logger.hpp"

namespace aether::scripting::gameplay3d
{
	namespace
	{
		[[nodiscard]] bool Alive(World& world, Entity entity)
		{
			return entity.IsValid() && world.GetRegistry().valid(World::ToEntt(entity));
		}

		[[nodiscard]] bool Finite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		// -1, which every layer call refuses, for a number that is no layer.
		[[nodiscard]] std::int32_t AnimationLayerIndex(std::int64_t value)
		{
			return value >= 0 && value < kMaxAnimationLayers ? static_cast<std::int32_t>(value) : -1;
		}
	} // namespace

	void WarnDeferredBodyCall(RigidBodyComponent& body, std::uint32_t entityId, const char* what)
	{
		if (body.deferredCallWarned)
		{
			return;
		}
		body.deferredCallWarned = true;
		AE_WARN(LogCategory::Engine,
		        "Physics.{} on entity {} had no effect: its body has not been created yet "
		        "(queued this frame, baked next). If this keeps recurring for the same "
		        "entity, the body failed to create - look for FlushPendingBodies' own "
		        "warning naming it.",
		        what, entityId);
	}

	AetherGameplayStatus SetLinearVelocity(World& world, PhysicsSystem* physics, Entity entity, const glm::vec3& velocity)
	{
		auto* body = world.TryGet<RigidBodyComponent>(entity);
		if (physics == nullptr || body == nullptr)
		{
			return AE_GAMEPLAY_UNSUPPORTED;
		}
		if (body->body.IsValid())
		{
			physics->SetLinearVelocity(body->body, velocity);
		}
		else
		{
			// Body not baked yet (queued this frame, created next by FlushPendingBodies) - seed the
			// value creation itself applies.
			body->initialVelocity = velocity;
		}
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus GetLinearVelocity(World& world, PhysicsSystem* physics, Entity entity, glm::vec3& out)
	{
		const auto* body = world.TryGet<RigidBodyComponent>(entity);
		if (body == nullptr || (physics == nullptr && body->body.IsValid()))
		{
			return AE_GAMEPLAY_UNSUPPORTED;
		}
		// Mirrors the setter: before the body exists its velocity IS whatever was seeded.
		out = body->body.IsValid() ? physics->GetLinearVelocity(body->body) : body->initialVelocity;
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus AddForce(World& world, PhysicsSystem* physics, Entity entity, const glm::vec3& force)
	{
		auto* body = world.TryGet<RigidBodyComponent>(entity);
		if (physics == nullptr || body == nullptr)
		{
			return AE_GAMEPLAY_UNSUPPORTED;
		}
		if (!body->body.IsValid())
		{
			// A continuous per-step force has no persisted initial state to seed.
			WarnDeferredBodyCall(*body, entity.id, "AddForce");
			return AE_GAMEPLAY_NOT_READY;
		}
		physics->AddForce(body->body, force);
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus AddImpulse(World& world, PhysicsSystem* physics, Entity entity, const glm::vec3& impulse)
	{
		auto* body = world.TryGet<RigidBodyComponent>(entity);
		if (physics == nullptr || body == nullptr)
		{
			return AE_GAMEPLAY_UNSUPPORTED;
		}
		if (!body->body.IsValid())
		{
			// An impulse divides by a mass that is not resolved until the body is created.
			WarnDeferredBodyCall(*body, entity.id, "AddImpulse");
			return AE_GAMEPLAY_NOT_READY;
		}
		physics->AddImpulse(body->body, impulse);
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus Raycast(PhysicsSystem* physics, const glm::vec3& origin, const glm::vec3& direction, float maxDistance, RayHit& out)
	{
		out = {};
		if (!Finite(origin) || !Finite(direction) || !std::isfinite(maxDistance) || maxDistance <= 0.0f || glm::length(direction) < 0.001f)
		{
			return AE_GAMEPLAY_INVALID_ARGUMENT;
		}
		if (physics == nullptr)
		{
			return AE_GAMEPLAY_UNSUPPORTED;
		}
		const auto result = physics->CastRay(origin, direction, maxDistance);
		if (result.hit)
		{
			out.hit = true;
			out.entity = result.entity;
			out.distance = result.fraction * maxDistance;
			out.point = result.position;
			out.normal = result.normal;
		}
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus CharacterMove(World& world, Entity entity, const glm::vec3& direction, float speed)
	{
		auto* controller = world.TryGet<CharacterControllerComponent>(entity);
		if (controller == nullptr)
		{
			return AE_GAMEPLAY_UNSUPPORTED;
		}
		// Any vertical component is stripped by StepCharacters, which owns vertical velocity.
		controller->desiredVelocity = direction * speed;
		controller->velocityOverride = false;
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus CharacterJump(World& world, Entity entity, float speed)
	{
		auto* controller = world.TryGet<CharacterControllerComponent>(entity);
		if (controller == nullptr)
		{
			return AE_GAMEPLAY_UNSUPPORTED;
		}
		controller->pendingJumpSpeed = speed;
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus CharacterIsGrounded(World& world, Entity entity, bool& out)
	{
		const auto* controller = world.TryGet<CharacterControllerComponent>(entity);
		if (controller == nullptr)
		{
			return AE_GAMEPLAY_UNSUPPORTED;
		}
		out = controller->isGrounded;
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus SpawnRagdoll(World& world, Entity source, std::string_view skeletonPath, std::vector<Entity>& bones)
	{
		bones.clear();
		if (!Alive(world, source))
		{
			return AE_GAMEPLAY_INVALID_HANDLE;
		}
		// Read purely for its bind-pose skeleton, synchronously: a ragdoll spawn is a rare one-shot
		// event that needs none of the asynchronous model pipeline (GPU upload, draw-ready meshes).
		auto skeleton = assets::GltfAsset::LoadFromVfsPath(skeletonPath);
		if (!skeleton.has_value())
		{
			AE_WARN(LogCategory::App, "Ragdoll.Spawn: could not load skeleton '{}': {}", skeletonPath, skeleton.error());
			return AE_GAMEPLAY_INVALID_ARGUMENT;
		}
		if (!aether::SpawnRagdoll(world, source, *skeleton))
		{
			return AE_GAMEPLAY_INVALID_ARGUMENT;
		}
		// Read straight off the RagdollComponent SpawnRagdoll populated, so it cannot disagree with
		// what was actually created.
		if (const auto* ragdoll = world.TryGet<RagdollComponent>(source))
		{
			bones = ragdoll->bones;
		}
		return AE_GAMEPLAY_OK;
	}

	Animator FindAnimator(World& world, std::uint32_t id)
	{
		const Entity entity{id};
		if (auto* smc = world.TryGet<SkinnedMeshComponent>(entity))
		{
			return {entity, smc};
		}
		const auto* hierarchy = world.TryGet<HierarchyComponent>(entity);
		if (hierarchy != nullptr && !hierarchy->children.empty())
		{
			const Entity child = hierarchy->children.front();
			return {child, world.TryGet<SkinnedMeshComponent>(child)};
		}
		return {};
	}

	SkinnedMeshComponent* FindSmcOrSpawned(World& world, std::uint32_t id)
	{
		return FindAnimator(world, id).smc;
	}

	namespace
	{
		// Clips that are not the component's own pending external ones: the AnimationDatabase's on
		// the native engine, the host catalog's where no database exists (the browser).
		std::uint32_t BaseClipCount(const Animator& animator, const ClipCatalog* clips)
		{
#if !defined(AETHERCORE_WEB_RUNTIME)
			if (animator.smc->animDb != nullptr)
			{
				return animator.smc->animDb->GetClipCount();
			}
#endif
			return clips != nullptr ? clips->ClipCount(animator.entity) : 0;
		}

		std::string_view BaseClipName(const Animator& animator, const ClipCatalog* clips, std::uint32_t index)
		{
#if !defined(AETHERCORE_WEB_RUNTIME)
			if (animator.smc->animDb != nullptr)
			{
				return animator.smc->animDb->GetClipName(index);
			}
#endif
			return clips != nullptr ? clips->ClipName(animator.entity, index) : std::string_view{};
		}

		float BaseClipDuration(const Animator& animator, const ClipCatalog* clips, std::uint32_t index)
		{
#if !defined(AETHERCORE_WEB_RUNTIME)
			if (animator.smc->animDb != nullptr)
			{
				return animator.smc->animDb->GetClipDuration(index);
			}
#endif
			return clips != nullptr ? clips->ClipDuration(animator.entity, index) : 0.0f;
		}
	} // namespace

	std::uint32_t ClipCount(const Animator& animator, const ClipCatalog* clips)
	{
		return BaseClipCount(animator, clips) + static_cast<std::uint32_t>(animator.smc->pendingExternalAnims.size());
	}

	std::string_view ClipName(const Animator& animator, std::uint32_t index, const ClipCatalog* clips)
	{
		const std::uint32_t base = BaseClipCount(animator, clips);
		if (index < base)
		{
			return BaseClipName(animator, clips, index);
		}
		const auto& pending = animator.smc->pendingExternalAnims;
		return index - base < pending.size() ? std::string_view(pending[index - base].name) : std::string_view{};
	}

	float ClipDuration(const Animator& animator, std::uint32_t index, const ClipCatalog* clips)
	{
		const std::uint32_t base = BaseClipCount(animator, clips);
		if (index < base)
		{
			return BaseClipDuration(animator, clips, index);
		}
		const auto& pending = animator.smc->pendingExternalAnims;
		if (index - base >= pending.size())
		{
			return 0.0f;
		}
		float duration = 0.0f;
		for (const auto& channel: pending[index - base].channels)
		{
			if (!channel.times.empty())
			{
				duration = std::max(duration, channel.times.back());
			}
		}
		return duration;
	}

	std::int32_t FindClip(const Animator& animator, std::string_view name, const ClipCatalog* clips)
	{
		const std::uint32_t base = BaseClipCount(animator, clips);
		for (std::uint32_t i = 0; i < base; ++i)
		{
			if (BaseClipName(animator, clips, i) == name)
			{
				return static_cast<std::int32_t>(i);
			}
		}
		const auto& pending = animator.smc->pendingExternalAnims;
		for (std::uint32_t i = 0; i < pending.size(); ++i)
		{
			if (pending[i].name == name)
			{
				return static_cast<std::int32_t>(base + i);
			}
		}
		return -1;
	}

	void CrossFade(World& world, std::uint32_t id, std::uint32_t clip, float seconds)
	{
		ForEachAnimator(world, id, [clip, seconds](SkinnedMeshComponent& smc) { CrossFadeTo(smc, clip, seconds); });
	}

	AetherGameplayStatus ResolveClip(World& world, Entity entity, std::string_view name, std::int64_t index, std::uint32_t& out, const ClipCatalog* clips)
	{
		const auto animator = FindAnimator(world, entity.id);
		if (animator.smc == nullptr)
		{
			return AE_GAMEPLAY_UNSUPPORTED;
		}
		if (!name.empty())
		{
			const auto found = FindClip(animator, name, clips);
			if (found < 0)
			{
				return AE_GAMEPLAY_INVALID_ARGUMENT;
			}
			out = static_cast<std::uint32_t>(found);
			return AE_GAMEPLAY_OK;
		}
		if (index < 0 || index >= static_cast<std::int64_t>(ClipCount(animator, clips)))
		{
			return AE_GAMEPLAY_INVALID_ARGUMENT;
		}
		out = static_cast<std::uint32_t>(index);
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus PlayClip(World& world, Entity entity, std::string_view name, std::int64_t index, float fadeSeconds, const ClipCatalog* clips)
	{
		if (!std::isfinite(fadeSeconds) || fadeSeconds < 0.0f)
		{
			return AE_GAMEPLAY_INVALID_ARGUMENT;
		}
		std::uint32_t clip = 0;
		if (const auto status = ResolveClip(world, entity, name, index, clip, clips); status != AE_GAMEPLAY_OK)
		{
			return status;
		}
		CrossFade(world, entity.id, clip, fadeSeconds);
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus SetPlaybackSpeed(World& world, Entity entity, float speed)
	{
		if (!std::isfinite(speed))
		{
			return AE_GAMEPLAY_INVALID_ARGUMENT;
		}
		return ForEachAnimator(world, entity.id, [speed](SkinnedMeshComponent& smc) { smc.playbackSpeed = speed; }) != 0 ? AE_GAMEPLAY_OK : AE_GAMEPLAY_UNSUPPORTED;
	}

	AetherGameplayStatus GetAnimTime(World& world, Entity entity, float& out)
	{
		const auto* smc = FindSmcOrSpawned(world, entity.id);
		if (smc == nullptr)
		{
			return AE_GAMEPLAY_UNSUPPORTED;
		}
		out = smc->animTime;
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus GetCurrentClip(World& world, Entity entity, std::uint32_t& out)
	{
		const auto* smc = FindSmcOrSpawned(world, entity.id);
		if (smc == nullptr)
		{
			return AE_GAMEPLAY_UNSUPPORTED;
		}
		out = smc->clipIndex;
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus PlayLayer(World& world, Entity entity, std::int32_t layer, std::uint32_t clip, const LayerOptions& options, const ClipCatalog* clips)
	{
		if (layer < 0 || layer >= kMaxAnimationLayers || !(options.weight >= 0.0f && options.weight <= 1.0f) || !std::isfinite(options.fadeSeconds) || options.fadeSeconds < 0.0f || !std::isfinite(options.speed))
		{
			return AE_GAMEPLAY_INVALID_ARGUMENT;
		}
		std::vector<Animator> animators;
		if (auto* smc = world.TryGet<SkinnedMeshComponent>(entity))
		{
			animators.push_back({entity, smc});
		}
		if (const auto* hierarchy = world.TryGet<HierarchyComponent>(entity))
		{
			for (const Entity child: hierarchy->children)
			{
				if (auto* smc = world.TryGet<SkinnedMeshComponent>(child))
				{
					animators.push_back({child, smc});
				}
			}
		}
		if (animators.empty())
		{
			return AE_GAMEPLAY_UNSUPPORTED;
		}
		// Resolve the joint everywhere before changing anything.
		std::vector<std::shared_ptr<const NodeMask>> masks(animators.size());
		if (!options.joint.empty())
		{
			bool found = false;
			for (std::size_t i = 0; i < animators.size(); ++i)
			{
				const ClipSource source(*animators[i].smc, animators[i].entity, clips);
				if (source.NodeCount() == 0)
				{
					return AE_GAMEPLAY_NOT_READY;
				}
				if (const auto node = source.FindNode(options.joint))
				{
					masks[i] = SubtreeMask(source, *node);
					found = true;
				}
				else
				{
					masks[i] = std::make_shared<const NodeMask>(); // covers nothing: this mesh has no such joint
				}
			}
			if (!found)
			{
				return AE_GAMEPLAY_INVALID_ARGUMENT;
			}
		}
		for (std::size_t i = 0; i < animators.size(); ++i)
		{
			PlayAnimationLayer(*animators[i].smc,
			        {.clipIndex = clip,
			                .time = options.speed < 0.0f ? ClipDuration(animators[i], clip, clips) : 0.0f,
			                .weight = options.weight,
			                .speed = options.speed,
			                .layer = layer,
			                .looping = options.looping,
			                .mask = masks[i]},
			        options.fadeSeconds);
		}
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus StopLayer(World& world, Entity entity, std::int32_t layer, float fadeSeconds)
	{
		if (layer < 0 || layer >= kMaxAnimationLayers || !std::isfinite(fadeSeconds) || fadeSeconds < 0.0f)
		{
			return AE_GAMEPLAY_INVALID_ARGUMENT;
		}
		return ForEachAnimator(world, entity.id, [layer, fadeSeconds](SkinnedMeshComponent& smc) { StopAnimationLayer(smc, layer, fadeSeconds); }) != 0 ? AE_GAMEPLAY_OK : AE_GAMEPLAY_UNSUPPORTED;
	}

	AetherGameplayStatus SetLayerWeight(World& world, Entity entity, std::int32_t layer, float weight, float fadeSeconds)
	{
		if (layer < 0 || layer >= kMaxAnimationLayers || !(weight >= 0.0f && weight <= 1.0f) || !std::isfinite(fadeSeconds) || fadeSeconds < 0.0f)
		{
			return AE_GAMEPLAY_INVALID_ARGUMENT;
		}
		bool playing = false;
		const auto reached = ForEachAnimator(world, entity.id, [&](SkinnedMeshComponent& smc) { playing |= SetAnimationLayerWeight(smc, layer, weight, fadeSeconds); });
		return reached == 0 ? AE_GAMEPLAY_UNSUPPORTED : playing ? AE_GAMEPLAY_OK : AE_GAMEPLAY_NOT_READY;
	}

	AetherGameplayStatus GetLayerWeight(World& world, Entity entity, std::int32_t layer, float& out)
	{
		if (layer < 0 || layer >= kMaxAnimationLayers)
		{
			return AE_GAMEPLAY_INVALID_ARGUMENT;
		}
		const auto* smc = FindSmcOrSpawned(world, entity.id);
		if (smc == nullptr)
		{
			return AE_GAMEPLAY_UNSUPPORTED;
		}
		const auto* playing = FindAnimationLayer(*smc, layer);
		out = playing != nullptr ? playing->weight : 0.0f;
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus SetRootMotion(World& world, Entity entity, bool enabled)
	{
		if (!Alive(world, entity))
		{
			return AE_GAMEPLAY_INVALID_HANDLE;
		}
		auto* component = world.TryGet<RootMotionComponent>(entity);
		if (component == nullptr && enabled)
		{
			component = &world.Emplace<RootMotionComponent>(entity);
		}
		if (component != nullptr)
		{
			component->enabled = enabled;
			// Turning it on again keeps the movement, for scripts that do so every update.
			component->worldDelta = enabled ? component->worldDelta : glm::vec3{0.0f};
		}
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus GetRootMotionDelta(World& world, Entity entity, glm::vec3& out)
	{
		const auto* component = world.TryGet<RootMotionComponent>(entity);
		out = component != nullptr ? component->worldDelta : glm::vec3{0.0f};
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus AddAnimationEvent(World& world, Entity entity, std::string_view clip, float time, std::string_view name)
	{
		if (!Alive(world, entity))
		{
			return AE_GAMEPLAY_INVALID_HANDLE;
		}
		if (clip.empty() || name.empty() || !std::isfinite(time) || time < 0.0f)
		{
			return AE_GAMEPLAY_INVALID_ARGUMENT;
		}
		auto* component = world.TryGet<AnimationEventsComponent>(entity);
		if (component == nullptr)
		{
			component = &world.Emplace<AnimationEventsComponent>(entity);
		}
		component->events.push_back({.clip = std::string(clip), .time = time, .name = std::string(name)});
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus ClearAnimationEvents(World& world, Entity entity)
	{
		if (auto* component = world.TryGet<AnimationEventsComponent>(entity))
		{
			component->events.clear();
			component->fired.clear();
		}
		return AE_GAMEPLAY_OK;
	}

	const AnimationEventRecord* NextAnimationEvent(World& world, Entity entity)
	{
		const auto* component = world.TryGet<AnimationEventsComponent>(entity);
		return component != nullptr && !component->fired.empty() ? &component->fired.front() : nullptr;
	}

	void PopAnimationEvent(World& world, Entity entity)
	{
		if (auto* component = world.TryGet<AnimationEventsComponent>(entity); component != nullptr && !component->fired.empty())
		{
			component->fired.pop_front();
		}
	}

	AetherGameplayStatus SetGraphParameter(World& world, Entity entity, std::string_view name, float value)
	{
		auto* component = world.TryGet<AnimationGraphComponent>(entity);
		const auto* graph = component != nullptr ? ResolveAnimationGraph(*component) : nullptr;
		if (graph == nullptr)
		{
			return AE_GAMEPLAY_UNSUPPORTED;
		}
		const std::int32_t index = graph->FindParameter(name);
		if (index < 0 || !std::isfinite(value))
		{
			return AE_GAMEPLAY_INVALID_ARGUMENT;
		}
		const bool number = graph->parameters[static_cast<std::size_t>(index)].type == AnimationGraph::ParameterType::Number;
		component->parameters[static_cast<std::size_t>(index)] = number || value == 0.0f ? value : 1.0f;
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus GetGraphParameter(World& world, Entity entity, std::string_view name, float& out)
	{
		auto* component = world.TryGet<AnimationGraphComponent>(entity);
		const auto* graph = component != nullptr ? ResolveAnimationGraph(*component) : nullptr;
		if (graph == nullptr)
		{
			return AE_GAMEPLAY_UNSUPPORTED;
		}
		const std::int32_t index = graph->FindParameter(name);
		if (index < 0)
		{
			return AE_GAMEPLAY_INVALID_ARGUMENT;
		}
		out = component->parameters[static_cast<std::size_t>(index)];
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus GetGraphState(World& world, Entity entity, std::string_view& out)
	{
		auto* component = world.TryGet<AnimationGraphComponent>(entity);
		const auto* graph = component != nullptr ? ResolveAnimationGraph(*component) : nullptr;
		if (graph == nullptr || graph->states.empty())
		{
			return AE_GAMEPLAY_UNSUPPORTED;
		}
		out = graph->states[static_cast<std::size_t>(component->state >= 0 ? component->state : graph->entry)].name;
		return AE_GAMEPLAY_OK;
	}

	AetherGameplayStatus CopyGameplayBytes(const void* data, std::uint32_t length, AetherGameplayUtf8Buffer destination) noexcept
	{
		if (destination.required == nullptr || length == std::numeric_limits<std::uint32_t>::max() || (destination.data == nullptr && destination.capacity != 0) || (length != 0 && data == nullptr))
		{
			if (destination.data != nullptr && destination.capacity != 0)
			{
				destination.data[0] = '\0';
			}
			return AE_GAMEPLAY_INVALID_ARGUMENT;
		}
		*destination.required = length + 1;
		if (destination.capacity < *destination.required)
		{
			if (destination.data != nullptr && destination.capacity != 0)
			{
				destination.data[0] = '\0';
			}
			return AE_GAMEPLAY_BUFFER_TOO_SMALL;
		}
		if (length != 0)
		{
			std::memmove(destination.data, data, length);
		}
		destination.data[length] = '\0';
		return AE_GAMEPLAY_OK;
	}

	OperationResult ExecuteGameplay3DOperation(World& world, PhysicsSystem* physics, const AetherGameplayServiceRequest& request, AetherGameplayPropertyValue& value, AetherGameplayUtf8Buffer buffer, const ClipCatalog* clips)
	{
		const Entity entity{request.entity.id};
		const glm::vec3 vector{request.vector[0], request.vector[1], request.vector[2]};
		const std::string_view text(request.text.data != nullptr ? request.text.data : "", request.text.length);
		const std::string_view text2(request.text2.data != nullptr ? request.text2.data : "", request.text2.length);
		OperationResult result;
		const auto fail = [&result](AetherGameplayStatus status)
		{
			result.status = status;
			return result;
		};
		switch (request.operation)
		{
			case AE_GAMEPLAY_SERVICE_GET_VELOCITY_3D:
			{
				glm::vec3 velocity{};
				if (const auto status = GetLinearVelocity(world, physics, entity, velocity); status != AE_GAMEPLAY_OK)
				{
					return fail(status);
				}
				value.type = AE_GAMEPLAY_PROPERTY_VECTOR3;
				value.vector[0] = velocity.x;
				value.vector[1] = velocity.y;
				value.vector[2] = velocity.z;
				return result;
			}
			case AE_GAMEPLAY_SERVICE_SET_VELOCITY_3D:
				return fail(SetLinearVelocity(world, physics, entity, vector));
			case AE_GAMEPLAY_SERVICE_ADD_FORCE_3D:
				return fail(AddForce(world, physics, entity, vector));
			case AE_GAMEPLAY_SERVICE_ADD_IMPULSE_3D:
				return fail(AddImpulse(world, physics, entity, vector));
			case AE_GAMEPLAY_SERVICE_RAYCAST_3D:
			{
				float payload[7];
				static_assert(sizeof(payload) == AE_GAMEPLAY_RAYCAST_PAYLOAD_BYTES);
				if (request.text2.data == nullptr || request.text2.length != sizeof(payload))
				{
					return fail(AE_GAMEPLAY_INVALID_ARGUMENT);
				}
				std::memcpy(payload, request.text2.data, sizeof(payload));
				RayHit hit;
				if (const auto status = Raycast(physics, {payload[0], payload[1], payload[2]}, {payload[3], payload[4], payload[5]}, payload[6], hit); status != AE_GAMEPLAY_OK)
				{
					return fail(status);
				}
				const float normal[3] = {hit.normal.x, hit.normal.y, hit.normal.z};
				if (const auto status = CopyGameplayBytes(normal, sizeof(normal), buffer); status != AE_GAMEPLAY_OK)
				{
					return fail(status);
				}
				value.type = AE_GAMEPLAY_PROPERTY_VECTOR3;
				value.integer = hit.hit ? 1 : 0;
				value.vector[0] = hit.point.x;
				value.vector[1] = hit.point.y;
				value.vector[2] = hit.point.z;
				value.vector[3] = hit.distance;
				if (hit.hit && hit.entity != 0)
				{
					result.hasEntity = true;
					result.entity = Entity{hit.entity};
				}
				return result;
			}
			case AE_GAMEPLAY_SERVICE_CHARACTER_MOVE:
				return fail(CharacterMove(world, entity, vector, request.vector[3]));
			case AE_GAMEPLAY_SERVICE_CHARACTER_JUMP:
				if (request.vector[0] < 0.0f)
				{
					return fail(AE_GAMEPLAY_INVALID_ARGUMENT);
				}
				return fail(CharacterJump(world, entity, request.vector[0]));
			case AE_GAMEPLAY_SERVICE_CHARACTER_IS_GROUNDED:
			{
				bool grounded = false;
				if (const auto status = CharacterIsGrounded(world, entity, grounded); status != AE_GAMEPLAY_OK)
				{
					return fail(status);
				}
				value.type = AE_GAMEPLAY_PROPERTY_BOOL;
				value.integer = grounded ? 1 : 0;
				return result;
			}
			case AE_GAMEPLAY_SERVICE_SPAWN_RAGDOLL:
			{
				std::vector<Entity> bones;
				if (const auto status = SpawnRagdoll(world, entity, text, bones); status != AE_GAMEPLAY_OK)
				{
					return fail(status);
				}
				value.type = AE_GAMEPLAY_PROPERTY_ENTITY;
				value.integer = static_cast<std::int64_t>(bones.size());
				result.hasEntity = true;
				result.entity = entity;
				return result;
			}
			case AE_GAMEPLAY_SERVICE_SET_ANIMATION_CLIP:
				return fail(PlayClip(world, entity, text, request.integer, request.vector[0], clips));
			case AE_GAMEPLAY_SERVICE_SET_ANIMATION_SPEED:
				return fail(SetPlaybackSpeed(world, entity, request.vector[0]));
			case AE_GAMEPLAY_SERVICE_GET_ANIMATION_TIME:
			{
				float time = 0.0f;
				if (const auto status = GetAnimTime(world, entity, time); status != AE_GAMEPLAY_OK)
				{
					return fail(status);
				}
				value.type = AE_GAMEPLAY_PROPERTY_FLOAT;
				value.vector[0] = time;
				return result;
			}
			case AE_GAMEPLAY_SERVICE_FIND_ANIMATION_CLIP:
			{
				const auto animator = FindAnimator(world, entity.id);
				if (animator.smc == nullptr)
				{
					return fail(AE_GAMEPLAY_UNSUPPORTED);
				}
				const auto clip = text.empty() ? -1 : FindClip(animator, text, clips);
				if (clip < 0)
				{
					return fail(AE_GAMEPLAY_INVALID_ARGUMENT);
				}
				value.type = AE_GAMEPLAY_PROPERTY_INT;
				value.integer = clip;
				return result;
			}
			case AE_GAMEPLAY_SERVICE_GET_CURRENT_CLIP:
			{
				std::uint32_t clip = 0;
				if (const auto status = GetCurrentClip(world, entity, clip); status != AE_GAMEPLAY_OK)
				{
					return fail(status);
				}
				value.type = AE_GAMEPLAY_PROPERTY_INT;
				value.integer = clip;
				return result;
			}
			case AE_GAMEPLAY_SERVICE_PLAY_ANIMATION_LAYER:
			{
				std::uint32_t clip = 0;
				if (const auto status = ResolveClip(world, entity, text, -1, clip, clips); status != AE_GAMEPLAY_OK)
				{
					return fail(status);
				}
				return fail(PlayLayer(world, entity, AnimationLayerIndex(request.integer), clip, {.weight = vector.x, .fadeSeconds = vector.y, .speed = vector.z, .looping = request.vector[3] == 0.0f, .joint = text2}, clips));
			}
			case AE_GAMEPLAY_SERVICE_ANIMATION_LAYER:
			{
				const auto layer = AnimationLayerIndex(request.integer);
				auto status = vector.z == 0.0f   ? SetLayerWeight(world, entity, layer, vector.x, vector.y)
				              : vector.z == 1.0f ? StopLayer(world, entity, layer, vector.y)
				              : vector.z == 2.0f ? AE_GAMEPLAY_OK
				                                 : AE_GAMEPLAY_INVALID_ARGUMENT;
				float weight = 0.0f;
				if (status == AE_GAMEPLAY_OK)
				{
					status = GetLayerWeight(world, entity, layer, weight);
				}
				if (status == AE_GAMEPLAY_OK)
				{
					value.type = AE_GAMEPLAY_PROPERTY_FLOAT;
					value.vector[0] = weight;
				}
				return fail(status);
			}
			case AE_GAMEPLAY_SERVICE_ROOT_MOTION:
			{
				if (request.integer < -1 || request.integer > 1)
				{
					return fail(AE_GAMEPLAY_INVALID_ARGUMENT);
				}
				auto status = request.integer >= 0 ? SetRootMotion(world, entity, request.integer == 1) : AE_GAMEPLAY_OK;
				glm::vec3 delta{0.0f};
				if (status == AE_GAMEPLAY_OK)
				{
					status = GetRootMotionDelta(world, entity, delta);
				}
				if (status == AE_GAMEPLAY_OK)
				{
					value.type = AE_GAMEPLAY_PROPERTY_VECTOR3;
					value.vector[0] = delta.x;
					value.vector[1] = delta.y;
					value.vector[2] = delta.z;
				}
				return fail(status);
			}
			case AE_GAMEPLAY_SERVICE_ADD_ANIMATION_EVENT:
				return fail(text.empty() && text2.empty() ? ClearAnimationEvents(world, entity) : AddAnimationEvent(world, entity, text, vector.x, text2));
			case AE_GAMEPLAY_SERVICE_POP_ANIMATION_EVENT:
			{
				const auto* event = NextAnimationEvent(world, entity);
				if (event == nullptr)
				{
					return result;
				}
				// A caller whose buffer is too small asks again, so the event has to wait.
				if (const auto status = CopyGameplayBytes(event->name.data(), static_cast<std::uint32_t>(event->name.size()), buffer); status != AE_GAMEPLAY_OK)
				{
					return fail(status);
				}
				value.type = AE_GAMEPLAY_PROPERTY_STRING;
				value.integer = event->clipIndex;
				value.vector[0] = event->time;
				PopAnimationEvent(world, entity);
				return result;
			}
			case AE_GAMEPLAY_SERVICE_ANIMATION_GRAPH:
			{
				if (request.integer >= 3 && request.integer <= 7)
				{
					auto* timeline = world.TryGet<TimelineComponent>(entity);
					if (timeline == nullptr)
					{
						return fail(AE_GAMEPLAY_UNSUPPORTED);
					}
					switch (request.integer)
					{
						case 3:
							PlayTimeline(*timeline);
							break;
						case 4:
							StopTimeline(*timeline);
							break;
						case 5:
							SeekTimeline(*timeline, vector.x);
							break;
						case 6:
							timeline->speed = vector.x;
							break;
						default:
							break;
					}
					value.type = AE_GAMEPLAY_PROPERTY_VECTOR3;
					value.vector[0] = timeline->time;
					value.vector[1] = timeline->speed;
					value.vector[2] = timeline->playing ? 1.0f : 0.0f;
					return result;
				}
				if (request.integer == 2)
				{
					std::string_view name;
					auto status = GetGraphState(world, entity, name);
					if (status == AE_GAMEPLAY_OK)
					{
						status = CopyGameplayBytes(name.data(), static_cast<std::uint32_t>(name.size()), buffer);
					}
					if (status == AE_GAMEPLAY_OK)
					{
						value.type = AE_GAMEPLAY_PROPERTY_STRING;
					}
					return fail(status);
				}
				auto status = request.integer == 1   ? SetGraphParameter(world, entity, text, vector.x)
				              : request.integer == 0 ? AE_GAMEPLAY_OK
				                                     : AE_GAMEPLAY_INVALID_ARGUMENT;
				if (status == AE_GAMEPLAY_OK)
				{
					status = GetGraphParameter(world, entity, text, value.vector[0]);
				}
				if (status == AE_GAMEPLAY_OK)
				{
					value.type = AE_GAMEPLAY_PROPERTY_FLOAT;
				}
				return fail(status);
			}
			default:
				return fail(AE_GAMEPLAY_UNSUPPORTED);
		}
	}
} // namespace aether::scripting::gameplay3d
