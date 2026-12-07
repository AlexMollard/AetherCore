#include <doctest/doctest.h>

#include <algorithm>

#include "scene/Components.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/CameraComponents.hpp"
#include "scene/World.hpp"

using namespace aether;

namespace
{
    bool Alive(World& world, Entity e)
    {
        return world.GetRegistry().valid(World::ToEntt(e));
    }

    bool HasChild(World& world, Entity parent, Entity child)
    {
        const auto* h = world.TryGet<HierarchyComponent>(parent);
        if (!h)
        {
            return false;
        }
        return std::find(h->children.begin(), h->children.end(), child) != h->children.end();
    }

    World MakeWorld()
    {
        return World{};
    }
}

TEST_CASE("LOD levels select exclusive bands independently for each viewing camera")
{
	World world;
	const auto nearRoot = world.Create(), farRoot = world.Create(), mesh = world.Create();
	world.Emplace<TransformComponent>(nearRoot).localToWorld[3] = glm::vec4(10, 0, 0, 1);
	world.Emplace<TransformComponent>(farRoot).localToWorld[3] = glm::vec4(10, 0, 0, 1);
	world.Emplace<LodLevelComponent>(nearRoot) = {0, 20, {0, 0, 0}};
	world.Emplace<LodLevelComponent>(farRoot) = {20, 0, {0, 0, 0}};
	REQUIRE(ecs::SetParent(world, mesh, nearRoot));
	for (const float distance: {0.0f, 19.999f, 20.0f, 20.001f, 100.0f})
	{
		const glm::vec3 eye(10 + distance, 0, 0);
		const bool near = ecs::LodIncludesEntity(world, mesh, eye);
		const bool far = ecs::LodIncludesEntity(world, farRoot, eye);
		CHECK(near != far);
		CHECK(near == (distance < 20));
	}
	CHECK(ecs::LodIncludesEntity(world, mesh, {10, 0, 0}));
	CHECK_FALSE(ecs::LodIncludesEntity(world, mesh, {40, 0, 0}));
	CHECK(ecs::LodIncludesEntity(world, mesh, {10, 0, 0}));
	CHECK_FALSE(world.Has<DisabledComponent>(nearRoot));
}

TEST_CASE("LOD anchors transform once and invalid ranges never submit a representation")
{
	World world;
	const auto entity = world.Create();
	auto& transform = world.Emplace<TransformComponent>(entity).localToWorld;
	transform[0].x = 2;
	transform[3] = glm::vec4(100, 0, 0, 1);
	auto& lod = world.Emplace<LodLevelComponent>(entity);
	lod = {10, 20, {5, 0, 0}};
	CHECK(ecs::LodIncludesEntity(world, entity, {120, 0, 0}));
	CHECK_FALSE(ecs::LodIncludesEntity(world, entity, {119, 0, 0}));
	CHECK_FALSE(ecs::LodIncludesEntity(world, entity, {130, 0, 0}));
	lod.maxDistance = 5;
	CHECK_FALSE(ecs::LodIncludesEntity(world, entity, {120, 0, 0}));
	lod = {};
	CHECK(ecs::LodIncludesEntity(world, entity, {10000, 0, 0}));
}

TEST_CASE("LOD nested levels and corrupt parent cycles remain bounded")
{
	World world;
	const auto root = world.Create(), child = world.Create();
	world.Emplace<TransformComponent>(root);
	world.Emplace<LodLevelComponent>(root, LodLevelComponent{0, 40});
	world.Emplace<TransformComponent>(child);
	world.Emplace<LodLevelComponent>(child, LodLevelComponent{10, 30});
	REQUIRE(ecs::SetParent(world, child, root));
	CHECK_FALSE(ecs::LodIncludesEntity(world, child, {5, 0, 0}));
	CHECK(ecs::LodIncludesEntity(world, child, {20, 0, 0}));
	CHECK_FALSE(ecs::LodIncludesEntity(world, child, {35, 0, 0}));
	world.Get<HierarchyComponent>(root).parent = child;
	CHECK_FALSE(ecs::LodIncludesEntity(world, child, {20, 0, 0}));
}

