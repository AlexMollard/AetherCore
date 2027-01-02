#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include "animation/LimbIk.hpp"
#include "animation/Timeline.hpp"
#include "../material/FakeSlotSink.hpp"
#include "../material/FakeTextureSink.hpp"
#include "editor/TimelineEditing.hpp"
#include "editor/UndoStack.hpp"
#include "material/MaterialRegistry.hpp"
#include "material/TextureRegistry.hpp"
#include "scene/Components.hpp"
#include "scene/LightComponents.hpp"
#include "scene/SceneSerializer.hpp"
#include "scene/TimelineTargets.hpp"
#include "scene/TransformEdit.hpp"
#include "scene/TransformUtils.hpp"
#include "scene/World.hpp"
#include "systems/TimelineSystem.hpp"

using namespace aether;

namespace
{
	constexpr const char* kPath = "tests/door.timeline.toml";

	Timeline::Key Key(float time, glm::vec4 value, glm::vec4 curve = Timeline::kLinear, bool hold = false)
	{
		return {.time = time, .value = value, .curve = curve, .hold = hold};
	}

	// A frame whose door swings open and whose lamp comes on, with two sounds.
	Timeline Door()
	{
		Timeline timeline{.seconds = 2.0f};
		timeline.tracks = {
			{.child = "Door", .component = "Transform", .field = "euler", .channels = 3, .keys = {Key(0.0f, {}), Key(2.0f, {0.0f, 90.0f, 0.0f, 0.0f})}},
			{.child = "Door/Lamp", .component = "Point Light", .field = "intensity", .keys = {Key(0.5f, glm::vec4(0.0f), {0.2f, 0.1f, 0.7f, 1.3f}), Key(1.0f, {5.0f, 0.0f, 0.0f, 0.0f}, Timeline::kSmooth, true)}},
		};
		timeline.events = {{.time = 0.0f, .name = "creak"}, {.time = 2.0f, .name = "thud"}};
		return timeline;
	}

	struct Scene
	{
		World world;
		app::TimelineSystem system;
		Entity frame = Add("Frame", {}, {10.0f, 0.0f, 0.0f});
		Entity door = Add("Door", frame, {12.0f, 0.0f, 0.0f});
		Entity lamp = Add("Lamp", door, {13.0f, 0.0f, 0.0f});

		explicit Scene(const Timeline& timeline = Door())
		{
			world.Emplace<PointLightComponent>(lamp).intensity = 1.0f;
			world.Emplace<TimelineComponent>(frame).path = kPath;
			PublishTimeline(world, kPath, timeline);
		}

		Entity Add(const char* name, Entity parent, glm::vec3 position)
		{
			const Entity entity = world.Create();
			world.Emplace<NameComponent>(entity, NameComponent{.name = name});
			world.Emplace<TransformComponent>(entity).localToWorld = glm::translate(glm::mat4(1.0f), position);
			world.Emplace<HierarchyComponent>(entity).parent = parent;
			if (parent.IsValid())
			{
				world.Get<HierarchyComponent>(parent).children.push_back(entity);
			}
			return entity;
		}

		TimelineComponent& Player()
		{
			return world.Get<TimelineComponent>(frame);
		}

		std::string Fired()
		{
			std::string names;
			if (auto* events = world.TryGet<AnimationEventsComponent>(frame))
			{
				for (const auto& event: events->fired)
				{
					names += event.name + ";";
				}
				events->fired.clear();
			}
			return names;
		}

		glm::vec3 Position(Entity entity)
		{
			return glm::vec3(world.Get<TransformComponent>(entity).localToWorld[3]);
		}
	};

	void CheckNear(glm::vec3 value, glm::vec3 expected)
	{
		CAPTURE(value.x);
		CAPTURE(value.y);
		CAPTURE(value.z);
		CHECK(glm::length(value - expected) < 1e-3f);
	}
} // namespace

