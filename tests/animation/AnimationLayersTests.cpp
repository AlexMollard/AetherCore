#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "animation/AnimationSystem.hpp"
#include "animation/ClipCatalog.hpp"
#include "animation/Timeline.hpp"
#include "assets/AnimationStatePose.hpp"
#include "assets/GltfAsset.hpp"
#include "scene/Components.hpp"
#include "scene/TimelineTargets.hpp"
#include "scene/World.hpp"
#include "scripting/Gameplay3D.hpp"
#include "systems/TimelineSystem.hpp"

using namespace aether;
namespace g3d = aether::scripting::gameplay3d;

namespace
{
	enum Node : std::uint32_t
	{
		kArmature,
		kHips,
		kSpine,
		kLeg,
	};

	enum Clip : std::uint32_t
	{
		kWalk,
		kIdle,
		kWave,
	};

	assets::GltfAnimationChannel Move(std::uint32_t node, std::vector<float> times, std::vector<glm::vec4> values)
	{
		return {.nodeIndex = node, .path = assets::GltfAnimationPath::Translation, .times = std::move(times), .values = std::move(values)};
	}

	// Laid out like a Blender export: the armature turns Z-up centimetres into Y-up metres, so a
	// hips move of -100 along Y is one metre along the model's +Z.
	assets::GltfAsset Character()
	{
		assets::GltfAsset asset;
		asset.nodes.resize(4);
		asset.nodes[kArmature].name = "Armature";
		asset.nodes[kArmature].rotation = glm::angleAxis(glm::radians(-90.0f), glm::vec3{1, 0, 0});
		asset.nodes[kArmature].scale = glm::vec3{0.01f};
		asset.nodes[kHips] = {.name = "Hips", .parentIndex = kArmature};
		asset.nodes[kSpine] = {.name = "Spine", .parentIndex = kHips};
		asset.nodes[kLeg] = {.name = "Leg", .parentIndex = kHips};
		asset.nodes[kArmature].parentIndex = -1;
		asset.animations = {
			{.name = "Walk", .channels = {Move(kHips, {0, .5f, 1}, {{0, 0, 100, 0}, {0, -40, 110, 0}, {0, -100, 100, 0}})}},
			{.name = "Idle", .channels = {Move(kHips, {0, 1, 2}, {{0, 0, 90, 0}, {20, 0, 90, 0}, {0, 0, 90, 0}})}},
			{.name = "Wave", .channels = {Move(kSpine, {0, 1}, {{500, 0, 0, 0}, {500, 0, 0, 0}}), Move(kLeg, {0, 1}, {{500, 0, 0, 0}, {500, 0, 0, 0}})}},
		};
		return asset;
	}

	struct Catalog final : ClipCatalog
	{
		assets::GltfAsset asset = Character();

		std::uint32_t ClipCount(Entity) const override { return static_cast<std::uint32_t>(asset.animations.size()); }
		std::string_view ClipName(Entity, std::uint32_t index) const override { return index < asset.animations.size() ? std::string_view(asset.animations[index].name) : std::string_view{}; }
		float ClipDuration(Entity, std::uint32_t index) const override { return index < asset.animations.size() ? asset.animations[index].channels[0].times.back() : 0.0f; }
		std::optional<std::uint32_t> FindNode(Entity, std::string_view name) const override
		{
			const auto found = std::ranges::find(asset.nodes, name, &assets::GltfNode::name);
			return found != asset.nodes.end() ? std::optional(static_cast<std::uint32_t>(found - asset.nodes.begin())) : std::nullopt;
		}
		std::uint32_t NodeCount(Entity) const override { return static_cast<std::uint32_t>(asset.nodes.size()); }
		const assets::GltfAsset* Model(Entity) const override { return &asset; }
		void Remap(Entity, assets::GltfAnimation&) const override {}
		void Compile(World&, Entity) const override {}
	};

	struct Scene
	{
		Catalog catalog;
		World world;
		AnimationSystem system;
		Entity actor;

		explicit Scene(std::uint32_t clip = kWalk)
		{
			system.SetClipCatalog(&catalog);
			actor = world.Create();
			world.Emplace<TransformComponent>(actor);
			world.Emplace<SkinnedMeshComponent>(actor).clipIndex = clip;
		}

