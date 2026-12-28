#include <doctest/doctest.h>
#include <cstddef>
#include "gpu/SpritePass.hpp"
#include "gpu/AsyncRenderLifecycle.hpp"
#include "gpu/MeshPass.hpp"
#include "mesh/MeshVertex.hpp"
#include <limits>
#include <glm/gtc/matrix_transform.hpp>
#include "../../src/engine/webgpu/WebGpuRequirements.hpp"

TEST_CASE("WebGPU 3D adapter contract reports all insufficient limits")
{
	using namespace aether::webgpu;
	const std::array<std::uint64_t, 22> webGpuDefaults{
		4, 1000, 8, 134217728, 268435456, 12, 65536, 16, 16, 8192, 256,
		8, 32, 8, 16, 256, 2048, 256, 256, 64, 16384, 65535
	};
	REQUIRE(kAdapter3DLimits.size() == webGpuDefaults.size());
	for (std::size_t i = 0; i < webGpuDefaults.size(); ++i)
	{
		CHECK(kAdapter3DLimits[i].minimum <= webGpuDefaults[i]);
	}
	for (const auto& limit: kAdapter3DLimits)
	{
		CHECK_FALSE(limit.name.empty());
	}
	CHECK(UnmetAdapter3DLimits([](std::string_view) { return UINT64_MAX; }).empty());
	const auto message = UnmetAdapter3DLimits([](std::string_view name) -> std::uint64_t {
		if (name == "maxTextureDimension2D" || name == "maxBindGroups") { return 1; }
		return UINT64_MAX;
	});
	CHECK(message.find("maxTextureDimension2D") != std::string::npos);
	CHECK(message.find("maxBindGroups") != std::string::npos);
	CHECK(message.find("maxVertexAttributes") == std::string::npos);
}

TEST_CASE("WebGPU requested device limits cover every RGBA mesh vertex attribute")
{
	using namespace aether;
	using namespace aether::webgpu;
	// Both mesh pipelines expose each of these fields as one vertex attribute.
	constexpr std::array attributeOffsets{
		offsetof(MeshVertex, position), offsetof(MeshVertex, color), offsetof(MeshVertex, uv),
		offsetof(MeshVertex, jointIndices), offsetof(MeshVertex, jointWeights), offsetof(MeshVertex, normal),
		offsetof(MeshVertex, tangent), offsetof(MeshVertex, uv2), offsetof(MeshVertex, colorAlpha)
	};
	auto required = [](std::string_view name) -> std::uint64_t {
		for (const auto& limit: kAdapter3DLimits)
		{
			if (limit.name == name) { return limit.minimum; }
		}
		return 0;
	};
	CHECK(required("maxVertexAttributes") >= attributeOffsets.size());
	CHECK(required("maxVertexBufferArrayStride") >= sizeof(MeshVertex));
	CHECK(attributeOffsets.back() + sizeof(float) == sizeof(MeshVertex));
	const auto legacyDevice = UnmetAdapter3DLimits([](std::string_view name) -> std::uint64_t {
		if (name == "maxVertexAttributes") { return 8; }
		if (name == "maxVertexBufferArrayStride") { return 100; }
		return UINT64_MAX;
	});
	CHECK(legacyDevice.find("maxVertexAttributes") != std::string::npos);
	CHECK(legacyDevice.find("maxVertexBufferArrayStride") != std::string::npos);
	CHECK(UnmetAdapter3DLimits([&](std::string_view name) -> std::uint64_t {
		if (name == "maxVertexAttributes") { return attributeOffsets.size(); }
		if (name == "maxVertexBufferArrayStride") { return sizeof(MeshVertex); }
		return UINT64_MAX;
	}).empty());
}