TEST_CASE("Camera render roots isolate nested meshes without mutating world visibility")
{
	World world;
	const Entity camera = world.Create(), root = world.Create(), child = world.Create(), grandchild = world.Create(), sibling = world.Create();
	REQUIRE(ecs::SetParent(world, child, root));
	REQUIRE(ecs::SetParent(world, grandchild, child));
	world.Emplace<CameraComponent>(camera).backingCamera = 17;
	world.Emplace<MeshRendererComponent>(sibling).visible = false;
	CHECK_FALSE(ecs::CameraRenderRoot(world, camera).IsValid());
	CHECK(ecs::CameraIncludesEntity(world, {}, sibling));
	world.Get<CameraComponent>(camera).renderRoot = root;
	CHECK(ecs::CameraRenderRootForBacking(world, 17) == root);
	CHECK_FALSE(ecs::CameraRenderRootForBacking(world, 18).IsValid());
	CHECK(ecs::CameraIncludesEntity(world, root, root));
	CHECK(ecs::CameraIncludesEntity(world, root, grandchild));
	CHECK_FALSE(ecs::CameraIncludesEntity(world, root, sibling));
	CHECK(ecs::CameraIncludesEntity(world, root, sibling, true));
	CHECK_FALSE(world.Get<MeshRendererComponent>(sibling).visible);
	world.Get<CameraComponent>(camera).renderRoot = {};
	CHECK(ecs::CameraIncludesEntity(world, ecs::CameraRenderRoot(world, camera), sibling));
	CHECK_FALSE(world.Get<MeshRendererComponent>(sibling).visible);
	const Entity destroyed = world.Create();
	world.Get<CameraComponent>(camera).renderRoot = destroyed;
	world.Destroy(destroyed);
	CHECK(ecs::CameraRenderRoot(world, camera) == destroyed);
	CHECK_FALSE(ecs::CameraIncludesEntity(world, destroyed, sibling));
}

TEST_CASE("A camera render texture is live only on an enabled, active camera with a supported size")
{
	World world;
	const Entity camera = world.Create(), parent = world.Create(), plain = world.Create();
	CHECK(ecs::ActiveCameraRenderTexture(world, {}) == nullptr);
	CHECK(ecs::ActiveCameraRenderTexture(world, camera) == nullptr);
	auto& target = world.Emplace<CameraRenderTextureComponent>(camera);
	target.width = 128;
	target.height = 64;
	CHECK(ecs::ActiveCameraRenderTexture(world, camera) == nullptr); // Not a camera yet.
	world.Emplace<CameraComponent>(camera);
	CHECK(ecs::ActiveCameraRenderTexture(world, camera) == &target);
	target.height = 0;
	CHECK(ecs::ActiveCameraRenderTexture(world, camera) == nullptr);
	target.height = CameraRenderTextureComponent::kMaxSize + 1;
	CHECK(ecs::ActiveCameraRenderTexture(world, camera) == nullptr);
	CHECK(ecs::RequestedCameraRenderTexture(world, camera) == nullptr); // Bad sizes own nothing.
	target.height = 64;
	target.active = false;
	CHECK(ecs::ActiveCameraRenderTexture(world, camera) == nullptr);
	CHECK(ecs::RequestedCameraRenderTexture(world, camera) == &target); // Paused keeps its texture.
	target.active = true;
	REQUIRE(ecs::SetParent(world, camera, parent));
	world.Emplace<DisabledComponent>(parent);
	CHECK(ecs::ActiveCameraRenderTexture(world, camera) == nullptr);
	CHECK(ecs::RequestedCameraRenderTexture(world, camera) == &target);
	world.GetRegistry().remove<DisabledComponent>(World::ToEntt(parent));
	CHECK(ecs::ActiveCameraRenderTexture(world, camera) != nullptr);
	world.Destroy(camera);
	CHECK(ecs::ActiveCameraRenderTexture(world, camera) == nullptr);
	CHECK(ecs::RequestedCameraRenderTexture(world, camera) == nullptr);
	CHECK(ecs::ActiveCameraRenderTexture(world, plain) == nullptr);
}

TEST_CASE("Camera render-root ancestry rejects corrupt cycles and invalid entity handles")
{
	World world;
	const Entity a = world.Create(), b = world.Create(), other = world.Create();
	world.Emplace<HierarchyComponent>(a).parent = b;
	world.Emplace<HierarchyComponent>(b).parent = a;
	CHECK(ecs::CameraIncludesEntity(world, a, b));
	CHECK_FALSE(ecs::CameraIncludesEntity(world, other, a));
	CHECK_FALSE(ecs::CameraIncludesEntity(world, other, {}));
	world.Get<HierarchyComponent>(a).parent = {};
	world.Get<HierarchyComponent>(b).parent = {};
}

TEST_CASE("SetParent links both sides and emplaces components on demand") {
    World world = MakeWorld();
    Entity parent = world.Create();
    Entity child = world.Create();

    CHECK(ecs::SetParent(world, child, parent));
    CHECK(world.Get<HierarchyComponent>(child).parent == parent);
    CHECK(HasChild(world, parent, child));
}

TEST_CASE("SetParent reparents: child leaves the old parent's list") {
    World world = MakeWorld();
    Entity a = world.Create();
    Entity b = world.Create();
    Entity child = world.Create();

    REQUIRE(ecs::SetParent(world, child, a));
    CHECK(ecs::SetParent(world, child, b));

    CHECK(world.Get<HierarchyComponent>(child).parent == b);
    CHECK(!HasChild(world, a, child));
    CHECK(HasChild(world, b, child));
}