		[[nodiscard]] SkinnedMeshComponent& Skin() { return world.Get<SkinnedMeshComponent>(actor); }

		[[nodiscard]] glm::vec3 Joint(std::uint32_t node)
		{
			const auto pose = assets::EvaluateAnimationStatePose(catalog.asset, Skin());
			REQUIRE(pose.has_value());
			return glm::vec3(pose->nodeWorld[node][3]);
		}

		[[nodiscard]] glm::vec3 RootDelta()
		{
			glm::vec3 delta{0.0f};
			REQUIRE(g3d::GetRootMotionDelta(world, actor, delta) == AE_GAMEPLAY_OK);
			return delta;
		}

		[[nodiscard]] std::vector<std::string> PopAll()
		{
			std::vector<std::string> names;
			while (const auto* event = g3d::NextAnimationEvent(world, actor))
			{
				names.push_back(event->name);
				g3d::PopAnimationEvent(world, actor);
			}
			return names;
		}
	};

	void CheckNear(const glm::vec3& actual, const glm::vec3& expected)
	{
		CHECK(actual.x == doctest::Approx(expected.x).epsilon(0.001).scale(1));
		CHECK(actual.y == doctest::Approx(expected.y).epsilon(0.001).scale(1));
		CHECK(actual.z == doctest::Approx(expected.z).epsilon(0.001).scale(1));
	}
} // namespace

TEST_CASE("Interrupting a crossfade keeps the pose on screen")
{
	Scene s(kWalk);
	s.Skin().animTime = 0.3f;
	// Wave moves other joints than the rest: one clip's silence must not let the other's snap.
	const std::uint32_t order[] = {kIdle, kWave, kIdle, kIdle, kWalk, kWave};
	for (const std::uint32_t next: order)
	{
		const glm::vec3 hips = s.Joint(kHips);
		const glm::vec3 spine = s.Joint(kSpine);
		CrossFadeTo(s.Skin(), next, 0.5f);
		CheckNear(s.Joint(kHips), hips);
		CheckNear(s.Joint(kSpine), spine);
		s.system.Update(s.world, 0.13f);
	}
	// Everything the character has left behind is gone once the last fade is over.
	s.system.Update(s.world, 0.5f);
	CHECK(s.Skin().blends.empty());
}

TEST_CASE("Changing clips over and over keeps a bounded number of fades")
{
	Scene s(kWalk);
	for (std::uint32_t i = 0; i < 100; ++i)
	{
		CrossFadeTo(s.Skin(), i % 2, 10.0f);
		s.system.Update(s.world, 0.01f);
	}
	CHECK(s.Skin().blends.size() <= 8);
}

TEST_CASE("A layer covers only its joint's body part and survives changes of the clip below")
{
	Scene s(kWalk);
	REQUIRE(g3d::PlayLayer(s.world, s.actor, 1, kWave, {.joint = "Spine"}, &s.catalog) == AE_GAMEPLAY_OK);
	const auto offset = [&s](std::uint32_t node) { return s.Joint(node) - s.Joint(kHips); };
	CheckNear(offset(kSpine), {5, 0, 0});
	CheckNear(offset(kLeg), {0, 0, 0});

	CrossFadeTo(s.Skin(), kIdle, 0.2f);
	CrossFadeTo(s.Skin(), kWalk, 0.0f);
	CheckNear(offset(kSpine), {5, 0, 0});

	// Half weight reaches half way, and a stop fades from there.
	REQUIRE(g3d::SetLayerWeight(s.world, s.actor, 1, 0.5f, 0.0f) == AE_GAMEPLAY_OK);
	CheckNear(offset(kSpine), {2.5f, 0, 0});
	REQUIRE(g3d::StopLayer(s.world, s.actor, 1, 0.2f) == AE_GAMEPLAY_OK);
	s.system.Update(s.world, 0.1f);
	CheckNear(offset(kSpine), {1.25f, 0, 0});
	s.system.Update(s.world, 0.11f);
	CHECK(s.Skin().blends.empty());
	CHECK(g3d::SetLayerWeight(s.world, s.actor, 1, 1.0f, 0.0f) == AE_GAMEPLAY_NOT_READY);
}