TEST_CASE("WebGPU sprite bounds ordering and asynchronous retirement")
{
	using namespace aether;
	static_assert(sizeof(gpu::SpriteGpuInstance) == 128);
	static_assert(offsetof(gpu::SpriteGpuInstance, color) == 80);
	Render2DFrameData frame;
	for (unsigned i = 0; i < 7; ++i)
	{
		SpriteRenderInstance sprite;
		sprite.entityId = i;
		sprite.textureIndex = i < 4 ? 0 : 1;
		sprite.sortKey = 6 - i;
		frame.sprites.push_back(sprite);
	}
	auto plan = gpu::PlanSpritePass(frame, 2, 16);
	REQUIRE(plan.has_value());
	CHECK(plan->instances.size() == 7);
	CHECK(plan->batches.size() == 4);
	CHECK(plan->instances.front().metadata.y == 6);
	CHECK(plan->batches[0].texture == 1);
	CHECK(plan->batches[0].count == 2);
	CHECK(!gpu::PlanSpritePass(frame, 2, 6));
	CHECK(!gpu::PlanSpritePass(frame, 0, 16));
	frame.sprites[0].blendMode = 99;
	CHECK(!gpu::PlanSpritePass(frame, 2, 16));
	gpu::AsyncRenderLifecycle life;
	CHECK(life.State() == gpu::RenderState::Initializing);
	life.Stop();
	CHECK(!life.Ready());
	CHECK(life.State() == gpu::RenderState::Stopped);
	gpu::AsyncRenderLifecycle live;
	CHECK(live.Ready());
	CHECK(live.Submit());
	CHECK(live.Submit());
	live.Stop();
	CHECK(!live.Submit());
	CHECK(live.State() == gpu::RenderState::Stopping);
	live.Complete();
	CHECK(live.State() == gpu::RenderState::Stopping);
	live.Complete();
	CHECK(live.State() == gpu::RenderState::Stopped);
	gpu::AsyncRenderLifecycle lost;
	CHECK(lost.Ready());
	CHECK(lost.Submit());
	lost.Fail(true);
	CHECK(!lost.Submit());
	lost.Fail();
	lost.Complete();
	CHECK(lost.State() == gpu::RenderState::DeviceLost);
}

TEST_CASE("WebGPU frame capacity opens only when an in-flight submission finishes")
{
	using namespace aether::gpu;
	AsyncRenderLifecycle life;
	CHECK_FALSE(life.CanSubmit(3));
	REQUIRE(life.Ready());
	CHECK_FALSE(life.CanSubmit(0));
	for (unsigned i = 0; i < 3; ++i)
	{
		CHECK(life.CanSubmit(3));
		REQUIRE(life.Submit());
	}
	CHECK_FALSE(life.CanSubmit(3));
	CHECK(life.State() == RenderState::Ready);
	life.Complete();
	CHECK(life.CanSubmit(3));
	REQUIRE(life.Submit());
	CHECK_FALSE(life.CanSubmit(3));
	life.Stop();
	life.Complete();
	CHECK_FALSE(life.CanSubmit(3));
	life.Complete();
	life.Complete();
	CHECK(life.State() == RenderState::Stopped);
	CHECK_FALSE(life.CanSubmit(3));
	AsyncRenderLifecycle lost;
	REQUIRE(lost.Ready());
	REQUIRE(lost.Submit());
	lost.Fail(true);
	lost.Complete();
	CHECK_FALSE(lost.CanSubmit(3));
	CHECK(lost.State() == RenderState::DeviceLost);
}

TEST_CASE("Portable sprite batches isolate display space UI from HDR scene draws")
{
	using namespace aether;
	Render2DFrameData frame;
	frame.sprites.push_back({.sortKey = 0});
	frame.sprites.push_back({.sortKey = 1, .flags = SpriteInstanceFlags::DisplaySpace});
	frame.sprites.push_back({.sortKey = 2, .flags = SpriteInstanceFlags::DisplaySpace});
	auto plan = gpu::PlanSpritePass(frame, 1024, 65536);
	REQUIRE(plan);
	REQUIRE(plan->batches.size() == 2);
	CHECK_FALSE(plan->batches[0].displaySpace);
	CHECK(plan->batches[0].count == 1);
	CHECK(plan->batches[1].displaySpace);
	CHECK(plan->batches[1].count == 2);
	CHECK(plan->batches[1].first == 1);
}

