#include <doctest/doctest.h>
#include "rendering/AnimJobDedupe.hpp"
#include "rendering/RenderQueue.hpp"
#include "scene/Components.hpp"

#include <cstring>
#include <memory>
#include <vector>

using namespace aether;
using namespace aether::render_queue_anim;

namespace
{
	const int kDbA = 1;
	const int kDbB = 2;

	SampleKey Key(const void* db, std::uint32_t clip, float time)
	{
		return SampleKey{.db = db, .dbGeneration = 1, .clip = clip, .time = time};
	}

	// What SkinningJobs does per mesh: reuse the job an equal key already owns, else add one.
	std::uint32_t FindOrAdd(DedupeTable<SampleKey>& table, const SampleKey& key)
	{
		const std::uint32_t found = table.Find(key);
		return found != DedupeTable<SampleKey>::kNone ? found : table.Add(key);
	}
} // namespace

TEST_CASE("Draws sharing one animator state share one sample job")
{
	// A chicken: seven child meshes, each drawn once per queue, all carrying the same state.
	DedupeTable<SampleKey> table;
	for (int draw = 0; draw < 7; ++draw)
	{
		CHECK(FindOrAdd(table, Key(&kDbA, 3, 1.25f)) == 0u);
	}
	CHECK(table.Size() == 1u);
}

TEST_CASE("Distinct animator states get distinct sample jobs")
{
	DedupeTable<SampleKey> table;
	const std::uint32_t base = FindOrAdd(table, Key(&kDbA, 3, 1.25f));
	const std::uint32_t otherTime = FindOrAdd(table, Key(&kDbA, 3, 1.5f));
	const std::uint32_t otherClip = FindOrAdd(table, Key(&kDbA, 4, 1.25f));
	const std::uint32_t otherDb = FindOrAdd(table, Key(&kDbB, 3, 1.25f));
	SampleKey fading = Key(&kDbA, 3, 1.25f);
	const std::vector<AnimationBlend> blends{{.clipIndex = 1, .time = 0.5f, .weight = 0.3f}};
	fading.blends = blends;
	const std::uint32_t otherFade = FindOrAdd(table, fading);
	SampleKey masked = fading;
	auto maskedBlends = blends;
	maskedBlends[0].mask = std::make_shared<const NodeMask>(3, 7u);
	masked.blends = maskedBlends;
	const std::uint32_t otherMask = FindOrAdd(table, masked);
	CHECK(table.Size() == 6u);
	CHECK(std::vector{base, otherTime, otherClip, otherDb, otherFade, otherMask} == std::vector{0u, 1u, 2u, 3u, 4u, 5u});
	// Each mesh of a character builds its own mask; equal ones still share the job.
	auto sameMask = blends;
	sameMask[0].mask = std::make_shared<const NodeMask>(3, 7u);
	masked.blends = sameMask;
	CHECK(table.Find(masked) == otherMask);
	// Every key still resolves to its own job afterwards.
	CHECK(table.Find(Key(&kDbA, 4, 1.25f)) == otherClip);
	CHECK(table.Find(fading) == otherFade);
}

TEST_CASE("Blends are written with their masks behind them, where their addresses point")
{
	using Entry = AnimationContracts::AnimationBlendEntry;
	constexpr std::uint64_t kAddress = 0x1000;
	const std::vector<AnimationBlend> blends{
		{.clipIndex = 1, .time = 0.5f, .weight = 0.3f, .mask = std::make_shared<const NodeMask>(NodeMask{1, 2, 3, 4, 5, 6, 7, 8, 9})},
		{.clipIndex = 2, .time = 0.75f},
		{.clipIndex = 3, .mask = std::make_shared<const NodeMask>(NodeMask{42})},
	};
	REQUIRE(BlendSlots(blends) == 3 + 2 + 1);
	std::vector<Entry> buffer(BlendSlots(blends));
	WriteBlends(blends, buffer.data(), kAddress);
	const auto word = [&](const Entry& entry, std::size_t index)
	{
		std::uint32_t value = 0;
		std::memcpy(&value, reinterpret_cast<const std::byte*>(buffer.data()) + (entry.maskAddr - kAddress) + index * sizeof(value), sizeof(value));
		return value;
	};
	CHECK(buffer[0].weight == 0.3f);
	CHECK(buffer[0].maskWords == 9u);
	CHECK(word(buffer[0], 0) == 1u);
	CHECK(word(buffer[0], 8) == 9u);
	CHECK(buffer[1].clipIndex == 2u);
	CHECK(buffer[1].maskWords == 0u);
	CHECK(buffer[2].maskWords == 1u);
	CHECK(word(buffer[2], 0) == 42u);
}

