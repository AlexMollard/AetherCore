#include "MeshLods.hpp"

#include <BinaryFormats.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string_view>
#include <unordered_map>

#include <glm/glm.hpp>
#include <meshoptimizer.h>

namespace aether::assetpipeline
{
	namespace
	{
		constexpr std::size_t kMinIndices = 8 * 3;
		constexpr float kWorthKeeping = 0.8f; // a level must drop a fifth of the one before
		constexpr float kMaxError = 0.1f;     // of the part's size
		constexpr float kMinArea = 0.7f;      // below this, small pieces (leaves, pebbles) are vanishing

		glm::vec3 Position(const DiskMeshVertex& v)
		{
			return {v.position[0], v.position[1], v.position[2]};
		}

		struct PartSize
		{
			double area = 0;
			double uvArea = 0;
			float extent = 0;
		};

		PartSize Measure(std::span<const DiskMeshVertex> vertices, std::span<const std::uint32_t> indices)
		{
			PartSize size;
			glm::vec3 low(INFINITY);
			glm::vec3 high(-INFINITY);
			for (std::size_t k = 0; k + 2 < indices.size(); k += 3)
			{
				const DiskMeshVertex& a = vertices[indices[k]];
				const DiskMeshVertex& b = vertices[indices[k + 1]];
				const DiskMeshVertex& c = vertices[indices[k + 2]];
				size.area += 0.5 * glm::length(glm::cross(Position(b) - Position(a), Position(c) - Position(a)));
				size.uvArea += 0.5 * std::abs((b.uv[0] - a.uv[0]) * (c.uv[1] - a.uv[1]) - (c.uv[0] - a.uv[0]) * (b.uv[1] - a.uv[1]));
				for (const DiskMeshVertex* v: {&a, &b, &c})
				{
					low = glm::min(low, Position(*v));
					high = glm::max(high, Position(*v));
				}
			}
			const glm::vec3 span = high - low;
			size.extent = indices.empty() ? 0.0f : std::max({span.x, span.y, span.z});
			return size;
		}

		// Pins positions that several parts draw, so parts at different levels never come apart, and
		// keeps texture seams where they are.
		void FlagSharedPositions(std::span<const DiskMeshVertex> vertices, std::span<const std::uint32_t> indices, std::span<const LodPart> parts, std::vector<unsigned char>& flags)
		{
			struct Shared
			{
				std::uint32_t vertex;
				std::uint32_t part;
				unsigned char flags = 0;
			};
			const auto key = [&](std::uint32_t v) { return std::string_view(reinterpret_cast<const char*>(vertices[v].position), sizeof(vertices[v].position)); };
			std::unordered_map<std::string_view, Shared> positions;
			positions.reserve(vertices.size());
			for (std::uint32_t p = 0; p < parts.size(); ++p)
			{
				for (const std::uint32_t v: indices.subspan(parts[p].firstIndex, parts[p].indexCount))
				{
					Shared& shared = positions.try_emplace(key(v), Shared{v, p}).first->second;
					if (shared.part != p)
					{
						shared.flags |= meshopt_SimplifyVertex_Lock;
					}
					if (std::memcmp(vertices[shared.vertex].uv, vertices[v].uv, sizeof(vertices[v].uv)) != 0)
					{
						shared.flags |= meshopt_SimplifyVertex_Protect;
					}
				}
			}
			for (const std::uint32_t v: indices)
			{
				flags[v] |= positions.find(key(v))->second.flags;
			}
		}
	} // namespace

	std::vector<std::vector<BakedLod>> BuildMeshLods(std::span<const DiskMeshVertex> vertices, std::span<const std::uint32_t> indices, std::span<const LodPart> parts, std::vector<unsigned char> pinned)
	{
		std::vector<std::vector<BakedLod>> result(parts.size());
		std::vector<unsigned char> flags(vertices.size());
		for (std::size_t v = 0; v < std::min(pinned.size(), flags.size()); ++v)
		{
			flags[v] = pinned[v] != 0 ? meshopt_SimplifyVertex_Lock : 0;
		}
		FlagSharedPositions(vertices, indices, parts, flags);

		using Attributes = std::array<float, 8>; // normal, uv, colour
		std::vector<Attributes> attributes;
		attributes.reserve(vertices.size());
		for (const DiskMeshVertex& v: vertices)
		{
			const auto channel = [&](int shift) { return static_cast<float>((v.color >> shift) & 0xffu) / 255.0f; };
			attributes.push_back({v.normal[0], v.normal[1], v.normal[2], v.uv[0], v.uv[1], channel(0), channel(8), channel(16)});
		}

		for (std::size_t p = 0; p < parts.size(); ++p)
		{
			const auto full = indices.subspan(parts[p].firstIndex, parts[p].indexCount);
			const PartSize size = Measure(vertices, full);
			if (!(size.extent > 0.0f) || !std::isfinite(size.extent) || !std::isfinite(size.area))
			{
				continue;
			}
			// Weighs a texture shift as the distance it slides over the surface.
			const double slide = size.uvArea > 0 ? std::sqrt(size.area / size.uvArea) / size.extent : 0.0;
			const float uvWeight = std::isfinite(slide) ? static_cast<float>(slide) : 0.0f;
			const Attributes weights{0.5f, 0.5f, 0.5f, uvWeight, uvWeight, 0.5f, 0.5f, 0.5f};

			std::size_t previousCount = full.size();
			float previousError = 0.0f;
			for (std::size_t target = full.size() / 6 * 3; target >= kMinIndices && result[p].size() < kMaxMeshLods; target = target / 6 * 3)
			{
				BakedLod lod{.indices = std::vector<std::uint32_t>(full.size())};
				const std::size_t count = meshopt_simplifyWithAttributes(lod.indices.data(), full.data(), full.size(), vertices[0].position, vertices.size(), sizeof(DiskMeshVertex), attributes[0].data(), sizeof(Attributes), weights.data(),
				        weights.size(), flags.data(), target, kMaxError * size.extent, meshopt_SimplifySparse | meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPermissive, &lod.error);
				lod.indices.resize(count);
				if (count < kMinIndices || static_cast<float>(count) > kWorthKeeping * static_cast<float>(previousCount) || !std::isfinite(lod.error) || Measure(vertices, lod.indices).area < kMinArea * size.area)
				{
					break;
				}
				meshopt_optimizeVertexCache(lod.indices.data(), lod.indices.data(), count, vertices.size());
				lod.error = previousError = std::max(lod.error, previousError);
				previousCount = count;
				result[p].push_back(std::move(lod));
			}
		}
		return result;
	}
} // namespace aether::assetpipeline