TEST_CASE("Portable mesh frames validate transforms and preserve draw order")
{
	using namespace aether;
	Render3DFrameData frame;
	frame.meshes.push_back({.world = glm::scale(glm::mat4(1), glm::vec3(-2, 4, 0.5f)), .color = {1, 0, 0, 1}, .mesh = 7});
	frame.meshes.push_back({.color = {0, 0, 1, 1}, .mesh = 3});
	const auto planned = gpu::PlanMeshPass(frame);
	REQUIRE(planned);
	CHECK(planned->size() == 2);
	CHECK(planned->at(0).normal0.x == doctest::Approx(-0.5f));
	CHECK(planned->at(0).normal1.y == doctest::Approx(0.25f));
	CHECK(planned->at(0).normal2.z == doctest::Approx(2));
	CHECK((planned->at(0).metadata.w & gpu::kMeshMirrored) != 0);
	CHECK(planned->at(1).color.b == 1);
	CHECK_FALSE(gpu::PlanMeshPass(frame, 1));
	frame.meshes[0].world[0][0] = 0;
	CHECK_FALSE(gpu::PlanMeshPass(frame));
	frame.meshes[0].world = glm::mat4(1);
	frame.meshes[0].world[3][3] = 0;
	CHECK_FALSE(gpu::PlanMeshPass(frame));
	frame.meshes[0].world = glm::mat4(1);
	frame.meshes[0].world[2][1] = std::numeric_limits<float>::quiet_NaN();
	CHECK_FALSE(gpu::PlanMeshPass(frame));
	frame.meshes[0].world = glm::mat4(1);
	frame.meshes[0].color.g = std::numeric_limits<float>::infinity();
	CHECK_FALSE(gpu::PlanMeshPass(frame));
	CHECK(gpu::PlanMeshPass(Render3DFrameData{}));
}