TEST_CASE("A timeline reads back what it wrote, and a broken one says what is wrong")
{
	const Timeline door = Door();
	const auto parsed = Timeline::Parse(door.ToToml());
	REQUIRE(parsed.has_value());
	CHECK(*parsed == door);

	const auto refused = [](const std::string& body) { return !Timeline::Parse("[timeline]\nversion = 1\nseconds = 1.0\n" + body).has_value(); };
	CHECK_FALSE(refused(""));
	CHECK_FALSE(refused("[[track]]\ncomponent='Point Light'\nfield='intensity'\nkeys=[{time=0.5,value=1},{time=0,value=2}]\n")); // sorted
	CHECK(refused("[[track]]\ncomponent='Point Light'\nfield='intensity'\nkeys=[]\n"));
	CHECK(refused("[[track]]\ncomponent='Point Light'\nfield='intensity'\nkeys=[{time=2,value=1}]\n"));
	CHECK(refused("[[track]]\ncomponent='Point Light'\nfield='intensity'\nkeys=[{time=0,value='on'}]\n"));
	CHECK(refused("[[track]]\ncomponent='Point Light'\nfield='intensity'\nkeys=[{time=0,value=1},{time=1,value=[1,2]}]\n"));
	CHECK(refused("[[track]]\ncomponent='Point Light'\nfield='intensity'\nkeys=[{time=0,value=1,ease='wobbly'}]\n"));
	CHECK(refused("[[track]]\ncomponent='Point Light'\nfield='intensity'\nkeys=[{time=0,value=1,ease=[2,0,1,1]}]\n"));
	CHECK(refused("[[track]]\ncomponent='Bone'\nfield='Spine'\nkeys=[{time=0,value=1}]\n"));
	CHECK_FALSE(refused("[[track]]\ncomponent='Bone'\nfield='Spine'\nkeys=[{time=0,value=[0,10,0]}]\n"));
	CHECK(refused("[[event]]\ntime=0.5\n"));
	CHECK_FALSE(Timeline::Parse("[timeline]\nversion=1\nseconds=0\n").has_value());
	CHECK_FALSE(Timeline::Parse("[timeline]\nversion=2\nseconds=1\n").has_value());
}

TEST_CASE("Timeline curves start and end on their keys, and hold or step where asked")
{
	for (const glm::vec4& curve: {Timeline::kLinear, Timeline::kSmooth, Timeline::kEaseIn, Timeline::kEaseOut, Timeline::kOvershoot, glm::vec4(1.0f, 0.0f, 0.0f, 1.0f)})
	{
		CHECK(EvaluateCurve(curve, 0.0f) == doctest::Approx(0.0f).epsilon(0.001));
		CHECK(EvaluateCurve(curve, 1.0f) == doctest::Approx(1.0f).epsilon(0.001));
	}
	CHECK(EvaluateCurve(Timeline::kSmooth, 0.5f) == doctest::Approx(0.5f).epsilon(0.001));
	CHECK(EvaluateCurve(Timeline::kEaseIn, 0.5f) == doctest::Approx(0.3154f).epsilon(0.002)); // as browsers have it
	CHECK(EvaluateCurve(Timeline::kOvershoot, 0.7f) > 1.0f);

	Timeline::Track track{.keys = {Key(1.0f, glm::vec4(0.0f)), Key(2.0f, glm::vec4(10.0f), Timeline::kLinear, true), Key(3.0f, glm::vec4(20.0f))}};
	CHECK(track.Sample(0.0f).x == 0.0f);
	CHECK(track.Sample(1.5f).x == doctest::Approx(5.0f));
	CHECK(track.Sample(1.5f, true).x == 0.0f);
	CHECK(track.Sample(2.9f).x == 10.0f);
	CHECK(track.Sample(9.0f).x == 20.0f);

	CHECK(track.SetKey(2.0f, glm::vec4(11.0f)) == 1);
	CHECK(track.SetKey(2.5f, glm::vec4(12.0f)) == 2);
	CHECK(track.keys.size() == 4);
	CHECK(track.keys[2].hold); // like the one before it
}

TEST_CASE("A timeline moves children relative to their parent and sets other components' fields")
{
	Scene scene;
	scene.system.Update(scene.world, 0.5f);
	CHECK(scene.world.Get<PointLightComponent>(scene.lamp).intensity == 0.0f);
	// The frame moves on while the door swings; the lamp hangs on the door.
	ecs::SetWorldTransform(scene.world, scene.frame, glm::translate(glm::mat4(1.0f), {0.0f, 0.0f, 5.0f}));
	scene.system.Update(scene.world, 1.5f);
	CheckNear(scene.Position(scene.door), {2.0f, 0.0f, 5.0f});
	CheckNear(scene.Position(scene.lamp), {2.0f, 0.0f, 4.0f});
	CHECK(scene.world.Get<PointLightComponent>(scene.lamp).intensity == 5.0f);
	CHECK_FALSE(scene.Player().playing);

	// Done, so scripts can do as they like with it.
	ecs::SetWorldTransform(scene.world, scene.door, glm::mat4(1.0f));
	scene.system.Update(scene.world, 1.0f);
	CheckNear(scene.Position(scene.door), {});
}