TEST_CASE("Per-instance node overrides keep their own sample job")
{
	// Two instances in the same clip at the same time, one of them ragdolled: the ragdoll's
	// bones must not leak onto the other, and a bit-identical override set may share.
	std::vector<AnimationContracts::RagdollOverrideEntry> ragdoll(2);
	ragdoll[0].nodeIndex = 5;
	ragdoll[0].transform[3] = glm::vec4(0.0f, 1.0f, 0.0f, 1.0f);
	ragdoll[1].nodeIndex = 6;
	ragdoll[1].kind = AnimationContracts::kNodeOverrideLocalRotation;
	std::vector<AnimationContracts::RagdollOverrideEntry> moved = ragdoll;
	moved[0].transform[3].y = 1.5f;
	const std::vector<AnimationContracts::RagdollOverrideEntry> sameAsRagdoll = ragdoll;

	DedupeTable<SampleKey> table;
	SampleKey plain = Key(&kDbA, 0, 2.0f);
	SampleKey a = plain;
	a.overrides = ragdoll;
	SampleKey b = plain;
	b.overrides = moved;
	SampleKey c = plain;
	c.overrides = sameAsRagdoll;
	const std::uint32_t plainJob = FindOrAdd(table, plain);
	const std::uint32_t aJob = FindOrAdd(table, a);
	const std::uint32_t bJob = FindOrAdd(table, b);
	CHECK(plainJob != aJob);
	CHECK(aJob != bJob);
	CHECK(FindOrAdd(table, c) == aJob);
	CHECK(table.Size() == 3u);
}

TEST_CASE("Skin jobs are distinct per skin of one sampled state")
{
	DedupeTable<SkinKey> skins;
	const auto add = [&skins](SkinKey k)
	{
		const std::uint32_t found = skins.Find(k);
		return found != DedupeTable<SkinKey>::kNone ? found : skins.Add(k);
	};
	CHECK(add({.sampleJob = 0, .skinIndex = 0}) == 0u);
	CHECK(add({.sampleJob = 0, .skinIndex = 1}) == 1u);
	CHECK(add({.sampleJob = 0, .skinIndex = 0}) == 0u);
	CHECK(add({.sampleJob = 1, .skinIndex = 0}) == 2u);
	CHECK(skins.Size() == 3u);
}

TEST_CASE("Skinning jobs share poses and palettes, and place each palette behind the last")
{
	const std::vector<AnimationContracts::RagdollOverrideEntry> overrides(11);
	const SampleKey plain = Key(&kDbA, 0, 1.0f);
	SampleKey ragdoll = plain;
	ragdoll.overrides = overrides;
	SkinningJobs jobs;
	for (int mesh = 0; mesh < 8; ++mesh)
	{
		const auto body = jobs.Add(plain, 0, 69, 65);
		CHECK(body.offset == 0u);
		CHECK(body.jointCount == 65u);
	}
	CHECK(jobs.Add(plain, 1, 69, 12).offset == 65u);
	CHECK(jobs.Add(ragdoll, 0, 69, 65).offset == 77u);
	CHECK(jobs.Add(ragdoll, 0, 69, 65).offset == 77u);
	CHECK(jobs.Demand() == SkinningCapacity{.poses = 2, .palettes = 3, .nodes = 138, .joints = 142, .overrides = 11});
	CHECK(jobs.Poses()[1].nodeOffset == 69u);
	CHECK(jobs.Poses()[1].overrideCount == 11u);
	CHECK(jobs.Palettes()[2].pose == 1u);
	CHECK(jobs.Add(plain, 2, 0, 65).jointCount == 0u); // no nodes, no palette

	CHECK(jobs.AddMorphWeights(std::vector{0.1f, 0.2f}) == 0u);
	CHECK(jobs.AddMorphWeights(std::vector{0.3f}) == 2u);
	CHECK(jobs.MorphWeights() == std::vector{0.1f, 0.2f, 0.3f});
	jobs.Clear();
	CHECK(jobs.Demand() == SkinningCapacity{});
}