TEST_CASE("A layer clip that plays once fades in, then leaves as it ends")
{
	Scene s(kIdle);
	REQUIRE(g3d::PlayLayer(s.world, s.actor, 0, kWave, {.fadeSeconds = 0.2f, .looping = false}, &s.catalog) == AE_GAMEPLAY_OK);
	float weight = 1.0f;
	REQUIRE(g3d::GetLayerWeight(s.world, s.actor, 0, weight) == AE_GAMEPLAY_OK);
	CHECK(weight == 0.0f);
	s.system.Update(s.world, 0.1f);
	REQUIRE(g3d::GetLayerWeight(s.world, s.actor, 0, weight) == AE_GAMEPLAY_OK);
	CHECK(weight == doctest::Approx(0.5f));
	for (int i = 0; i < 6; ++i)
	{
		s.system.Update(s.world, 0.1f);
	}
	REQUIRE(g3d::GetLayerWeight(s.world, s.actor, 0, weight) == AE_GAMEPLAY_OK);
	CHECK(weight == doctest::Approx(1.0f));
	for (int i = 0; i < 4; ++i)
	{
		s.system.Update(s.world, 0.1f);
	}
	CHECK(s.Skin().blends.empty());
}

TEST_CASE("Higher layers go over lower ones whichever started first")
{
	Scene s(kIdle);
	REQUIRE(g3d::PlayLayer(s.world, s.actor, 3, kWalk, {}, &s.catalog) == AE_GAMEPLAY_OK);
	REQUIRE(g3d::PlayLayer(s.world, s.actor, 1, kIdle, {}, &s.catalog) == AE_GAMEPLAY_OK);
	CHECK(s.Joint(kHips).y == doctest::Approx(1.0f)); // Walk's hips height; Idle's is 0.9
	// A crossfade of the clip below stays under both.
	CrossFadeTo(s.Skin(), kIdle, 1.0f);
	CHECK(s.Joint(kHips).y == doctest::Approx(1.0f));
}

TEST_CASE("Layer calls refuse bad arguments and change nothing")
{
	Scene s(kIdle);
	CHECK(g3d::PlayLayer(s.world, s.actor, 16, kWave, {}, &s.catalog) == AE_GAMEPLAY_INVALID_ARGUMENT);
	CHECK(g3d::PlayLayer(s.world, s.actor, -1, kWave, {}, &s.catalog) == AE_GAMEPLAY_INVALID_ARGUMENT);
	CHECK(g3d::PlayLayer(s.world, s.actor, 0, kWave, {.weight = 1.5f}, &s.catalog) == AE_GAMEPLAY_INVALID_ARGUMENT);
	CHECK(g3d::PlayLayer(s.world, s.actor, 0, kWave, {.fadeSeconds = -1.0f}, &s.catalog) == AE_GAMEPLAY_INVALID_ARGUMENT);
	CHECK(g3d::PlayLayer(s.world, s.actor, 0, kWave, {.joint = "Tail"}, &s.catalog) == AE_GAMEPLAY_INVALID_ARGUMENT);
	CHECK(g3d::PlayLayer(s.world, s.actor, 0, kWave, {.joint = "Spine"}, nullptr) == AE_GAMEPLAY_NOT_READY);
	CHECK(s.Skin().blends.empty());
}

