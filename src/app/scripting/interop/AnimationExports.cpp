#include "scripting/interop/InteropCommon.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "scripting/Gameplay3D.hpp"
#include "assets/ExternalAnimation.hpp"
#include "io/FileSystem.hpp"
#if !defined(AETHERCORE_WEB_RUNTIME)
#	include "BinaryFormats.hpp"
#	include "IEngineRuntime.hpp"
#	include "animation/AnimationCompiler.hpp"
#	include "animation/AnimationDatabase.hpp"
#	include "rendering/RagdollSkinDrive.hpp"
#	include "utils/BinaryReader.hpp"
#endif
#include "animation/AnimationSystem.hpp"
#include "animation/PoseOverrides.hpp"
#include "animation/RootMotion.hpp"
#include "assets/GltfAsset.hpp"
#include "scene/Components.hpp"
#include "scene/World.hpp"
#include "utils/Logger.hpp"

using namespace aether::app::scripting;
using namespace aether::app::scripting::interop;

namespace
{
	using aether::scripting::gameplay3d::FindSmcOrSpawned;
	using aether::scripting::gameplay3d::ForEachSpawnedSmc;

	std::int32_t AddAnimationImpl(aether::World& world, std::uint32_t id, const char* path, bool lockRoot)
	{
		const auto animator = aether::scripting::gameplay3d::FindAnimator(world, id);
		if (!animator.smc) return -1;
		auto data = aether::io::FileSystem::ReadFile(std::string(path ? path : ""));
		if (!data) return -1;
		auto animation = aether::assets::ParseExternalAnimation(*data);
		if (!animation)
		{
			AE_WARN(aether::LogCategory::Animation, "add_animation: invalid animation file: {}", path ? path : "");
			return -1;
		}
		animation->rootLocked = lockRoot;
#if !defined(AETHERCORE_WEB_RUNTIME)
		if (const auto* db = animator.smc->animDb; db && db->GetSkinCount())
		{
			const auto& joints = db->GetSkinJoints();
			aether::assets::RemapExternalAnimation(*animation, std::span(joints.data(), db->GetSkinJointCount(0)), [db](auto node) { return db->GetNodeName(node); }, db->BuildHumanoidRig());
		}
#else
		if (const auto* catalog = ActiveContext().clips) catalog->Remap(animator.entity, *animation);
#endif
		const auto index = aether::scripting::gameplay3d::ClipCount(animator, ActiveContext().clips);
		animator.smc->pendingExternalAnims.push_back(std::move(*animation));
		return static_cast<std::int32_t>(index);
	}
} // namespace

AE_SCRIPT_API std::int32_t aether_anim_add(std::uint32_t id, const char* animPath, std::int32_t lockRoot)
{ return SafeExport([&] -> std::int32_t { return AddAnimationImpl(ActiveWorld(), id, animPath, lockRoot != 0); }); }

AE_SCRIPT_API std::int32_t aether_anim_load_external(std::uint32_t id, const char* animPath)
{ return SafeExport([&] -> std::int32_t { return AddAnimationImpl(ActiveWorld(), id, animPath, false); }); }

AE_SCRIPT_API void aether_anim_compile(std::uint32_t id)
{
	SafeExport([&] -> void
	{
	auto& ctx = ActiveContext();
	auto& world = ActiveWorld();
	if (FindSmcOrSpawned(world, id) == nullptr)
	{
		AE_WARN(aether::LogCategory::Animation, "compile_animations: entity {} has no SkinnedMeshComponent", id);
		return;
	}

#if defined(AETHERCORE_WEB_RUNTIME)
	if (ctx.clips) ctx.clips->Compile(world, aether::Entity{id});
#else
	// AppendAnimations reallocates GPU animation buffers the render thread reads.
	if (ctx.engineRuntime != nullptr)
	{
		ctx.engineRuntime->RunExclusive(aether::QuiesceMode::Drain, [&world, id]() { aether::CompileAnimations(world, id); });
	}
	else
	{
		aether::CompileAnimations(world, id);
	}
#endif
	});
}

AE_SCRIPT_API void aether_anim_clear_pending(std::uint32_t id)
{
	SafeExport([&] -> void
	{
	auto& w = ActiveWorld();
	const auto clearFn = [](aether::SkinnedMeshComponent& smc)
	{
		smc.pendingExternalAnims.clear();
	};
	if (auto* smc = w.TryGet<aether::SkinnedMeshComponent>(aether::Entity{id}))
	{
		clearFn(*smc);
	}
	ForEachSpawnedSmc(w, id, clearFn);
	});
}