TEST_CASE("Portable mesh materials retain factors and owned skin palette bounds")
{
	using namespace aether;
	static_assert(sizeof(gpu::MeshGpuInstance) == 192);
	static_assert(offsetof(gpu::MeshGpuInstance, metadata) == 176);
	Render3DFrameData frame;
	MeshRenderInstance mesh;
	mesh.color = {0.5f, 1, 1, 0.8f};
	mesh.material.baseColorFactor = {0.4f, 0.2f, 1, 0.5f};
	mesh.material.emissiveFactor = {1, 2, 3};
	mesh.material.alphaMask = true;
	mesh.material.modulateVertexColor = true;
	mesh.material.uvScroll = {0.5f, -1};
	mesh.material.distanceFade = {28, 45};
	mesh.skinMatrices = {glm::mat4(1), glm::mat4(2)};
	mesh.skinMatrices[1][3][3] = 1;
	frame.meshes = {mesh, mesh};
	auto plan = gpu::PlanMeshPass(frame);
	REQUIRE(plan);
	CHECK(plan->at(0).color.r == doctest::Approx(0.2f));
	CHECK(plan->at(0).color.a == doctest::Approx(0.4f));
	CHECK(plan->at(0).emissiveRoughness.z == 3);
	CHECK(plan->at(0).metadata.w == (GpuMaterial::kAlphaMask | GpuMaterial::kModulateVertexColor));
	CHECK(plan->at(1).metadata.y == 2);
	CHECK(plan->at(1).metadata.z == 2);
	CHECK(plan->at(0).uvScroll.y == -1);
	CHECK(plan->at(0).uvScroll.z == 28);
	CHECK(plan->at(0).uvScroll.w == 45);
	mesh.material.anime.emplace();
	mesh.material.anime->role = AnimeMaterialRole::Hair;
	plan = gpu::PlanMeshPass(Render3DFrameData{.meshes = {mesh}});
	REQUIRE(plan);
	CHECK((plan->at(0).metadata.w & GpuMaterial::kAnime) != 0u);
	mesh.material.anime->outlineWidthPixels = -1.0f;
	CHECK_FALSE(gpu::PlanMeshPass(Render3DFrameData{.meshes = {mesh}}));
	mesh.material.anime->outlineWidthPixels = 1.25f;
	CHECK(frame.meshes[0].textures[0] == UINT32_MAX);
	CHECK(gpu::ValidMeshSkinInfluences({0, 1, 0, 0}, {0.25f, 0.75f, 0, 0}, 2));
	CHECK(gpu::ValidMeshSkinInfluences({0, UINT32_MAX, 0, 0}, {1, 0, 0, 0}, 2));
	CHECK_FALSE(gpu::ValidMeshSkinInfluences({0, UINT32_MAX, 0, 0}, {0.5f, 0.5f, 0, 0}, 2));
	CHECK_FALSE(gpu::ValidMeshSkinInfluences({0, 0, 0, 0}, {1, 1, 0, 0}, 1));
	CHECK_FALSE(gpu::ValidMeshSkinInfluences({0, 0, 0, 0}, {-1, 2, 0, 0}, 1));
	// Cooked static geometry may carry no influences; a palette draw cannot use it.
	CHECK(gpu::ValidMeshSkinInfluences({0, 0, 0, 0}, {0, 0, 0, 0}, 1, false));
	CHECK_FALSE(gpu::ValidMeshSkinInfluences({0, 0, 0, 0}, {0, 0, 0, 0}, 1));
	CHECK_FALSE(gpu::ValidMeshSkinInfluences({0, 0, 0, 0}, {0.25f, 0, 0, 0}, 1, false));
	CHECK(gpu::ValidMeshSkinInfluences({UINT32_MAX, 1, 0, 0}, {0, 0, 0, 0}, 1, false));
	CHECK(gpu::ValidMeshSkinInfluences({UINT32_MAX, 1, 0, 0}, {1, 0, 0, 0}, 1, false));
	CHECK_FALSE(gpu::ValidMeshSkinInfluences({UINT32_MAX, 1, 0, 0}, {1, 0, 0, 0}, 1));
	CHECK_FALSE(gpu::ValidMeshSkinInfluences({UINT32_MAX, 1, 0, 0}, {0, 0, 0, 0}, 1));
	frame.meshes[0].skinMatrices.resize(257, glm::mat4(1));
	CHECK_FALSE(gpu::PlanMeshPass(frame));
	frame.meshes[0] = mesh;
	frame.meshes[0].skinMatrices[0][0][0] = std::numeric_limits<float>::infinity();
	CHECK_FALSE(gpu::PlanMeshPass(frame));
	frame.meshes[0] = mesh;
	frame.meshes[0].material.alphaCutoff = std::numeric_limits<float>::quiet_NaN();
	CHECK_FALSE(gpu::PlanMeshPass(frame));
	frame.meshes[0] = mesh;
	frame.meshes[0].material.additiveBlend = true;
	CHECK_FALSE(gpu::PlanMeshPass(frame));
	frame.meshes[0].material.alphaBlend = true;
	CHECK(gpu::PlanMeshPass(frame));
	frame.meshes.assign(257, MeshRenderInstance{});
	for (auto& instance: frame.meshes)
	{
		instance.skinMatrices.assign(256, glm::mat4(1));
	}
	CHECK_FALSE(gpu::PlanMeshPass(frame));
}

TEST_CASE("Portable transparent mesh sorting is stable and preserves authored opaque order")
{
	using namespace aether;
	Render3DFrameData frame;
	for (unsigned i = 0; i < 6; ++i)
	{
		MeshRenderInstance mesh;
		mesh.world = glm::translate(glm::mat4(1), glm::vec3(0, 0, i == 5 ? -2 : -float(i)));
		mesh.material.alphaBlend = i % 2 == 1;
		frame.meshes.push_back(mesh);
	}
	const auto order = gpu::MeshDrawOrder(frame, glm::mat4(1));
	CHECK(order == std::vector<std::uint32_t>{0, 2, 4, 3, 5, 1});
	frame.meshes[5].world = frame.meshes[3].world;
	CHECK(gpu::MeshDrawOrder(frame, glm::mat4(1)) == std::vector<std::uint32_t>{0, 2, 4, 3, 5, 1});
}