TEST_CASE("Timeline events are queued once each as they pass, whichever way it plays")
{
	Scene scene;
	scene.system.Update(scene.world, 0.5f);
	CHECK(scene.Fired() == "creak;");
	scene.system.Update(scene.world, 1.0f);
	CHECK(scene.Fired() == "");
	scene.system.Update(scene.world, 1.0f);
	CHECK(scene.Fired() == "thud;");
	scene.system.Update(scene.world, 1.0f);
	CHECK(scene.Fired() == "");

	PlayTimeline(scene.Player()); // starts over
	scene.Player().loop = true;
	scene.system.Update(scene.world, 1.5f);
	CHECK(scene.Fired() == "creak;");
	scene.system.Update(scene.world, 1.0f);
	CHECK(scene.Fired() == "thud;creak;");
	CHECK(scene.Player().time == doctest::Approx(0.5f));

	scene.Player().speed = -1.0f;
	scene.system.Update(scene.world, 1.0f);
	CHECK(scene.Fired() == "creak;thud;");
	CHECK(scene.Player().time == doctest::Approx(1.5f));
	scene.Player().loop = false;
	scene.system.Update(scene.world, 5.0f);
	CHECK(scene.Player().time == 0.0f);
	CHECK_FALSE(scene.Player().playing);
}

TEST_CASE("A timeline waits for a script, shows the moment it is set to, and skips what is gone")
{
	Scene scene;
	scene.Player().playOnStart = false;
	scene.system.Update(scene.world, 1.0f);
	CHECK(scene.Player().time == 0.0f);
	CHECK(scene.world.Get<PointLightComponent>(scene.lamp).intensity == 1.0f);

	const auto* type = reflect::FindComponentType("Timeline");
	REQUIRE(type != nullptr);
	type->FindField("time")->set(&scene.Player(), reflect::MakeValue(1.5f));
	scene.system.Update(scene.world, 1.0f);
	CHECK(scene.world.Get<PointLightComponent>(scene.lamp).intensity == 5.0f);
	CHECK(scene.Player().time == 1.5f);

	type->FindField("playing")->set(&scene.Player(), reflect::MakeValue(true));
	scene.world.Remove<PointLightComponent>(scene.lamp);
	scene.system.Update(scene.world, 0.1f);
	CHECK(scene.Player().time == doctest::Approx(1.6f));
	scene.world.Get<HierarchyComponent>(scene.door).children.clear();
	scene.world.Destroy(scene.lamp);
	scene.system.Update(scene.world, 0.1f);
	scene.world.Emplace<DisabledComponent>(scene.frame);
	scene.system.Update(scene.world, 0.1f);
	CHECK(scene.Player().time == doctest::Approx(1.7f));
}

TEST_CASE("A timeline keeps rotation and position exact through a scale of nothing and a long run")
{
	Timeline pop{.seconds = 1.0f};
	pop.tracks = {{.child = "Door", .component = "Transform", .field = "scale", .channels = 3, .keys = {Key(0.0f, glm::vec4(0.0f)), Key(1.0f, glm::vec4(1.0f))}}};
	Scene scene(pop);
	scene.Player().loop = true;
	const glm::mat4 authored = ComposeTransform({12.0f, 1.0f, 2.0f}, {20.0f, 130.0f, -40.0f}, {1.0f, 1.0f, 1.0f});
	ecs::SetWorldTransform(scene.world, scene.door, authored);
	const glm::vec3 lamp = scene.Position(scene.lamp);
	for (int step = 0; step < 20000; ++step)
	{
		ecs::SetWorldTransform(scene.world, scene.frame, glm::translate(glm::mat4(1.0f), {10.0f + static_cast<float>(step % 7), 0.0f, 0.0f}));
		scene.system.Update(scene.world, 0.25f);
	}
	ecs::SetWorldTransform(scene.world, scene.frame, glm::translate(glm::mat4(1.0f), {10.0f, 0.0f, 0.0f}));
	SeekTimeline(scene.Player(), 1.0f);
	StopTimeline(scene.Player());
	scene.system.Update(scene.world, 0.0f);
	const glm::mat4& door = scene.world.Get<TransformComponent>(scene.door).localToWorld;
	for (int column = 0; column < 4; ++column)
	{
		CheckNear(glm::vec3(door[column]), glm::vec3(authored[column]));
	}
	CheckNear(scene.Position(scene.lamp), lamp);
}