AE_SCRIPT_API void aether_anim_set_clip(std::uint32_t id, std::int32_t clipIndex)
{
	SafeExport([&] -> void
	{
	if (clipIndex < 0)
	{
		return;
	}
	aether::scripting::gameplay3d::CrossFade(ActiveWorld(), id, static_cast<std::uint32_t>(clipIndex), 0.0f);
	});
}

AE_SCRIPT_API std::int32_t aether_anim_get_current(std::uint32_t id)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto* smc = FindSmcOrSpawned(ActiveWorld(), id);
	return smc != nullptr ? static_cast<std::int32_t>(smc->clipIndex) : -1;
	});
}

AE_SCRIPT_API void aether_anim_set_playback_speed(std::uint32_t id, float speed)
{
	SafeExport([&] -> void
	{
	aether::scripting::gameplay3d::ForEachAnimator(ActiveWorld(), id, [speed](aether::SkinnedMeshComponent& smc) { smc.playbackSpeed = speed; });
	});
}

AE_SCRIPT_API float aether_anim_get_playback_speed(std::uint32_t id)
{
	return SafeExport([&] -> float
	{
	const auto* smc = FindSmcOrSpawned(ActiveWorld(), id);
	return smc != nullptr ? smc->playbackSpeed : 0.0f;
	});
}

AE_SCRIPT_API void aether_anim_set_time(std::uint32_t id, float t)
{
	SafeExport([&] -> void
	{
	auto& w = ActiveWorld();
	if (auto* smc = w.TryGet<aether::SkinnedMeshComponent>(aether::Entity{id}))
	{
		smc->animTime = t;
	}
	ForEachSpawnedSmc(w, id, [t](aether::SkinnedMeshComponent& smc) { smc.animTime = t; });
	});
}

AE_SCRIPT_API float aether_anim_get_time(std::uint32_t id)
{
	return SafeExport([&] -> float
	{
	const auto* smc = FindSmcOrSpawned(ActiveWorld(), id);
	return smc != nullptr ? smc->animTime : 0.0f;
	});
}

AE_SCRIPT_API std::int32_t aether_anim_get_count(std::uint32_t id)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto animator = aether::scripting::gameplay3d::FindAnimator(ActiveWorld(), id);
	return animator.smc != nullptr ? static_cast<std::int32_t>(aether::scripting::gameplay3d::ClipCount(animator, ActiveContext().clips)) : 0;
	});
}

AE_SCRIPT_API std::int32_t aether_anim_get_name(std::uint32_t id, std::int32_t index, char* buf, std::int32_t bufLen)
{
	return SafeExport([&] -> std::int32_t
	{
	if (buf == nullptr || bufLen <= 0 || index < 0)
	{
		return 0;
	}
	const auto animator = aether::scripting::gameplay3d::FindAnimator(ActiveWorld(), id);
	if (animator.smc == nullptr)
	{
		return 0;
	}
	const std::string_view name = aether::scripting::gameplay3d::ClipName(animator, static_cast<std::uint32_t>(index), ActiveContext().clips);
	if (name.empty())
	{
		return 0;
	}

	const auto n = static_cast<std::int32_t>(name.size());
	const std::int32_t copy = n < bufLen - 1 ? n : bufLen - 1;
	std::memcpy(buf, name.data(), static_cast<size_t>(copy));
	buf[copy] = '\0';
	return copy;
	});
}

AE_SCRIPT_API float aether_anim_get_duration(std::uint32_t id)
{
	return SafeExport([&] -> float
	{
	const auto animator = aether::scripting::gameplay3d::FindAnimator(ActiveWorld(), id);
	return animator.smc != nullptr ? aether::scripting::gameplay3d::ClipDuration(animator, animator.smc->clipIndex, ActiveContext().clips) : 0.0f;
	});
}

AE_SCRIPT_API std::int32_t aether_anim_find(std::uint32_t id, const char* name)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto animator = aether::scripting::gameplay3d::FindAnimator(ActiveWorld(), id);
	if (animator.smc == nullptr || name == nullptr)
	{
		return -1;
	}
	return aether::scripting::gameplay3d::FindClip(animator, name, ActiveContext().clips);
	});
}