TEST_CASE("WebGPU repeated material textures share frame bindings without merging instance factors")
{
	using namespace aether;
	Render3DFrameData frame;
	for (std::uint32_t index = 0; index < 2500; ++index)
	{
		MeshRenderInstance mesh;
		mesh.mesh = index;
		mesh.textures = {index % 8, 11, 12, 13, 14};
		mesh.color = glm::vec4(static_cast<float>(index) / 2500.0f, 0.5f, 0.25f, 1.0f);
		mesh.material.roughnessFactor = static_cast<float>(index % 10) / 10.0f;
		frame.meshes.push_back(mesh);
	}
	const auto plan = gpu::PlanMeshMaterialBindings(frame);
	REQUIRE(plan.bindings.size() == frame.meshes.size());
	CHECK(plan.textures.size() == 8);
	for (std::size_t index = 0; index < frame.meshes.size(); ++index)
	{
		REQUIRE(plan.bindings[index] < plan.textures.size());
		CHECK(plan.textures[plan.bindings[index]] == frame.meshes[index].textures);
	}
	CHECK(plan.bindings[0] == plan.bindings[8]);
	const auto instances = gpu::PlanMeshPass(frame);
	REQUIRE(instances.has_value());
	CHECK(instances->at(0).color != instances->at(8).color);
	CHECK(instances->at(0).emissiveRoughness.w != instances->at(8).emissiveRoughness.w);
}

TEST_CASE("WebGPU material binding identity includes every texture and is local to each frame")
{
	using namespace aether;
	Render3DFrameData frame;
	frame.meshes.emplace_back(); // All five bindings use the white fallback.
	frame.meshes.emplace_back();
	for (std::size_t channel = 0; channel < 5; ++channel)
	{
		MeshRenderInstance changed;
		changed.textures[channel] = 37;
		frame.meshes.push_back(changed);
	}
	const auto plan = gpu::PlanMeshMaterialBindings(frame);
	REQUIRE(plan.textures.size() == 6);
	CHECK(plan.bindings[0] == plan.bindings[1]);
	for (std::size_t channel = 0; channel < 5; ++channel)
	{
		CHECK(plan.bindings[channel + 2] != plan.bindings[0]);
		for (std::size_t other = channel + 1; other < 5; ++other)
		{
			CHECK(plan.bindings[channel + 2] != plan.bindings[other + 2]);
		}
	}
	Render3DFrameData next;
	next.meshes.push_back(frame.meshes.back());
	const auto nextPlan = gpu::PlanMeshMaterialBindings(next);
	CHECK(nextPlan.textures.size() == 1);
	CHECK(nextPlan.bindings == std::vector<std::uint32_t>{0});
	CHECK(gpu::PlanMeshMaterialBindings(Render3DFrameData{}).bindings.empty());
}

TEST_CASE("Shadow mesh clipping retains off-camera casters inside the light")
{
	using namespace aether;
	using namespace aether::gpu;
	const auto light = MeshClipPlanes(glm::mat4(1.0f));
	const auto camera = MeshClipPlanes(glm::transpose(glm::translate(glm::mat4(1.0f), glm::vec3(-10, 0, 0))));
	MeshRenderInstance instance;
	instance.world = glm::translate(glm::mat4(1.0f), glm::vec3(0, 0, 0.5f));
	const auto bounds = MeshWorldVisibilityBounds(instance, glm::vec3(-0.1f), glm::vec3(0.1f));
	CHECK_FALSE(MeshBoundsIntersectPlanes(bounds, camera));
	CHECK(MeshIntersectsShadowPlanes(instance, glm::vec3(-0.1f), glm::vec3(0.1f), light));
	instance.world[3].x = 4.0f;
	CHECK_FALSE(MeshIntersectsShadowPlanes(instance, glm::vec3(-0.1f), glm::vec3(0.1f), light));
	instance.world[3] = glm::vec4(0, 0, -2, 1);
	CHECK_FALSE(MeshIntersectsShadowPlanes(instance, glm::vec3(-0.1f), glm::vec3(0.1f), light));
	instance.world[3].z = 3;
	CHECK_FALSE(MeshIntersectsShadowPlanes(instance, glm::vec3(-0.1f), glm::vec3(0.1f), light));
	// An overlapping bound is retained even though its centre is outside the light.
	instance.world[3] = glm::vec4(1.15f, 0, 0.5f, 1);
	CHECK(MeshIntersectsShadowPlanes(instance, glm::vec3(-0.1f), glm::vec3(0.1f), light));
}