TEST_CASE("Tracks name children by path, and only when that finds the same one again")
{
	Scene scene;
	using app::scene::TimelineChildPath;
	CHECK(TimelineChildPath(scene.world, scene.frame, scene.frame) == "");
	CHECK(TimelineChildPath(scene.world, scene.frame, scene.lamp) == "Door/Lamp");
	CHECK_FALSE(TimelineChildPath(scene.world, scene.door, scene.frame).has_value());
	const Entity twin = scene.Add("Lamp", scene.door, {});
	CHECK_FALSE(TimelineChildPath(scene.world, scene.frame, twin).has_value());
}

TEST_CASE("A timeline shown in the editor leaves no trace in the scene, its captures or its history")
{
	Scene scene;
	World& world = scene.world;
	const glm::mat4 authored = ComposeTransform({12.0f, 1.0f, 2.0f}, {20.0f, 130.0f, -40.0f}, {1.0f, 2.0f, 1.0f});
	ecs::SetWorldTransform(world, scene.door, authored);
	const glm::mat4 lampAuthored = world.Get<TransformComponent>(scene.lamp).localToWorld;
	const Timeline door = Door();
	FakeSlotSink slots(8);
	FakeTextureSink textureSlots;
	TextureRegistry textures(textureSlots);
	MaterialRegistry materials(slots, textures);

	editor::TimelinePreview preview;
	editor::UndoStack undo;
	for (int frame = 0; frame < 200; ++frame)
	{
		preview.Show(world, scene.frame, door, static_cast<float>(frame % 20) * 0.1f);
		preview.Restore(world);
	}
	preview.Show(world, scene.frame, door, 2.0f);
	CHECK(world.Get<PointLightComponent>(scene.lamp).intensity == 5.0f);
	CHECK(world.Get<TransformComponent>(scene.door).localToWorld != authored);
	CHECK(preview.Changes(world).empty());

	const glm::mat4 shown = world.Get<TransformComponent>(scene.door).localToWorld;
	const auto capture = app::scene::CaptureSubtrees(world, {scene.frame}, materials, textures);
	REQUIRE(capture.entities.size() == 3);
	CheckNear(capture.entities[1].position, {12.0f, 1.0f, 2.0f});
	CHECK(world.Get<TransformComponent>(scene.door).localToWorld == shown);

	undo.SetKeyedFields([&](const std::uint32_t id, const std::string_view component, const std::string_view field) { return preview.Covers(id, component, field); });
	undo.Record(std::make_unique<editor::TransformCommand>(std::vector<editor::TransformCommand::Item>{{scene.door.id, shown, authored}}));
	undo.Record(std::make_unique<editor::SetComponentCommand>(scene.lamp.id, "Point Light", nlohmann::json{{"intensity", 1.0f}}, nlohmann::json{{"intensity", 2.0f}}, true));
	undo.RecordFieldEdit(scene.lamp.id, "Point Light", "intensity", 1.0f, 2.0f, true);
	undo.FlushFieldEdit();
	CHECK(undo.UndoDepth() == 0);
	undo.Record(std::make_unique<editor::SetComponentCommand>(scene.frame.id, "Timeline", nlohmann::json{{"loop", false}}, nlohmann::json{{"loop", true}}, true));
	CHECK(undo.UndoDepth() == 1);

	preview.Restore(world);
	CHECK(world.Get<TransformComponent>(scene.door).localToWorld == authored);
	CHECK(world.Get<TransformComponent>(scene.lamp).localToWorld == lampAuthored);
	CHECK(world.Get<PointLightComponent>(scene.lamp).intensity == 1.0f);
}