TEST_CASE("SetParent rejects self-parenting and cycles without mutating") {
    World world = MakeWorld();
    Entity a = world.Create();
    Entity b = world.Create();
    Entity c = world.Create();
    REQUIRE(ecs::SetParent(world, b, a));
    REQUIRE(ecs::SetParent(world, c, b));

    CHECK(!ecs::SetParent(world, a, a));
    CHECK(!ecs::SetParent(world, a, c));
    CHECK(!ecs::SetParent(world, b, c));

    CHECK(world.Get<HierarchyComponent>(b).parent == a);
    CHECK(world.Get<HierarchyComponent>(c).parent == b);
    CHECK(!world.TryGet<HierarchyComponent>(a)->parent.IsValid());
    CHECK(HasChild(world, a, b));
    CHECK(HasChild(world, b, c));
}

TEST_CASE("IsAncestor: self, chain, and unrelated") {
    World world = MakeWorld();
    Entity a = world.Create();
    Entity b = world.Create();
    Entity c = world.Create();
    Entity stranger = world.Create();
    REQUIRE(ecs::SetParent(world, b, a));
    REQUIRE(ecs::SetParent(world, c, b));

    CHECK(ecs::IsAncestor(world, c, c));
    CHECK(ecs::IsAncestor(world, c, a));
    CHECK(!ecs::IsAncestor(world, a, c));
    CHECK(!ecs::IsAncestor(world, c, stranger));
}

TEST_CASE("Detach: explicit DetachFromParent and SetParent to null both root the child") {
    World world = MakeWorld();
    Entity parent = world.Create();
    Entity c1 = world.Create();
    Entity c2 = world.Create();
    REQUIRE(ecs::SetParent(world, c1, parent));
    REQUIRE(ecs::SetParent(world, c2, parent));

    ecs::DetachFromParent(world, c1);
    CHECK(!world.Get<HierarchyComponent>(c1).parent.IsValid());
    CHECK(!HasChild(world, parent, c1));
    CHECK(HasChild(world, parent, c2));

    CHECK(ecs::SetParent(world, c2, Entity{}));
    CHECK(!world.Get<HierarchyComponent>(c2).parent.IsValid());
    CHECK(world.Get<HierarchyComponent>(parent).children.empty());
}

TEST_CASE("DestroyHierarchy destroys the whole subtree and tidies the parent link") {
    World world = MakeWorld();
    Entity root = world.Create();
    Entity mid = world.Create();
    Entity leafA = world.Create();
    Entity leafB = world.Create();
    Entity sibling = world.Create();
    REQUIRE(ecs::SetParent(world, mid, root));
    REQUIRE(ecs::SetParent(world, leafA, mid));
    REQUIRE(ecs::SetParent(world, leafB, mid));
    REQUIRE(ecs::SetParent(world, sibling, root));

    ecs::DestroyHierarchy(world, mid);

    CHECK(!Alive(world, mid));
    CHECK(!Alive(world, leafA));
    CHECK(!Alive(world, leafB));
    CHECK(Alive(world, root));
    CHECK(Alive(world, sibling));
    CHECK(!HasChild(world, root, mid));
    CHECK(HasChild(world, root, sibling));
}

TEST_CASE("DestroyHierarchy on an entity without HierarchyComponent just destroys it") {
    World world = MakeWorld();
    Entity lone = world.Create();

    ecs::DestroyHierarchy(world, lone);
    CHECK(!Alive(world, lone));
}

TEST_CASE("World::Destroy destroys the subtree and leaves no stale parent handles") {
    World world = MakeWorld();
    Entity root = world.Create();
    Entity doomed = world.Create();
    Entity child = world.Create();
    Entity grandchild = world.Create();
    Entity sibling = world.Create();
    REQUIRE(ecs::SetParent(world, doomed, root));
    REQUIRE(ecs::SetParent(world, child, doomed));
    REQUIRE(ecs::SetParent(world, grandchild, child));
    REQUIRE(ecs::SetParent(world, sibling, root));

    world.Destroy(doomed);

    CHECK(!Alive(world, doomed));
    CHECK(!Alive(world, child));
    CHECK(!Alive(world, grandchild));
    CHECK(Alive(world, root));
    CHECK(Alive(world, sibling));
    CHECK(!HasChild(world, root, doomed));
    CHECK(HasChild(world, root, sibling));

    bool staleParent = false;
    world.View<HierarchyComponent>().each([&](const HierarchyComponent& h) {
        staleParent = staleParent || (h.parent.IsValid() && !Alive(world, h.parent));
    });
    CHECK_FALSE(staleParent);

    // The destroyed subtree must not leak into the root list either.
    const auto& roots = world.Roots();
    CHECK(std::find(roots.begin(), roots.end(), doomed) == roots.end());
    CHECK(std::find(roots.begin(), roots.end(), child) == roots.end());
}