AE_SCRIPT_API std::int32_t aether_anim_get_entities_with_animator(std::uint32_t* buf, std::int32_t cap)
{
	return SafeExport([&] -> std::int32_t
	{
	if (buf == nullptr || cap <= 0)
	{
		return 0;
	}
	std::int32_t n = 0;
	for (const auto enttE: ActiveWorld().View<aether::SkinnedMeshComponent>())
	{
		if (n >= cap)
		{
			break;
		}
		buf[n++] = aether::World::FromEntt(enttE).id;
	}
	return n;
	});
}

AE_SCRIPT_API void aether_anim_crossfade(std::uint32_t id, std::int32_t clipIndex, float seconds)
{
	SafeExport([&] -> void
	{
	if (clipIndex < 0)
	{
		return;
	}
	aether::scripting::gameplay3d::CrossFade(ActiveWorld(), id, static_cast<std::uint32_t>(clipIndex), seconds);
	});
}

AE_SCRIPT_API void aether_anim_set_layer_clip(std::uint32_t id, std::int32_t clipIndex)
{
	SafeExport([&] -> void
	{
	namespace g3d = aether::scripting::gameplay3d;
	if (clipIndex < 0)
	{
		g3d::StopLayer(ActiveWorld(), aether::Entity{id}, 0, 0.0f);
		return;
	}
	const auto* smc = FindSmcOrSpawned(ActiveWorld(), id);
	g3d::PlayLayer(ActiveWorld(), aether::Entity{id}, 0, static_cast<std::uint32_t>(clipIndex), {.speed = smc != nullptr ? smc->playbackSpeed : 1.0f}, ActiveContext().clips);
	});
}

AE_SCRIPT_API std::int32_t aether_anim_play_layer(std::uint32_t id, std::int32_t layer, std::int32_t clipIndex, float weight, float fadeSeconds, const char* joint, std::int32_t looping, float speed)
{
	return SafeExport([&] -> std::int32_t
	{
	if (clipIndex < 0)
	{
		return 0;
	}
	const aether::scripting::gameplay3d::LayerOptions options{.weight = weight, .fadeSeconds = fadeSeconds, .speed = speed, .looping = looping != 0, .joint = joint != nullptr ? joint : ""};
	return aether::scripting::gameplay3d::PlayLayer(ActiveWorld(), aether::Entity{id}, layer, static_cast<std::uint32_t>(clipIndex), options, ActiveContext().clips) == AE_GAMEPLAY_OK ? 1 : 0;
	});
}

AE_SCRIPT_API std::int32_t aether_anim_stop_layer(std::uint32_t id, std::int32_t layer, float fadeSeconds)
{
	return SafeExport([&] -> std::int32_t { return aether::scripting::gameplay3d::StopLayer(ActiveWorld(), aether::Entity{id}, layer, fadeSeconds) == AE_GAMEPLAY_OK ? 1 : 0; });
}

AE_SCRIPT_API std::int32_t aether_anim_set_layer_weight(std::uint32_t id, std::int32_t layer, float weight, float fadeSeconds)
{
	return SafeExport([&] -> std::int32_t { return aether::scripting::gameplay3d::SetLayerWeight(ActiveWorld(), aether::Entity{id}, layer, weight, fadeSeconds) == AE_GAMEPLAY_OK ? 1 : 0; });
}

AE_SCRIPT_API float aether_anim_get_layer_weight(std::uint32_t id, std::int32_t layer)
{
	return SafeExport([&] -> float
	{
	float weight = 0.0f;
	(void) aether::scripting::gameplay3d::GetLayerWeight(ActiveWorld(), aether::Entity{id}, layer, weight);
	return weight;
	});
}

AE_SCRIPT_API std::int32_t aether_anim_add_event(std::uint32_t id, const char* clip, float time, const char* name)
{
	return SafeExport([&] -> std::int32_t
	{
	return aether::scripting::gameplay3d::AddAnimationEvent(ActiveWorld(), aether::Entity{id}, clip != nullptr ? clip : "", time, name != nullptr ? name : "") == AE_GAMEPLAY_OK ? 1 : 0;
	});
}

AE_SCRIPT_API void aether_anim_clear_events(std::uint32_t id)
{
	SafeExport([&] -> void { (void) aether::scripting::gameplay3d::ClearAnimationEvents(ActiveWorld(), aether::Entity{id}); });
}