TEST_CASE("Turning a bone again and again adds up to one key, from where the animation had it")
{
	Timeline timeline{.seconds = 2.0f};
	const glm::quat step = glm::angleAxis(glm::radians(50.0f), glm::vec3(0.0f, 1.0f, 0.0f));
	for (int turn = 0; turn < 5; ++turn)
	{
		editor::TurnBone(timeline, "Hero", "Spine", 1.0f, step);
	}
	REQUIRE(timeline.tracks.size() == 1);
	REQUIRE(timeline.tracks[0].IsBone());
	REQUIRE(timeline.tracks[0].keys.size() == 2);
	CheckNear(glm::vec3(timeline.tracks[0].keys[0].value), {});
	CheckNear(glm::vec3(timeline.tracks[0].keys[1].value), {0.0f, 250.0f, 0.0f});
	CHECK(Timeline::Parse(timeline.ToToml()) == timeline);

	// Between keys a bone turns about one axis, however its three angles move.
	Timeline lift{.seconds = 2.0f};
	const glm::vec3 axis = glm::normalize(glm::vec3(1.0f, 2.0f, -1.0f));
	editor::TurnBone(lift, "Hero", "Arm", 1.0f, glm::angleAxis(glm::radians(120.0f), axis));
	lift.tracks[0].keys[0].curve = Timeline::kLinear;
	const glm::mat4 half = ComposeTransform({}, glm::vec3(lift.tracks[0].Sample(0.5f)), glm::vec3(1.0f));
	const glm::mat4 expected = glm::mat4_cast(glm::angleAxis(glm::radians(60.0f), axis));
	CheckNear(glm::vec3(half[0]), glm::vec3(expected[0]));
	CheckNear(glm::vec3(half[1]), glm::vec3(expected[1]));
}