TEST_CASE("Root motion reports the ground a looping walk covers and holds the model in place")
{
	Scene s(kWalk);
	// The entity is turned and scaled, and the script wants world-space movement.
	s.world.Get<TransformComponent>(s.actor).localToWorld = glm::scale(glm::rotate(glm::mat4{1.0f}, glm::radians(90.0f), glm::vec3{0, 1, 0}), glm::vec3{2.0f});
	REQUIRE(g3d::SetRootMotion(s.world, s.actor, true) == AE_GAMEPLAY_OK);
	glm::vec3 travelled{0.0f};
	float elapsed = 0.0f;
	for (int i = 0; i < 40; ++i)
	{
		const float dt = i % 2 == 0 ? 0.05f : 0.1125f;
		s.system.Update(s.world, dt);
		elapsed += dt;
		travelled += s.RootDelta();
		const glm::vec3 hips = s.Joint(kHips);
		CHECK(hips.z == doctest::Approx(0.0f).epsilon(0.001).scale(1));
		CHECK(hips.y >= 0.999f); // the bob is still there
	}
	REQUIRE(elapsed == doctest::Approx(3.25f));
	// Three laps of a metre, then a quarter: 0.2 of the way. Model +Z is world +X here.
	CheckNear(travelled, {3.2f * 2.0f, 0, 0});

	REQUIRE(g3d::SetRootMotion(s.world, s.actor, false) == AE_GAMEPLAY_OK);
	CheckNear(s.RootDelta(), {0, 0, 0});
	s.system.Update(s.world, 0.25f);
	CheckNear(s.RootDelta(), {0, 0, 0});
	CHECK(s.Joint(kHips).z > 0.1f);
}

TEST_CASE("Root motion runs backwards with the clip and leaves swaying clips alone")
{
	Scene s(kWalk);
	REQUIRE(g3d::SetRootMotion(s.world, s.actor, true) == AE_GAMEPLAY_OK);
	s.Skin().playbackSpeed = -1.0f;
	glm::vec3 travelled{0.0f};
	for (int i = 0; i < 20; ++i)
	{
		s.system.Update(s.world, 0.1f);
		travelled += s.RootDelta();
	}
	CheckNear(travelled, {0, 0, -2});

	Scene idle(kIdle);
	REQUIRE(g3d::SetRootMotion(idle.world, idle.actor, true) == AE_GAMEPLAY_OK);
	idle.system.Update(idle.world, 1.0f);
	CheckNear(idle.RootDelta(), {0, 0, 0});
	CHECK(idle.Joint(kHips).x == doctest::Approx(0.2f));
}

TEST_CASE("Root motion slows down with a fade instead of jumping")
{
	Scene s(kWalk);
	REQUIRE(g3d::SetRootMotion(s.world, s.actor, true) == AE_GAMEPLAY_OK);
	s.Skin().animTime = 0.6f;
	CrossFadeTo(s.Skin(), kIdle, 0.4f);
	float last = 1.0f;
	for (int i = 0; i < 5; ++i)
	{
		s.system.Update(s.world, 0.1f);
		const float step = s.RootDelta().z;
		CHECK(step < last);
		CHECK(step >= 0.0f);
		last = step;
		CHECK(s.Joint(kHips).z == doctest::Approx(0.0f).epsilon(0.001).scale(1));
	}
	CHECK(last == 0.0f);
}

TEST_CASE("Clip events fire once per pass, across loops, on the playing clip and its layers")
{
	Scene s(kWalk);
	REQUIRE(g3d::AddAnimationEvent(s.world, s.actor, "Walk", 0.0f, "left") == AE_GAMEPLAY_OK);
	REQUIRE(g3d::AddAnimationEvent(s.world, s.actor, "Walk", 0.5f, "right") == AE_GAMEPLAY_OK);
	REQUIRE(g3d::AddAnimationEvent(s.world, s.actor, "Wave", 0.25f, "wave") == AE_GAMEPLAY_OK);
	CHECK(g3d::AddAnimationEvent(s.world, s.actor, "Walk", -1.0f, "bad") == AE_GAMEPLAY_INVALID_ARGUMENT);

	s.system.Update(s.world, 0.25f);
	CHECK(s.PopAll() == std::vector<std::string>{"left"});
	s.system.Update(s.world, 0.25f);
	CHECK(s.PopAll().empty());
	s.system.Update(s.world, 0.25f);
	CHECK(s.PopAll() == std::vector<std::string>{"right"});
	// One slow frame passes two whole loops.
	s.system.Update(s.world, 2.0f);
	CHECK(s.PopAll() == std::vector<std::string>{"left", "left", "right", "right"});

	// A paused clip passes nothing; played backwards it passes the same moments.
	s.Skin().playbackSpeed = 0.0f;
	s.Skin().animTime = 0.5f;
	s.system.Update(s.world, 1.0f);
	CHECK(s.PopAll().empty());
	s.Skin().playbackSpeed = -1.0f;
	s.system.Update(s.world, 0.25f);
	CHECK(s.PopAll() == std::vector<std::string>{"right"});

	REQUIRE(g3d::PlayLayer(s.world, s.actor, 0, kWave, {.fadeSeconds = 0.1f}, &s.catalog) == AE_GAMEPLAY_OK);
	s.Skin().playbackSpeed = 0.0f;
	s.system.Update(s.world, 0.3f);
	CHECK(s.PopAll() == std::vector<std::string>{"wave"});
	REQUIRE(g3d::StopLayer(s.world, s.actor, 0, 5.0f) == AE_GAMEPLAY_OK);
	s.system.Update(s.world, 1.0f);
	CHECK(s.PopAll().empty());

	// Nobody reading them does not grow the queue for ever.
	s.Skin().playbackSpeed = 1.0f;
	for (int i = 0; i < 400; ++i)
	{
		s.system.Update(s.world, 1.0f);
	}
	CHECK(s.PopAll().size() == AnimationEventsComponent::kMaxQueued);
	REQUIRE(g3d::ClearAnimationEvents(s.world, s.actor) == AE_GAMEPLAY_OK);
	s.system.Update(s.world, 1.0f);
	CHECK(s.PopAll().empty());
}