// Returns the event name's length, or -1 when none is waiting. The event is taken only when the
// whole name fits, so a caller can ask again with a larger buffer.
AE_SCRIPT_API std::int32_t aether_anim_pop_event(std::uint32_t id, char* name, std::int32_t capacity, std::int32_t* clipIndex, float* time)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto* event = aether::scripting::gameplay3d::NextAnimationEvent(ActiveWorld(), aether::Entity{id});
	if (event == nullptr)
	{
		return -1;
	}
	const auto length = static_cast<std::int32_t>(event->name.size());
	if (name != nullptr && length <= capacity)
	{
		std::memcpy(name, event->name.data(), event->name.size());
		if (clipIndex != nullptr)
		{
			*clipIndex = static_cast<std::int32_t>(event->clipIndex);
		}
		if (time != nullptr)
		{
			*time = event->time;
		}
		aether::scripting::gameplay3d::PopAnimationEvent(ActiveWorld(), aether::Entity{id});
	}
	return length;
	});
}

AE_SCRIPT_API void aether_anim_set_joint_offset(std::uint32_t id, const char* jointName, Vec4 rotation)
{
	SafeExport([&] -> void
	{
	if (jointName == nullptr)
	{
		return;
	}
#if defined(AETHERCORE_WEB_RUNTIME)
	auto& w = ActiveWorld();
	const glm::quat q = glm::normalize(glm::quat(rotation.w, rotation.x, rotation.y, rotation.z));
	const bool identity = std::abs(q.w) > 0.999999f;
	const auto apply = [&](aether::Entity entity)
	{
		auto* smc = w.TryGet<aether::SkinnedMeshComponent>(entity);
		const auto* catalog = ActiveContext().clips;
		if (!smc || !catalog) { return; }
		const auto node = catalog->FindNode(entity, jointName);
		if (!node) { return; }
		auto& offsets = smc->jointOffsets;
		const auto it = std::ranges::find(offsets, *node, &aether::JointRotationOffset::node);
		if (identity) { if (it != offsets.end()) { offsets.erase(it); } }
		else if (it != offsets.end()) { it->rotation = q; }
		else { offsets.push_back({.node = *node, .rotation = q}); }
	};
	apply(aether::Entity{id});
	if (const auto* hierarchy = w.TryGet<aether::HierarchyComponent>(aether::Entity{id}))
	{
		for (const auto child: hierarchy->children) { apply(child); }
	}
#else
	auto& w = ActiveWorld();
	// Interop Vec4 is xyzw; glm::quat's constructor takes w first.
	const glm::quat q = glm::normalize(glm::quat(rotation.w, rotation.x, rotation.y, rotation.z));
	const bool identity = std::abs(q.w) > 0.999999f;
	const auto apply = [&](aether::SkinnedMeshComponent& smc)
	{
		if (smc.animDb == nullptr || !smc.animDb->IsAlive() || !smc.animDb->IsValid())
		{
			return;
		}
		const std::optional<std::uint32_t> node = aether::FindNodeIndexByName(smc.animDb->GetNodeNames(), jointName);
		if (!node.has_value())
		{
			return;
		}
		auto& offsets = smc.jointOffsets;
		const auto it = std::ranges::find(offsets, *node, &aether::JointRotationOffset::node);
		if (identity)
		{
			if (it != offsets.end())
			{
				offsets.erase(it);
			}
		}
		else if (it != offsets.end())
		{
			it->rotation = q;
		}
		else
		{
			offsets.push_back({.node = *node, .rotation = q});
		}
	};
	if (auto* smc = w.TryGet<aether::SkinnedMeshComponent>(aether::Entity{id}))
	{
		apply(*smc);
	}
	ForEachSpawnedSmc(w, id, apply);
#endif
	});
}

AE_SCRIPT_API std::int32_t aether_anim_find_joint(std::uint32_t id, const char* name)
{
	return SafeExport([&] -> std::int32_t
	{
		if (!name) { return -1; }
		const auto animator = aether::scripting::gameplay3d::FindAnimator(ActiveWorld(), id);
		if (!animator.smc) { return -1; }
#if defined(AETHERCORE_WEB_RUNTIME)
		const auto* catalog = ActiveContext().clips;
		const auto node = catalog ? catalog->FindNode(animator.entity, name) : std::nullopt;
#else
		const auto* db = animator.smc->animDb;
		const auto node = db && db->IsAlive() ? aether::FindNodeIndexByName(db->GetNodeNames(), name) : std::nullopt;
#endif
		return node ? static_cast<std::int32_t>(*node) : -1;
	});
}