TEST_CASE("Grass tile visibility uses the tile sphere plus far-width widening")
{
	using namespace aether;
	using namespace aether::gpu;
	MeshRenderInstance instance;
	instance.material.grass = true;
	instance.grassTile = 3;
	instance.grassBounds = {1, 0.5f, 2, 1.5f};
	instance.world = glm::translate(glm::mat4(1.0f), glm::vec3(10, 0, 0));
	// Mesh bounds are ignored for tiles
	const auto narrow = MeshWorldVisibilityBounds(instance, glm::vec3(-100), glm::vec3(100));
	CHECK(narrow.center == glm::vec3(11, 0.5f, 2));
	CHECK(narrow.extent == glm::vec3(1.5f));
	instance.material.grassParams = {0.2f, 10, 3, 1};
	// Half of 0.2 m per side times the far width of 3
	CHECK(MeshWorldVisibilityBounds(instance, {}, {}).extent.x == doctest::Approx(1.8f));
	instance.world = glm::scale(instance.world, glm::vec3(2));
	CHECK(MeshWorldVisibilityBounds(instance, {}, {}).extent.x == doctest::Approx(3.6f));
}

TEST_CASE("Mesh clipping bounds contain rotated nonuniform mirrored transforms")
{
	using namespace aether;
	using namespace aether::gpu;
	MeshRenderInstance instance;
	instance.world = glm::translate(glm::mat4(1.0f), glm::vec3(2, -1, 0.5f))
		* glm::rotate(glm::mat4(1.0f), 0.73f, glm::normalize(glm::vec3(1, 2, 3)))
		* glm::scale(glm::mat4(1.0f), glm::vec3(-2, 0.5f, 3));
	const glm::vec3 minimum(-1, -2, -0.4f), maximum(0.7f, 1, 2);
	const auto bounds = MeshWorldVisibilityBounds(instance, minimum, maximum);
	glm::vec3 actualMin(std::numeric_limits<float>::max()), actualMax(std::numeric_limits<float>::lowest());
	for (unsigned corner = 0; corner < 8; ++corner)
	{
		const glm::vec3 local(corner & 1 ? maximum.x : minimum.x, corner & 2 ? maximum.y : minimum.y, corner & 4 ? maximum.z : minimum.z);
		const auto point = glm::vec3(instance.world * glm::vec4(local, 1));
		actualMin = glm::min(actualMin, point);
		actualMax = glm::max(actualMax, point);
	}
	for (unsigned axis = 0; axis < 3; ++axis)
	{
		CHECK(bounds.center[axis] - bounds.extent[axis] == doctest::Approx(actualMin[axis] - 0.1f));
		CHECK(bounds.center[axis] + bounds.extent[axis] == doctest::Approx(actualMax[axis] + 0.1f));
	}
}

TEST_CASE("Shadow bounds retain wind and unknown vertex deformations")
{
	using namespace aether;
	using namespace aether::gpu;
	const auto planes = MeshClipPlanes(glm::mat4(1.0f));
	MeshRenderInstance instance;
	instance.world = glm::translate(glm::mat4(1.0f), glm::vec3(2, 0, 0.5f));
	const glm::vec3 minimum(-0.1f, 0, -0.1f), maximum(0.1f, 1, 0.1f);
	CHECK_FALSE(MeshIntersectsShadowPlanes(instance, minimum, maximum, planes));
	// A grass tile's sphere already includes the blades' wind lean
	instance.grassTile = 0;
	instance.grassBounds = {-0.9f, 0.5f, 0, 1.35f};
	CHECK(MeshIntersectsShadowPlanes(instance, minimum, maximum, planes));
	instance.grassTile = UINT32_MAX;
	instance.skinMatrices.emplace_back(1.0f);
	CHECK(MeshIntersectsShadowPlanes(instance, minimum, maximum, planes));
	instance.skinMatrices.clear();
	instance.customShaderSlot = 0;
	CHECK(MeshIntersectsShadowPlanes(instance, minimum, maximum, planes));
	instance.customShaderSlot = UINT32_MAX;
	instance.proceduralKind = 1;
	CHECK(MeshIntersectsShadowPlanes(instance, minimum, maximum, planes));
	instance.proceduralKind = 0;
	CHECK_FALSE(MeshIntersectsShadowPlanes(instance, minimum, maximum, planes));
}