TEST_CASE("Meshes count as posed alike only when nothing that moves a bone differs")
{
	SkinnedMeshComponent body;
	body.animTime = 1.5f;
	body.blends = {{.clipIndex = 1, .time = 0.5f, .weight = 0.3f}};
	body.jointOffsets = {{.node = 3}};
	body.springOffsets = std::make_shared<const std::vector<JointRotationOffset>>(2);
	SkinnedMeshComponent hat = body;
	hat.skinIndex = 1; // its own skin over the same pose
	hat.jointCount = 12;
	CHECK(SamePose(body, hat));

	const auto differs = [&body](auto&& change)
	{
		SkinnedMeshComponent other = body;
		change(other);
		return !SamePose(body, other);
	};
	CHECK(differs([](auto& smc) { smc.clipIndex = 1; }));
	CHECK(differs([](auto& smc) { smc.animTime = 1.25f; }));
	CHECK(differs([](auto& smc) { smc.blends[0].weight = 0.4f; }));
	CHECK(differs([](auto& smc) { smc.rootOffset.node = 0; }));
	CHECK(differs([](auto& smc) { smc.jointOffsets[0].rotation = {0.0f, 1.0f, 0.0f, 0.0f}; }));
	CHECK(differs([](auto& smc) { smc.timelineOffsets = {{.node = 3}}; }));
	CHECK(differs([](auto& smc) { smc.springOffsets = nullptr; }));
	CHECK(differs([](auto& smc) { smc.jointPoseOverrides = {{.node = 3}}; }));
}

TEST_CASE("Skinning jobs hash equal only when every palette comes out equal")
{
	const auto hash = [](std::vector<std::pair<float, std::uint32_t>> people)
	{
		SkinningJobs jobs;
		for (const auto& [time, skin]: people)
		{
			(void) jobs.Add(Key(&kDbA, 0, time), skin, 69, 65);
		}
		return jobs.Hash();
	};
	const auto base = hash({{1.0f, 0}, {2.0f, 0}});
	CHECK(hash({{1.0f, 0}, {2.0f, 0}}) == base);
	CHECK(hash({{1.0f, 0}, {1.0f, 0}, {2.0f, 0}}) == base); // a second mesh changes no palette
	CHECK(hash({{2.0f, 0}, {1.0f, 0}}) != base);
	CHECK(hash({{1.0f, 0}, {2.5f, 0}}) != base);
	CHECK(hash({{1.0f, 0}, {2.0f, 1}}) != base);
}

TEST_CASE("Skinning jobs keep thousands of characters apart, with blends and their masks")
{
	constexpr std::uint32_t kPeople = 5000;
	SkinningJobs jobs;
	for (int frame = 0; frame < 2; ++frame)
	{
		jobs.Clear();
		for (std::uint32_t person = 0; person < kPeople; ++person)
		{
			auto& scratch = jobs.NextScratch();
			scratch.blends.push_back({.clipIndex = 1, .time = static_cast<float>(person), .mask = std::make_shared<const NodeMask>(3, person)});
			SampleKey state = Key(&kDbA, 0, static_cast<float>(person));
			state.blends = scratch.blends;
			// Body and hat share the person's pose and palette.
			CHECK(jobs.Add(state, 0, 69, 65).offset == person * 65);
			CHECK(jobs.Add(state, 0, 69, 65).offset == person * 65);
		}
		// A blend takes one slot and its mask of three words another.
		CHECK(jobs.Demand() == SkinningCapacity{.poses = kPeople, .palettes = kPeople, .nodes = kPeople * 69, .joints = kPeople * 65, .blends = kPeople * 2});
		const auto& last = jobs.Poses().back();
		const auto& entry = jobs.Blends()[last.firstBlend];
		CHECK(entry.time == static_cast<float>(kPeople - 1));
		std::uint32_t word = 0;
		std::memcpy(&word, reinterpret_cast<const std::byte*>(jobs.Blends().data()) + entry.maskAddr, sizeof(word));
		CHECK(word == kPeople - 1);
	}
}