TEST_CASE("A limb reaches for a point, keeps its bend and its lengths, and stops where it ends")
{
	const glm::vec3 hip(0.0f, 2.0f, 0.0f);
	const glm::vec3 knee(0.0f, 1.0f, 0.2f);
	const glm::vec3 foot(0.0f, 0.1f, 0.0f);
	const auto after = [&](const LimbTurn& turn, const glm::vec3& joint, const glm::vec3& end) { return std::pair{hip + turn.upper * (joint - hip), hip + turn.upper * (joint - hip) + turn.lower * (end - joint)}; };

	for (const glm::vec3 target: {glm::vec3(0.3f, 0.6f, 0.4f), glm::vec3(0.0f, 1.9f, 0.9f), glm::vec3(-0.5f, 1.0f, -0.6f)})
	{
		CheckNear(after(ReachLimb(hip, knee, foot, target, {}), knee, foot).second, target);
	}
	CHECK(after(ReachLimb(hip, knee, foot, {0.0f, 0.8f, 0.0f}, {0.0f, 0.0f, -1.0f}), knee, foot).first.z > 0.2f);

	// Too far: straight towards it, and it still bends the same way when it comes back.
	const auto [farKnee, farFoot] = after(ReachLimb(hip, knee, foot, {0.0f, -5.0f, 0.0f}, {}), knee, foot);
	CHECK(farFoot.y == doctest::Approx(2.0f - (glm::distance(hip, knee) + glm::distance(knee, foot)) * 0.998f));
	CHECK(after(ReachLimb(hip, farKnee, farFoot, {0.0f, 0.8f, 0.0f}, {0.0f, 0.0f, -1.0f}), farKnee, farFoot).first.z > 0.2f);

	// Straight: the way it is told to, and never off into nothing.
	const glm::vec3 straightKnee(0.0f, 1.0f, 0.0f);
	const glm::vec3 straightFoot(0.0f);
	const auto [bent, lifted] = after(ReachLimb(hip, straightKnee, straightFoot, {0.0f, 0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}), straightKnee, straightFoot);
	CHECK(bent.z > 0.5f);
	CheckNear(lifted, {0.0f, 0.5f, 0.0f});
	CheckNear(after(ReachLimb(hip, straightKnee, straightFoot, {0.0f, 0.5f, 0.0f}, {0.0f, 1.0f, 0.0f}), straightKnee, straightFoot).second, {0.0f, 0.5f, 0.0f});
	CHECK(std::isfinite(after(ReachLimb(hip, straightKnee, straightFoot, hip, {0.0f, 0.0f, 1.0f}), straightKnee, straightFoot).second.y));

	const auto [swung, held] = after(SwingLimb(hip, knee, foot, {3.0f, 1.0f, 0.0f}), knee, foot);
	CheckNear(held, foot);
	CHECK(swung.x == doctest::Approx(0.2f).epsilon(0.05));
	CHECK(SwingLimb(hip, straightKnee, straightFoot, {1.0f, 1.0f, 0.0f}).upper == glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
}

TEST_CASE("Moving a hand or foot turns its arm or leg, seen from bones with axes of their own")
{
	using Bone = editor::BonePosing::Bone;
	const auto place = [](const glm::vec3& at, const glm::vec3& degrees) { return ComposeTransform(at, degrees, glm::vec3(0.01f)); };
	const std::vector<Bone> bones{
	        {"Hips", -1, place({0.0f, 2.0f, 0.0f}, {})},
	        {"LeftUpLeg", 0, place({0.1f, 2.0f, 0.0f}, {10.0f, 50.0f, 180.0f})},
	        {"LeftLeg", 1, place({0.1f, 1.0f, 0.2f}, {-20.0f, 0.0f, 90.0f})},
	        {"LeftFoot", 2, place({0.1f, 0.1f, 0.0f}, {60.0f, 5.0f, 0.0f})},
	        {"LeftToeBase", 3, place({0.1f, 0.0f, 0.2f}, {})},
	        {"LeftArm", 0, place({0.5f, 3.0f, 0.0f}, {})},
	        {"LeftArmTwist", 5, place({0.7f, 3.0f, 0.0f}, {})},
	        {"LeftForeArm", 6, place({1.0f, 3.0f, -0.1f}, {0.0f, 30.0f, 0.0f})},
	        {"LeftHand", 7, place({1.5f, 3.0f, 0.0f}, {0.0f, -30.0f, 0.0f})},
	        {"LeftHandIndex1", 8, place({1.6f, 3.0f, 0.0f}, {})},
	        {"Foot.L", 0, place({0.1f, 0.1f, 0.0f}, {})},
	};
	for (const char* name: {"LeftFoot", "LeftLeg", "LeftHand", "LeftForeArm"})
	{
		CHECK(editor::CanMoveBone(bones, name));
	}
	for (const char* name: {"Hips", "LeftUpLeg", "LeftHandIndex1", "LeftArmTwist", "Foot.L", ""})
	{
		CHECK_FALSE(editor::CanMoveBone(bones, name));
		CHECK(editor::MoveBone(bones, name, {}, {0.0f, 0.0f, 1.0f}).empty());
	}

	// Plays the turns as the skeleton would: each in the bone's own axes, carrying what hangs from it.
	const auto played = [&](const std::vector<editor::BonePosing::Turn>& turns)
	{
		std::vector<Bone> posed = bones;
		for (std::size_t index = 0; index < bones.size(); ++index)
		{
			const auto turn = std::ranges::find(turns, bones[index].name, &editor::BonePosing::Turn::bone);
			const glm::mat4 own = turn != turns.end() ? glm::mat4_cast(turn->turn) : glm::mat4(1.0f);
			const auto parent = static_cast<std::size_t>(std::max(bones[index].parent, 0));
			posed[index].world = (bones[index].parent < 0 ? bones[index].world : posed[parent].world * glm::inverse(bones[parent].world) * bones[index].world) * own;
		}
		return posed;
	};
	const glm::vec3 step(0.3f, 0.5f, 0.4f);
	const auto stepped = played(editor::MoveBone(bones, "LeftFoot", step, {0.0f, 0.0f, 1.0f}));
	CheckNear(glm::vec3(stepped[3].world[3]), step);
	CheckNear(glm::vec3(stepped[3].world[1]) * 100.0f, glm::vec3(bones[3].world[1]) * 100.0f); // as flat as it was

	const glm::vec3 wave(0.9f, 3.6f, 0.3f);
	const auto turns = editor::MoveBone(bones, "LeftHand", wave, {0.0f, 0.0f, 1.0f});
	CHECK(turns.size() == 2);
	CheckNear(glm::vec3(played(turns)[8].world[3]), wave);

	const auto swung = played(editor::MoveBone(bones, "LeftForeArm", {1.0f, 2.0f, 0.0f}, {0.0f, 0.0f, 1.0f}));
	CHECK(swung[7].world[3].y < 2.95f);
	CheckNear(glm::vec3(swung[8].world[3]), glm::vec3(bones[8].world[3]));
	CheckNear(glm::vec3(swung[8].world[0]) * 100.0f, glm::vec3(bones[8].world[0]) * 100.0f);
}

TEST_CASE("A skeleton for the viewport skips what bends nothing, and a model's part leads to the character")
{
	const std::vector<std::string> names{"Armature", "Hips", "Helper", "Spine"};
	const std::vector<std::int32_t> parents{-1, 0, 1, 2};
	const std::vector<std::uint32_t> joints{1, 3, 1, 9};
	const std::vector<glm::mat4> nodes(4, glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 0.0f, 0.0f)));
	const auto bones = editor::BonesOf(names, parents, joints, nodes, glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 0.0f, 0.0f)));
	REQUIRE(bones.size() == 2);
	CHECK(bones[0].name == "Hips");
	CHECK(bones[0].parent == -1);
	CHECK(bones[1].name == "Spine");
	CHECK(bones[1].parent == 0);
	CHECK(bones[1].world[3].x == 2.0f);

	Scene scene;
	const Entity hero = scene.Add("Hero", scene.frame, {3.0f, 0.0f, 0.0f});
	const Entity body = scene.Add("Mesh", hero, {3.0f, 0.0f, 0.0f});
	const Entity head = scene.Add("Mesh", hero, {3.0f, 0.0f, 0.0f});
	scene.world.Emplace<SkinnedMeshComponent>(body);
	scene.world.Emplace<SkinnedMeshComponent>(head);
	CHECK(editor::CharacterOf(scene.world, scene.frame, head) == hero);
	CHECK(editor::CharacterOf(scene.world, scene.frame, hero) == hero);
	scene.world.Get<TransformComponent>(body).localToWorld[3].x = 5.0f;
	CHECK(editor::CharacterOf(scene.world, scene.frame, head) == head);
}