TEST_CASE("A timeline's clips read back as written, blend where they overlap and fade next to gaps")
{
	Timeline timeline{.seconds = 5.0f};
	timeline.clipTracks = {{.child = "Hero", .clips = {{.name = "Walk", .time = 0.5f, .seconds = 2.0f, .from = 0.25f, .speed = 2.0f, .fadeIn = 0.5f}, {.name = "Idle", .time = 2.0f, .seconds = 2.0f, .fadeOut = 0.0f}}}};
	const auto parsed = Timeline::Parse(timeline.ToToml());
	REQUIRE(parsed.has_value());
	CHECK(*parsed == timeline);

	const Timeline::ClipTrack& track = timeline.clipTracks[0];
	CHECK(track.Sample(0.25f).empty());
	REQUIRE(track.Sample(0.75f).size() == 1);
	CHECK(track.Sample(0.75f)[0].weight == doctest::Approx(0.5f));
	CHECK(track.Sample(0.75f)[0].time == doctest::Approx(0.75f));
	const auto both = track.Sample(2.25f);
	REQUIRE(both.size() == 2);
	CHECK(both[0].weight == 1.0f); // whole underneath, so nothing else shows through
	CHECK(both[1].weight == doctest::Approx(0.5f));
	CHECK(track.Sample(4.0f)[0].weight == 1.0f);
	CHECK(track.Sample(4.1f).empty());

	const auto refused = [](const std::string& clips) { return !Timeline::Parse("[timeline]\nversion = 1\nseconds = 2.0\n[[clip_track]]\nclips=[" + clips + "]\n").has_value(); };
	CHECK_FALSE(refused("{clip='Walk',time=1,seconds=1}"));
	CHECK(refused(""));
	CHECK(refused("{time=0,seconds=1}"));
	CHECK(refused("{clip='Walk',time=1.5,seconds=1}"));
	CHECK(refused("{clip='Walk',time=0,seconds=1,speed=0}"));
	CHECK(refused("{clip='Walk',time=0,seconds=1},{clip='Idle',time=0,seconds=1}"));

	Timeline::ClipTrack crowded = track;
	const float start = crowded.Add({.name = "Wave", .time = 2.0f, .seconds = 3.0f});
	CHECK(crowded.FindClip(start) == 2);
	CHECK(crowded.clips[2].End() == doctest::Approx(5.0f));
}