TEST_CASE("Skinning buffers grow to powers of two and never shrink")
{
	const SkinningCapacity grown = GrowSkinningCapacity({}, {2, 3, 138, 142, 11, 0, 5});
	CHECK(grown == SkinningCapacity{2, 4, 256, 256, 16, 0, 8});
	CHECK(GrowSkinningCapacity(grown, {}) == grown);
	CHECK(GrowSkinningCapacity(grown, {3, 4, 257, 1, 0, 1, 0}) == SkinningCapacity{4, 4, 512, 256, 16, 1, 8});
	CHECK(GrowSkinningCapacity({}, {.joints = UINT32_MAX}).joints == UINT32_MAX);
}

TEST_CASE("Draws go out sky first, then opaque and ink by pipeline and mesh, then blended from far to near")
{
	const auto pipeline = [](std::uintptr_t id) { return reinterpret_cast<const GraphicsPipeline*>(id); };
	const auto mesh = [](std::uintptr_t id) { return reinterpret_cast<const Mesh*>(id); };
	const std::vector<DrawCommand> draws{
		{.pipeline = pipeline(1), .mesh = mesh(1), .blended = true, .viewDepthSq = 4.0f},
		{.pipeline = pipeline(2), .mesh = mesh(1), .viewDepthSq = 1.0f},
		{.pipeline = pipeline(1), .mesh = mesh(2), .viewDepthSq = 9.0f},
		{.pipeline = pipeline(3), .mesh = mesh(9), .blended = true, .sky = true, .skyOrder = 1},
		{.pipeline = pipeline(1), .mesh = mesh(1), .viewDepthSq = 100.0f},
		{.pipeline = pipeline(9), .mesh = mesh(9), .blended = true, .viewDepthSq = 400.0f},
		{.pipeline = pipeline(1), .mesh = mesh(1), .viewDepthSq = 2.0f},
		{.pipeline = pipeline(4), .mesh = mesh(1), .sky = true, .skyOrder = 0},
		{.pipeline = pipeline(1), .mesh = mesh(1), .blended = true, .viewDepthSq = 0.0f},
		// Two people of two meshes each: their outlines pair up by mesh, whoever is nearer.
		{.pipeline = pipeline(0), .mesh = mesh(5), .viewDepthSq = 9.0f, .ink = true},
		{.pipeline = pipeline(0), .mesh = mesh(6), .viewDepthSq = 8.0f, .ink = true},
		{.pipeline = pipeline(0), .mesh = mesh(5), .viewDepthSq = 3.0f, .ink = true},
		{.pipeline = pipeline(0), .mesh = mesh(6), .viewDepthSq = 2.0f, .ink = true},
	};
	std::vector<DrawSortKey> keys;
	SortDraws(draws, keys);
	std::vector<std::uint32_t> order;
	for (const DrawSortKey& key: keys)
	{
		order.push_back(key.index);
	}
	CHECK(order == std::vector<std::uint32_t>{7, 3, 4, 6, 2, 1, 9, 11, 10, 12, 5, 0, 8});
}

TEST_CASE("Dedupe table survives growth and clears between frames")
{
	DedupeTable<SampleKey> table;
	int db = 0;
	for (std::uint32_t i = 0; i < 2000; ++i)
	{
		CHECK(table.Add(Key(&db, i, 0.0f)) == i);
	}
	for (std::uint32_t i = 0; i < 2000; i += 97)
	{
		CHECK(table.Find(Key(&db, i, 0.0f)) == i);
	}
	table.Clear();
	CHECK(table.Size() == 0u);
	CHECK(table.Find(Key(&db, 5, 0.0f)) == DedupeTable<SampleKey>::kNone);
	CHECK(FindOrAdd(table, Key(&db, 5, 0.0f)) == 0u);
}