AE_SCRIPT_API std::int32_t aether_anim_set_morph_weight(std::uint32_t id, const char* name, float weight)
{
	return SafeExport([&] -> std::int32_t
	{
		if (!name || !std::isfinite(weight))
		{
			return 0;
		}
		auto& world = ActiveWorld();
		const auto equals = [&](std::string_view candidate)
		{
			candidate = aether::assets::SharedExpressionName(candidate);
			const std::string_view requested = aether::assets::SharedExpressionName(name);
			return candidate.size() == requested.size() &&
			       std::ranges::equal(candidate, requested, [](char left, char right)
			       {
				       return std::tolower(static_cast<unsigned char>(left)) == std::tolower(static_cast<unsigned char>(right));
			       });
		};
		std::int32_t reached = 0;
		const auto apply = [&](aether::Entity entity)
		{
			auto* morph = world.TryGet<aether::MorphTargetComponent>(entity);
			if (!morph)
			{
				return;
			}
			for (std::size_t target = 0; target < morph->targetNames.size() && target < morph->weights.size(); ++target)
			{
				if (equals(morph->targetNames[target]))
				{
					morph->weights[target] = weight;
					++reached;
					return;
				}
			}
			for (const auto& expression: morph->expressions)
			{
				if (!equals(expression.name) && !equals(expression.presetName))
				{
					continue;
				}
				for (const auto& binding: expression.bindings)
				{
					if (binding.targetIndex < morph->weights.size())
					{
						morph->weights[binding.targetIndex] = weight * binding.weight;
					}
				}
				++reached;
				return;
			}
		};
		apply(aether::Entity{id});
		if (const auto* hierarchy = world.TryGet<aether::HierarchyComponent>(aether::Entity{id}))
		{
			for (const auto child: hierarchy->children)
			{
				apply(child);
			}
		}
		return reached;
	});
}

AE_SCRIPT_API std::int32_t aether_anim_sample_pose(std::uint32_t id, glm::mat4* buffer, std::int32_t capacity, float advanceSeconds)
{
	return SafeExport([&] -> std::int32_t
	{
		if (capacity < 0 || capacity > 4096 || (capacity > 0 && !buffer) || !std::isfinite(advanceSeconds) || advanceSeconds < 0 || advanceSeconds > 1) { return 0; }
		const auto animator = aether::scripting::gameplay3d::FindAnimator(ActiveWorld(), id);
		if (!animator.smc) { return 0; }
		const auto& skin = *animator.smc;
		aether::SkinnedMeshComponent state;
		state.clipIndex = skin.clipIndex;
		state.animTime = skin.animTime;
		state.playbackSpeed = skin.playbackSpeed;
		state.looping = skin.looping;
		state.blends = skin.blends;
		state.jointOffsets = skin.jointOffsets;
		state.timelineOffsets = skin.timelineOffsets;
		const aether::ClipSource source(skin, animator.entity, ActiveContext().clips);
		aether::AdvanceAnimation(state, advanceSeconds, [&source](std::uint32_t clip) { return source.Duration(clip); });
		if (const auto* rootMotion = ActiveWorld().TryGet<aether::RootMotionComponent>(aether::Entity{id}); rootMotion != nullptr && rootMotion->enabled)
		{
			state.rootOffset = aether::RootMotionOffset(source, state);
		}
#if defined(AETHERCORE_WEB_RUNTIME)
		const auto* catalog = ActiveContext().clips;
		if (!catalog) { return 0; }
		auto pose = catalog->SampleNodeWorld(animator.entity, state);
#else
		const auto* db = animator.smc->animDb;
		if (!db || !db->IsAlive()) { return 0; }
		auto pose = db->SampleNodeWorld(state);
#endif
		if (!pose || pose->size() > 4096) { return 0; }
		if (capacity >= static_cast<std::int32_t>(pose->size()))
		{
			std::copy(pose->begin(), pose->end(), buffer);
		}
		return static_cast<std::int32_t>(pose->size());
	});
}