TEST_CASE("A timeline's clip poses the character, moves it and fires its events, then lets go or holds")
{
	constexpr const char* path = "tests/walk.timeline.toml";
	Scene s(kIdle);
	app::TimelineSystem timelines;
	timelines.SetClipCatalog(&s.catalog);
	const auto update = [&](float dt)
	{
		timelines.Update(s.world, dt);
		s.system.Update(s.world, dt);
	};
	Timeline timeline{.seconds = 3.0f};
	timeline.clipTracks = {{.clips = {{.name = "Walk", .time = 1.0f, .seconds = 1.0f, .fadeIn = 0.0f, .fadeOut = 0.0f}}}};
	s.world.Emplace<TimelineComponent>(s.actor).path = path;
	PublishTimeline(s.world, path, timeline);
	REQUIRE(g3d::AddAnimationEvent(s.world, s.actor, "Walk", 0.1f, "step") == AE_GAMEPLAY_OK);

	for (int i = 0; i < 6; ++i)
	{
		update(0.25f);
	}
	CheckNear(s.Joint(kHips), {0, 1.1f, 0.4f});
	CHECK(s.PopAll() == std::vector<std::string>{"step"});
	for (int i = 0; i < 3; ++i)
	{
		update(0.25f);
	}
	CHECK(s.Skin().blends.empty());

	// Again, with the travel given to the entity: one metre, as in the animation.
	REQUIRE(g3d::SetRootMotion(s.world, s.actor, true) == AE_GAMEPLAY_OK);
	SeekTimeline(s.world.Get<TimelineComponent>(s.actor), 0.0f);
	glm::vec3 travelled{0.0f};
	for (int i = 0; i < 9; ++i)
	{
		update(0.25f);
		travelled += s.RootDelta();
	}
	CheckNear(travelled, {0, 0, 1.0f});
	REQUIRE(g3d::SetRootMotion(s.world, s.actor, false) == AE_GAMEPLAY_OK);

	// Repeating up to the end, where it stays until the timeline goes.
	timeline.clipTracks[0].clips[0].seconds = 1.5f;
	timeline.seconds = 2.5f;
	PublishTimeline(s.world, path, timeline);
	SeekTimeline(s.world.Get<TimelineComponent>(s.actor), 0.0f);
	PlayTimeline(s.world.Get<TimelineComponent>(s.actor));
	for (int i = 0; i < 20; ++i)
	{
		update(0.25f);
	}
	CHECK_FALSE(s.world.Get<TimelineComponent>(s.actor).playing);
	CheckNear(s.Joint(kHips), {0, 1.1f, 0.4f});
	s.world.Remove<TimelineComponent>(s.actor);
	update(0.25f);
	CHECK(s.Skin().blends.empty());
}

TEST_CASE("A timeline turns a bone over the clip and a script's own turn, then lets go")
{
	constexpr const char* path = "tests/nod.timeline.toml";
	Scene s(kIdle);
	s.catalog.asset.nodes[kLeg].translation = {0, 0, -50};
	app::TimelineSystem timelines;
	timelines.SetClipCatalog(&s.catalog);
	Timeline timeline{.seconds = 1.0f};
	timeline.tracks = {{.component = "Bone", .field = "Hips", .channels = 3, .keys = {{.time = 0.0f}, {.time = 1.0f, .value = {0, 90, 0, 0}}}},
	        {.component = "Bone", .field = "Tail", .channels = 3, .keys = {{.time = 0.0f}}}};
	s.world.Emplace<TimelineComponent>(s.actor).path = path;
	PublishTimeline(s.world, path, timeline);
	CHECK(app::scene::HasTimelineBone(s.world, s.actor, timeline.tracks[0], &s.catalog));
	CHECK_FALSE(app::scene::HasTimelineBone(s.world, s.actor, timeline.tracks[1], &s.catalog));

	// Half a metre below the hips until they turn a quarter about the armature's Y.
	CheckNear(s.Joint(kLeg) - s.Joint(kHips), {0, -0.5f, 0});
	timelines.Update(s.world, 1.0f);
	CheckNear(s.Joint(kLeg) - s.Joint(kHips), {-0.5f, 0, 0});
	timelines.Update(s.world, 0.25f); // holds, and does not pile up
	REQUIRE(s.Skin().timelineOffsets.size() == 1);

	// A script that turns the same bone back: both count, and the script's stays.
	s.Skin().jointOffsets = {{.node = kHips, .rotation = glm::angleAxis(glm::radians(-90.0f), glm::vec3{0, 1, 0})}};
	CheckNear(s.Joint(kLeg) - s.Joint(kHips), {0, -0.5f, 0});
	s.world.Remove<TimelineComponent>(s.actor);
	timelines.Update(s.world, 0.25f);
	CheckNear(s.Joint(kLeg) - s.Joint(kHips), {0.5f, 0, 0});
}

