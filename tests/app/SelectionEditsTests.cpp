#include <doctest/doctest.h>

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "debug/EditorCommand.hpp"
#include "editor/ReflectionJson.hpp"
#include "editor/SelectionEdits.hpp"
#include "editor/UndoStack.hpp"
#include "physics/PhysicsComponents.hpp"
#include "scene/CameraComponents.hpp"
#include "scene/Components.hpp"
#include "scene/World.hpp"
#include "utils/ServiceContainer.hpp"

using namespace aether;
using namespace aether::editor;

namespace
{
	std::vector<ReflectedComponentFields> Capture(World& world, const Entity entity, const std::string& name)
	{
		const reflect::ComponentType* type = reflect::FindComponentType(name);
		REQUIRE(type != nullptr);
		const void* component = type->tryGetRawConst(world, entity);
		REQUIRE(component != nullptr);
		nlohmann::json fields = nlohmann::json::object();
		for (const auto& field: type->fields)
		{
			fields[field.name] = FieldValueToJson(field.get(component), &field);
		}
		return {{name, std::move(fields), true}};
	}

	ScriptEntry Script(std::string type)
	{
		ScriptEntry script;
		script.path = std::move(type);
		return script;
	}

	ScriptPropertyValue Number(const float value)
	{
		ScriptPropertyValue property;
		property.type = ScriptPropertyValue::Type::Float;
		property.f4[0] = value;
		return property;
	}
} // namespace

TEST_CASE("An edit reaches the rest of the selection and leaves their other values alone")
{
	World world;
	ServiceContainer services;
	const Entity a = world.Create();
	const Entity b = world.Create();
	const Entity without = world.Create();
	world.Emplace<CameraComponent>(a);
	world.Emplace<CameraComponent>(b).farPlane = 77.0f;

	const auto before = Capture(world, a, "Camera");
	world.TryGet<CameraComponent>(a)->fovDegrees = 33.0f;
	const std::array targets{a, b, without};
	CopyFieldEdits(world, a, targets, services, before);

	CHECK(world.TryGet<CameraComponent>(b)->fovDegrees == doctest::Approx(33.0f));
	CHECK(world.TryGet<CameraComponent>(b)->farPlane == doctest::Approx(77.0f));
	CHECK_FALSE(world.Has<CameraComponent>(without));
}

TEST_CASE("Moving one axis leaves the other axes of the selection alone")
{
	World world;
	ServiceContainer services;
	const Entity a = world.Create();
	const Entity b = world.Create();
	world.Emplace<JointComponent>(a).anchor = {1.0f, 2.0f, 3.0f};
	world.Emplace<JointComponent>(b).anchor = {4.0f, 5.0f, 6.0f};

	const auto before = Capture(world, a, "Joint");
	world.TryGet<JointComponent>(a)->anchor.x = 9.0f;
	world.TryGet<JointComponent>(a)->target = b;
	CopyFieldEdits(world, a, std::array{b}, services, before);

	CHECK(world.TryGet<JointComponent>(b)->anchor == glm::vec3(9.0f, 5.0f, 6.0f));
	// A joint cannot be joined to its own body.
	CHECK_FALSE(world.TryGet<JointComponent>(b)->target.IsValid());
}

TEST_CASE("Removing a component removes it from the selection in one undo step")
{
	World world;
	ServiceContainer services;
	UndoStack undo;
	const Entity a = world.Create();
	const Entity b = world.Create();
	world.Emplace<JointComponent>(a);
	world.Emplace<JointComponent>(b).maxLimit = 4.0f;
	const auto before = Capture(world, a, "Joint");

	undo.BeginGroupKeepingDrag("Edit 2 entities");
	world.Remove<JointComponent>(a);
	undo.Record(std::make_unique<RemoveComponentCommand>(a.id, "Joint", before.front().fields, true));
	CopyComponentRemovals(world, a, std::array{b}, services, before, undo);
	undo.EndGroup();

	CHECK_FALSE(world.Has<JointComponent>(b));
	CHECK(undo.UndoDepth() == 1);
	(void) undo.Undo(world, services);
	CHECK(world.Has<JointComponent>(a));
	REQUIRE(world.Has<JointComponent>(b));
	CHECK(world.TryGet<JointComponent>(b)->maxLimit == doctest::Approx(4.0f));
}

TEST_CASE("A script value, a new script and a removed script reach the selection")
{
	World world;
	const Entity a = world.Create();
	const Entity b = world.Create();
	world.Emplace<ScriptComponent>(a).scripts = {Script("Walker")};
	world.Emplace<ScriptComponent>(b).scripts = {Script("Other"), Script("Walker")};
	world.TryGet<ScriptComponent>(b)->scripts[1].properties["Height"] = Number(7.0f);
	auto& mine = world.TryGet<ScriptComponent>(a)->scripts;
	auto& theirs = world.TryGet<ScriptComponent>(b)->scripts;

	std::optional before{mine};
	mine[0].properties["Speed"] = Number(3.0f);
	std::size_t setOn = 99;
	CopyScriptEdits(world, a, std::array{b}, before, {.onSet = [&](Entity, const std::size_t index, const std::string&, const ScriptPropertyValue&) { setOn = index; }});
	CHECK(theirs[1].properties["Speed"].f4[0] == 3.0f);
	CHECK(theirs[1].properties["Height"].f4[0] == 7.0f);
	CHECK(theirs[0].properties.empty());
	CHECK(setOn == 1);

	before = mine;
	mine.push_back(Script("Jumper"));
	CopyScriptEdits(world, a, std::array{b}, before);
	REQUIRE(theirs.size() == 3);
	CHECK(theirs[2].path == "Jumper");

	before = mine;
	std::erase_if(mine, [](const ScriptEntry& entry) { return entry.path == "Walker"; });
	CopyScriptEdits(world, a, std::array{b}, before);
	REQUIRE(theirs.size() == 2);
	CHECK(theirs[0].path == "Other");
}

TEST_CASE("Dragging a script value is one undo step, and undo restores a missing Script component")
{
	World world;
	ServiceContainer services;
	UndoStack undo;
	const Entity entity = world.Create();
	std::vector<ScriptEntry> scripts{Script("Walker")};
	for (int frame = 1; frame <= 5; ++frame)
	{
		const std::vector<ScriptEntry> before = scripts;
		scripts[0].properties["Speed"] = Number(static_cast<float>(frame));
		undo.RecordScriptEdit(entity.id, before, scripts);
	}
	CHECK(undo.HasUnsavedChanges());
	undo.FlushFieldEdit();
	CHECK(undo.UndoDepth() == 1);

	undo.RecordScriptEdit(entity.id, std::nullopt, scripts);
	undo.FlushFieldEdit();
	world.Emplace<ScriptComponent>(entity).scripts = scripts;
	(void) undo.Undo(world, services);
	CHECK_FALSE(world.Has<ScriptComponent>(entity));
}

TEST_CASE("Edits made while the game runs leave nothing to undo")
{
	UndoStack undo;
	undo.SetRecording(false);
	undo.Record(std::make_unique<RenameCommand>(1, "a", "b"));
	undo.RecordFieldEdit(1, "Camera", "fov", 1.0, 2.0, true);
	undo.RecordScriptEdit(1, std::nullopt, std::vector<ScriptEntry>{});
	undo.FlushFieldEdit();
	CHECK(undo.UndoDepth() == 0);
	CHECK_FALSE(undo.HasUnsavedChanges());
}