AE_SCRIPT_API std::int32_t aether_anim_set_pose_overrides(std::uint32_t id, const aether::JointPoseOverride* corrections, std::int32_t count)
{
	return SafeExport([&] -> std::int32_t
	{
		static_assert(sizeof(aether::JointPoseOverride) == 68);
		static_assert(offsetof(aether::JointPoseOverride, transform) == 4);
		if (count < 0 || count > 128 || (count > 0 && !corrections)) { return 0; }
		auto& world = ActiveWorld();
		std::vector<std::pair<aether::Entity, aether::SkinnedMeshComponent*>> targets;
		const auto gather = [&](aether::Entity entity)
		{
			if (auto* skin = world.TryGet<aether::SkinnedMeshComponent>(entity)) { targets.emplace_back(entity, skin); }
		};
		const aether::Entity root{id};
		const auto* hierarchy = world.TryGet<aether::HierarchyComponent>(root);
		targets.reserve(hierarchy ? hierarchy->children.size() + 1 : 1);
		gather(root);
		if (hierarchy)
		{
			for (const auto child: hierarchy->children) { gather(child); }
		}
		if (targets.empty()) { return 0; }
		// Validate all destinations before replacing any pose.
		std::size_t minimumNodes = 4096;
		for (const auto& [entity, skin]: targets)
		{
#if defined(AETHERCORE_WEB_RUNTIME)
			const auto* catalog = ActiveContext().clips;
			const std::uint32_t nodes = catalog ? catalog->NodeCount(entity) : 0;
#else
			const auto* db = skin->animDb;
			const std::uint32_t nodes = db && db->IsAlive() ? db->GetNodeCount() : 0;
#endif
			minimumNodes = std::min(minimumNodes, static_cast<std::size_t>(nodes));
		}
		if (!aether::ValidateJointPoseOverrides(std::span(corrections, static_cast<std::size_t>(count)), minimumNodes)) { return 0; }
		for (const auto& [entity, skin]: targets)
		{
			if (count == 0) { skin->jointPoseOverrides.clear(); }
			else
			{
				skin->jointPoseOverrides.assign(corrections, corrections + count);
				for (auto& correction: skin->jointPoseOverrides)
				{
					correction.transform = aether::CanonicalAffinePoseMatrix(correction.transform);
				}
			}
		}
		return 1;
	});
}

AE_SCRIPT_API std::int32_t aether_anim_get_model_to_world(std::uint32_t id, glm::mat4* matrix)
{
	return SafeExport([&] -> std::int32_t
	{
		if (!matrix) { return 0; }
		const auto animator = aether::scripting::gameplay3d::FindAnimator(ActiveWorld(), id);
		const auto* transform = ActiveWorld().TryGet<aether::TransformComponent>(animator.entity);
		if (!animator.smc || !transform) { return 0; }
		*matrix = transform->localToWorld;
		return 1;
	});
}

AE_SCRIPT_API void aether_anim_set_root_motion_enabled(std::uint32_t id, std::int32_t enabled)
{
	SafeExport([&] -> void
	{
	(void) aether::scripting::gameplay3d::SetRootMotion(ActiveWorld(), aether::Entity{id}, enabled != 0);
	});
}

AE_SCRIPT_API std::int32_t aether_anim_get_root_motion_enabled(std::uint32_t id)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto* rmComp = ActiveWorld().TryGet<aether::RootMotionComponent>(aether::Entity{id});
	return rmComp != nullptr && rmComp->enabled ? 1 : 0;
	});
}

AE_SCRIPT_API Vec3 aether_anim_get_root_motion_delta(std::uint32_t id)
{
	return SafeExport([&] -> Vec3
	{
	glm::vec3 delta{0.0f};
	(void) aether::scripting::gameplay3d::GetRootMotionDelta(ActiveWorld(), aether::Entity{id}, delta);
	return FromGlm(delta);
	});
}

AE_SCRIPT_API std::int32_t aether_anim_set_graph_parameter(std::uint32_t id, const char* name, float value)
{
	return SafeExport([&] -> std::int32_t { return aether::scripting::gameplay3d::SetGraphParameter(ActiveWorld(), aether::Entity{id}, name != nullptr ? name : "", value) == AE_GAMEPLAY_OK ? 1 : 0; });
}

AE_SCRIPT_API float aether_anim_get_graph_parameter(std::uint32_t id, const char* name)
{
	return SafeExport([&] -> float
	{
	float value = 0.0f;
	(void) aether::scripting::gameplay3d::GetGraphParameter(ActiveWorld(), aether::Entity{id}, name != nullptr ? name : "", value);
	return value;
	});
}

// Returns the whole length of the name, of which at most `capacity` bytes are written.
AE_SCRIPT_API std::int32_t aether_anim_get_graph_state(std::uint32_t id, char* buffer, std::int32_t capacity)
{
	return SafeExport([&] -> std::int32_t
	{
	std::string_view name;
	(void) aether::scripting::gameplay3d::GetGraphState(ActiveWorld(), aether::Entity{id}, name);
	if (buffer != nullptr && capacity > 0)
	{
		std::memcpy(buffer, name.data(), std::min(name.size(), static_cast<std::size_t>(capacity)));
	}
	return static_cast<std::int32_t>(name.size());
	});
}