TEST_CASE("An event counts once on a split clip's cut, on a loop's turn and at a clip's end")
{
	constexpr const char* path = "tests/split.timeline.toml";
	constexpr float frame = 1.0f / 60.0f;
	for (const float cut: {0.0f, 0.5f, 0.15833f})
	{
		Scene s(kIdle);
		app::TimelineSystem timelines;
		timelines.SetClipCatalog(&s.catalog);
		const float rounded = std::round(cut * 10000.0f) / 10000.0f;
		Timeline timeline{.seconds = 3.0f};
		timeline.clipTracks = {{.clips = {{.name = "Walk", .time = 1.0f, .seconds = 0.7f, .from = cut + 0.3f}, {.name = "Walk", .time = 1.7f, .seconds = 0.8f, .from = rounded}}}};
		s.world.Emplace<TimelineComponent>(s.actor).path = path;
		PublishTimeline(s.world, path, timeline);
		REQUIRE(g3d::AddAnimationEvent(s.world, s.actor, "Walk", rounded, "step") == AE_GAMEPLAY_OK);
		for (int i = 0; i < 180; ++i)
		{
			timelines.Update(s.world, frame);
			s.system.Update(s.world, frame);
		}
		CHECK(s.PopAll().size() == 1);
	}

	for (const float speed: {1.0f, -1.0f})
	{
		Scene s;
		s.Skin().looping = false;
		s.Skin().playbackSpeed = speed;
		s.Skin().animTime = speed > 0.0f ? 0.0f : 1.0f;
		REQUIRE(g3d::AddAnimationEvent(s.world, s.actor, "Walk", speed > 0.0f ? 1.0f : 0.0f, "end") == AE_GAMEPLAY_OK);
		for (int i = 0; i < 90; ++i)
		{
			s.system.Update(s.world, frame);
		}
		CHECK(s.PopAll().size() == 1);
	}

	for (const float time: {0.0f, 0.25f, 0.99995f})
	{
		Scene s;
		s.Skin().animTime = 0.1f;
		REQUIRE(g3d::AddAnimationEvent(s.world, s.actor, "Walk", time, "lap") == AE_GAMEPLAY_OK);
		for (int i = 0; i < 600; ++i)
		{
			s.system.Update(s.world, frame);
		}
		CHECK(s.PopAll().size() == 10);
	}
}

TEST_CASE("A spawned model's root entity gets its meshes' root motion and events once")
{
	Scene s(kWalk);
	const Entity other = s.world.Create();
	s.world.Emplace<TransformComponent>(other);
	s.world.Emplace<SkinnedMeshComponent>(other).clipIndex = kWalk;
	const Entity owner = s.world.Create();
	s.world.Emplace<HierarchyComponent>(owner, HierarchyComponent{.children = {s.actor, other}});
	REQUIRE(g3d::SetRootMotion(s.world, owner, true) == AE_GAMEPLAY_OK);
	REQUIRE(g3d::AddAnimationEvent(s.world, owner, "Walk", 0.1f, "step") == AE_GAMEPLAY_OK);
	s.system.Update(s.world, 0.5f);
	glm::vec3 delta{0.0f};
	REQUIRE(g3d::GetRootMotionDelta(s.world, owner, delta) == AE_GAMEPLAY_OK);
	CheckNear(delta, {0, 0, 0.4f});
	CHECK(s.Skin().rootOffset == s.world.Get<SkinnedMeshComponent>(other).rootOffset);
	CHECK(s.Skin().rootOffset.node == kHips);
	REQUIRE(g3d::NextAnimationEvent(s.world, owner) != nullptr);
	g3d::PopAnimationEvent(s.world, owner);
	CHECK(g3d::NextAnimationEvent(s.world, owner) == nullptr);
}