TEST_CASE("Edits made while a timeline is shown become keys, turning the way they were turned")
{
	Scene scene;
	World& world = scene.world;
	Timeline door = Door();
	editor::TimelinePreview preview;
	preview.Show(world, scene.frame, door, 1.5f);
	ecs::SetLocalTransform(world, scene.door, ComposeTransform({2.0f, 0.0f, 0.0f}, {0.0f, 200.0f, 0.0f}, {1.0f, 1.0f, 1.0f}));
	world.Get<PointLightComponent>(scene.lamp).radius = 42.0f;
	const float radius = PointLightComponent{}.radius;

	const auto changes = preview.Changes(world);
	REQUIRE(changes.size() == 2);
	for (const auto& change: changes)
	{
		CHECK(editor::RecordKey(door, world, scene.frame, 1.5f, change));
	}
	REQUIRE(door.tracks.size() == 3);
	REQUIRE(door.tracks[0].keys.size() == 3);
	CheckNear(glm::vec3(door.tracks[0].keys[1].value), {0.0f, 200.0f, 0.0f});
	CHECK(door.tracks[2].child == "Door/Lamp");
	CHECK(door.tracks[2].field == "radius");
	REQUIRE(door.tracks[2].keys.size() == 2);
	CHECK(door.tracks[2].keys[0].value.x == radius);
	CHECK(door.tracks[2].keys[1].value.x == 42.0f);

	// The next moment shows what was recorded, and the scene keeps what it had.
	preview.Show(world, scene.frame, door, 1.5f);
	CHECK(preview.Changes(world).empty());
	CHECK(world.Get<PointLightComponent>(scene.lamp).radius == 42.0f);
	preview.Restore(world);
	CHECK(world.Get<PointLightComponent>(scene.lamp).radius == radius);

	CheckNear(editor::NearestEuler({180.0f, 10.0f, 180.0f}, {0.0f, 160.0f, 0.0f}), {0.0f, 190.0f, 0.0f});
	CheckNear(editor::NearestEuler({10.0f, -170.0f, 0.0f}, {0.0f, 900.0f, 0.0f}), {10.0f, 910.0f, 0.0f});
}
