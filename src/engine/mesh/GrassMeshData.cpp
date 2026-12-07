#include "mesh/GrassMeshData.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <optional>
#include <unordered_map>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtx/quaternion.hpp>

#include "assets/GltfAsset.hpp"
#include "io/FileSystem.hpp"

namespace aether::MeshGen
{
	namespace
	{
		constexpr std::size_t kMaxCandidates = 262144;
		constexpr std::size_t kMaxChunks = 65536;

		bool Finite(glm::vec3 value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		std::uint32_t Mix(std::uint32_t value)
		{
			value ^= value >> 16;
			value *= 0x7feb352du;
			value ^= value >> 15;
			value *= 0x846ca68bu;
			return value ^ (value >> 16);
		}

		float Random(std::uint32_t& state)
		{
			state = Mix(state + 0x9e3779b9u);
			return static_cast<float>(state >> 8) * (1.0f / 16777216.0f);
		}

		std::uint32_t CellHash(std::int32_t x, std::int32_t z, std::uint32_t seed)
		{
			return Mix(static_cast<std::uint32_t>(x) ^ Mix(static_cast<std::uint32_t>(z)) ^ Mix(seed));
		}

		struct Triangle
		{
			glm::vec3 a;
			glm::vec3 b;
			glm::vec3 c;
			glm::vec3 ca, cb, cc;
			glm::vec3 normal;
			float inverseArea;
		};

		float Cross(glm::vec2 a, glm::vec2 b)
		{
			return a.x * b.y - a.y * b.x;
		}

		class SurfaceGrid
		{
		public:
			Expected<void> Build(GrassSurface surface, glm::vec2 regionMin, glm::vec2 regionMax)
			{
				const std::size_t count = surface.indices.empty() ? surface.vertices.size() : surface.indices.size();
				if (count % 3 != 0)
				{
					AE_UNEXPECTED(AetherError::Asset("Grass source must contain complete triangles"));
				}
				if (count == 0)
				{
					return {};
				}
				glm::vec2 sourceMin{std::numeric_limits<float>::max()};
				glm::vec2 sourceMax{-std::numeric_limits<float>::max()};
				for (const auto& vertex: surface.vertices)
				{
					if (!Finite(vertex.position))
					{
						AE_UNEXPECTED(AetherError::Asset("Grass source has an invalid vertex"));
					}
					const glm::vec2 point{vertex.position.x, vertex.position.z};
					sourceMin = glm::min(sourceMin, point);
					sourceMax = glm::max(sourceMax, point);
				}
				const glm::vec2 bounds = glm::max(glm::min(sourceMax, regionMax) - glm::max(sourceMin, regionMin), glm::vec2(0));
				const double sourceArea = static_cast<double>(bounds.x) * bounds.y;
				m_cell_size = static_cast<float>(std::max(1.0, std::sqrt(sourceArea * 2.0 / (count / 3))));
				for (std::size_t i = 0; i < count; i += 3)
				{
					std::array<glm::vec3, 3> points;
					std::array<glm::vec3, 3> colors;
					for (std::size_t j = 0; j < 3; ++j)
					{
						const auto index = surface.indices.empty() ? i + j : surface.indices[i + j];
						if (index >= surface.vertices.size() || !Finite(surface.vertices[index].position))
						{
							AE_UNEXPECTED(AetherError::Asset("Grass source has an invalid vertex or index"));
						}
						points[j] = surface.vertices[index].position;
						colors[j] = surface.vertices[index].color;
						if (!Finite(colors[j]))
						{
							AE_UNEXPECTED(AetherError::Asset("Grass source has an invalid vertex color"));
						}
					}
					const glm::vec2 a{points[0].x, points[0].z};
					const glm::vec2 b{points[1].x, points[1].z};
					const glm::vec2 c{points[2].x, points[2].z};
					const float area = Cross(b - a, c - a);
					if (!std::isfinite(area))
					{
						AE_UNEXPECTED(AetherError::Asset("Grass source triangle exceeds finite sampling range"));
					}
					if (std::abs(area) < 1e-8f)
					{
						continue;
					}
					const glm::vec2 lo = glm::min(a, glm::min(b, c));
					const glm::vec2 hi = glm::max(a, glm::max(b, c));
					if (hi.x < regionMin.x || hi.y < regionMin.y || lo.x > regionMax.x || lo.y > regionMax.y)
					{
						continue;
					}
					const glm::ivec2 first = Cell(glm::max(lo, regionMin));
					const glm::ivec2 last = Cell(glm::min(hi, regionMax));
					const bool oversized = static_cast<double>(last.x - static_cast<double>(first.x) + 1) * (last.y - static_cast<double>(first.y) + 1) > kMaxCandidates;
					const auto triangleIndex = static_cast<std::uint32_t>(m_triangles.size());
					auto normal = glm::normalize(glm::cross(points[1] - points[0], points[2] - points[0]));
					if (normal.y < 0.0f)
					{
						normal = -normal;
					}
					m_triangles.push_back({points[0], points[1], points[2], colors[0], colors[1], colors[2], normal, 1.0f / area});
					m_heights.x = std::min({m_heights.x, points[0].y, points[1].y, points[2].y});
					m_heights.y = std::max({m_heights.y, points[0].y, points[1].y, points[2].y});
					if (oversized)
					{
						m_large_triangles.push_back(triangleIndex);
						continue;
					}
					for (int z = first.y; z <= last.y; ++z)
					{
						for (int x = first.x; x <= last.x; ++x)
						{
							m_bins[BinKey(x, z)].push_back(triangleIndex);
						}
					}
				}
				return {};
			}

			struct Sample { float height; glm::vec3 color; glm::vec3 normal; };
			std::optional<Sample> Height(glm::vec2 position) const
			{
				const glm::ivec2 cell = Cell(position);
				std::optional<Sample> height;
				const auto bin = m_bins.find(BinKey(cell.x, cell.y));
				const auto sample = [&](std::uint32_t index)
				{
					const auto& t = m_triangles[index];
					const glm::vec2 a{t.a.x, t.a.z};
					const glm::vec2 b{t.b.x, t.b.z};
					const glm::vec2 c{t.c.x, t.c.z};
					const float u = Cross(position - a, c - a) * t.inverseArea;
					const float v = Cross(b - a, position - a) * t.inverseArea;
					if (u >= -1e-6f && v >= -1e-6f && u + v <= 1.000001f)
					{
						const float y = t.a.y + u * (t.b.y - t.a.y) + v * (t.c.y - t.a.y);
						if (!height || y > height->height)
						{
							height = Sample{y, t.ca + u * (t.cb - t.ca) + v * (t.cc - t.ca), t.normal};
						}
					}
				};
				if (bin != m_bins.end())
				{
					for (const auto index: bin->second)
					{
						sample(index);
					}
				}
				for (const auto index: m_large_triangles)
				{
					sample(index);
				}
				return height;
			}

			// Lowest and highest sampled surface; empty grids report the flat field at zero
			glm::vec2 Heights() const
			{
				return m_triangles.empty() ? glm::vec2(0.0f) : m_heights;
			}

		private:
			static std::uint64_t BinKey(int x, int z)
			{
				return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) | static_cast<std::uint32_t>(z);
			}
			glm::ivec2 Cell(glm::vec2 point) const
			{
				const glm::vec2 local = glm::floor(point / m_cell_size);
				return {static_cast<int>(local.x), static_cast<int>(local.y)};
			}

			float m_cell_size = 1.0f;
			glm::vec2 m_heights{std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
			std::vector<Triangle> m_triangles;
			std::vector<std::uint32_t> m_large_triangles;
			std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> m_bins;
		};

		Expected<MeshData> LoadSurface(const std::string& path)
		{
			if (path.empty())
			{
				return MeshData{};
			}
			AE_TRY(asset, assets::GltfAsset::LoadFromVfsPath(path));
			MeshData result;
			for (const auto& primitive: asset->primitives)
			{
				glm::mat4 transform{1.0f};
				if (!asset->nodes.empty())
				{
					std::int64_t index = primitive.nodeIndex;
					std::size_t depth = 0;
					while (index >= 0)
					{
						if (static_cast<std::size_t>(index) >= asset->nodes.size() || ++depth > asset->nodes.size())
						{
							AE_UNEXPECTED(AetherError::Asset("Grass source has an invalid node hierarchy"));
						}
						const auto& node = asset->nodes[static_cast<std::size_t>(index)];
						const auto local = node.hasMatrix ? node.matrix : glm::translate(glm::mat4{1.0f}, node.translation) * glm::mat4_cast(node.rotation) * glm::scale(glm::mat4{1.0f}, node.scale);
						transform = local * transform;
						index = node.parentIndex;
					}
				}
				if (asset->primitives.size() == 1)
				{
					auto& only = asset->primitives.front();
					result.vertices = std::move(only.vertices);
					result.indices = std::move(only.indices);
					if (result.vertices.empty())
					{
						AE_UNEXPECTED(AetherError::Asset("Grass source contains no mesh geometry"));
					}
					for (auto& vertex: result.vertices)
					{
						vertex.position = glm::vec3(transform * glm::vec4(vertex.position, 1.0f));
					}
					return result;
				}
				const auto base = static_cast<std::uint32_t>(result.vertices.size());
				for (const auto& vertex: primitive.vertices)
				{
					auto& output = result.vertices.emplace_back(vertex);
					output.position = glm::vec3(transform * glm::vec4(vertex.position, 1.0f));
				}
				if (primitive.indices.empty())
				{
					for (std::uint32_t i = 0; i < primitive.vertices.size(); ++i)
					{
						result.indices.push_back(base + i);
					}
				}
				else
				{
					for (const auto index: primitive.indices)
					{
						if (index >= primitive.vertices.size())
						{
							AE_UNEXPECTED(AetherError::Asset("Grass source has an invalid primitive index"));
						}
						result.indices.push_back(base + index);
					}
				}
			}
			if (result.vertices.empty())
			{
				AE_UNEXPECTED(AetherError::Asset("Grass source contains no mesh geometry"));
			}
			return result;
		}
	}

	struct GrassField::Impl
	{
		GrassComponent settings;
		SurfaceGrid ground, excluded;
		bool hasSurface = false;

		struct CellSample
		{
			glm::vec2 position;
			SurfaceGrid::Sample ground;
			float height;
			float dry;
		};

		// The blade's shape comes from its record hash in GrassBladeMath.slangh, not from this random stream
		std::optional<CellSample> SampleCell(std::int32_t x, std::int32_t z, double spacing, std::uint32_t seed, glm::dvec2 lo, glm::dvec2 hi) const
		{
			const auto& s = settings;
			std::uint32_t random = CellHash(x, z, seed);
			const float jx = GrassCellOffset(Random(random), s.jitter), jz = GrassCellOffset(Random(random), s.jitter);
			const glm::vec2 pos{static_cast<float>((x + static_cast<double>(jx)) * spacing), static_cast<float>((z + static_cast<double>(jz)) * spacing)};
			if (pos.x < lo.x || pos.x >= hi.x || pos.y < lo.y || pos.y >= hi.y || excluded.Height(pos))
			{
				return std::nullopt;
			}
			const auto sample = hasSurface ? ground.Height(pos) : std::optional<SurfaceGrid::Sample>{SurfaceGrid::Sample{0, glm::vec3(1), glm::vec3(0, 1, 0)}};
			if (!sample || (s.surfaceMask && Random(random) >= glm::clamp(sample->color.r, 0.0f, 1.0f)))
			{
				return std::nullopt;
			}
			const float height = glm::mix(s.heightRange.x, s.heightRange.y, Random(random)) * (s.surfaceMask ? glm::clamp(sample->color.g, 0.0f, 1.0f) : 1.0f);
			if (height <= 0)
			{
				return std::nullopt;
			}
			const float patch = 0.5f + 0.25f * std::sin(pos.x * 0.21f + std::sin(pos.y * 0.13f)) + 0.25f * std::sin(pos.y * 0.17f - pos.x * 0.08f);
			const float dry = s.surfaceMask ? glm::clamp(sample->color.b, 0.0f, 1.0f) : patch;
			return CellSample{pos, *sample, height, dry};
		}
	};

	GrassField::GrassField() = default;
	GrassField::~GrassField() = default;
	GrassField::GrassField(GrassField&&) noexcept = default;
	GrassField& GrassField::operator=(GrassField&&) noexcept = default;

	Expected<GrassField> GrassField::Create(const GrassComponent& s, GrassSurface surface, GrassSurface exclusions)
	{
		const glm::vec2 extent = s.regionMax - s.regionMin;
		const double coordinateLimit = static_cast<double>(std::numeric_limits<std::int32_t>::max()) - 128.0;
		if (!Finite({s.regionMin, 0.0f}) || !Finite({s.regionMax, 0.0f}) || !Finite({extent, 0.0f}) ||
		    !Finite({s.heightRange, 0.0f}) || !Finite({s.lodDistances, 0.0f}) || !Finite(s.baseColor) || !Finite(s.tipColor) ||
		    !std::isfinite(s.spacing) || !std::isfinite(s.bladeWidth) ||
		    !std::isfinite(s.drawDistance) || !std::isfinite(s.windStrength) ||
		    !std::isfinite(s.jitter) || !std::isfinite(s.dryTint) || !std::isfinite(s.backlight) || !std::isfinite(s.farWidth) ||
		    s.jitter < 0 || s.jitter > 1 || s.dryTint < 0 || s.dryTint > 1 || s.backlight < 0 || s.farWidth < 1 ||
		    extent.x <= 0 || extent.y <= 0 || s.spacing < 0.1f ||
		    s.heightRange.x <= 0 || s.heightRange.y < s.heightRange.x || s.bladeWidth <= 0 ||
		    s.lodDistances.x <= 0 || s.lodDistances.y < s.lodDistances.x || s.drawDistance < s.lodDistances.y || s.windStrength < 0 ||
		    std::max({std::abs(static_cast<double>(s.regionMin.x)), std::abs(static_cast<double>(s.regionMin.y)), std::abs(static_cast<double>(s.regionMax.x)), std::abs(static_cast<double>(s.regionMax.y))}) / s.spacing > coordinateLimit)
		{
			AE_UNEXPECTED(AetherError::Asset("Grass settings exceed finite bounds"));
		}
		const GrassRings rings = GrassRingLayout(s);
		double ringTiles = 0.0;
		for (std::uint32_t ring = 0; ring < rings.count; ++ring)
		{
			ringTiles += std::pow(2.0 * std::ceil((rings.Radius(ring) + 1.5) / rings.TileEdge(ring)) + 3.0, 2);
		}
		if (ringTiles > kMaxChunks)
		{
			AE_UNEXPECTED(AetherError::Asset("Grass ring windows exceed the camera-window tile limit; raise spacing or lower lod_distances.x"));
		}
		GrassField field;
		field.m_impl = std::make_unique<Impl>();
		field.m_impl->settings = s;
		field.m_impl->hasSurface = !surface.vertices.empty();
		AE_TRY_VOID(field.m_impl->ground.Build(surface, s.regionMin, s.regionMax));
		AE_TRY_VOID(field.m_impl->excluded.Build(exclusions, s.regionMin, s.regionMax));
		return field;
	}

	Expected<GrassField> GrassField::Load(const GrassComponent& settings)
	{
		AE_TRY(surface, LoadSurface(settings.surfaceMesh));
		AE_TRY(exclusions, LoadSurface(settings.exclusionMesh));
		return Create(settings, {surface->vertices, surface->indices}, {exclusions->vertices, exclusions->indices});
	}

	Expected<void> GrassField::SelectTiles(glm::vec3 camera, std::vector<GrassTileRequest>& selected, float localDistanceScale) const
	{
		selected.clear();
		if (!m_impl || !Finite(camera) || !std::isfinite(localDistanceScale) || localDistanceScale <= 0)
		{
			AE_UNEXPECTED(AetherError::Asset("Grass selection requires a finite camera and positive finite distance scale"));
		}
		const auto& s = m_impl->settings;
		const GrassRings rings = GrassRingLayout(s);
		const glm::vec2 heights = m_impl->hasSurface ? m_impl->ground.Heights() : glm::vec2(0.0f);
		// Rings fade by distance from the camera, so a camera high above the field reaches less of each
		const double above = std::max({0.0, static_cast<double>(camera.y) - heights.y, static_cast<double>(heights.x) - camera.y});
		std::size_t candidates = 0;
		for (std::uint32_t ring = 0; ring < rings.count; ++ring)
		{
			const double radius = static_cast<double>(rings.Radius(ring)) * localDistanceScale + std::max(1.5, 1.5 * localDistanceScale);
			if (above >= radius)
			{
				continue;
			}
			const double reach = std::sqrt(radius * radius - above * above);
			const double edge = rings.TileEdge(ring);
			const glm::dvec2 center{camera.x, camera.z};
			const glm::dvec2 lo = glm::max(glm::dvec2(s.regionMin), center - reach);
			const glm::dvec2 hi = glm::min(glm::dvec2(s.regionMax), center + reach);
			if (lo.x >= hi.x || lo.y >= hi.y)
			{
				continue;
			}
			const auto x0 = static_cast<std::int32_t>(std::floor(lo.x / edge)), z0 = static_cast<std::int32_t>(std::floor(lo.y / edge));
			const auto x1 = static_cast<std::int32_t>(std::floor(hi.x / edge)), z1 = static_cast<std::int32_t>(std::floor(hi.y / edge));
			const double count = (static_cast<double>(x1) - x0 + 1) * (static_cast<double>(z1) - z0 + 1);
			if (count > kMaxChunks - candidates)
			{
				AE_UNEXPECTED(AetherError::Asset("Grass selection exceeds the camera-window tile limit"));
			}
			candidates += static_cast<std::size_t>(count);
			for (auto z = z0; z <= z1; ++z)
			{
				for (auto x = x0; x <= x1; ++x)
				{
					const double dx = std::max({x * edge - center.x, 0.0, center.x - (x + 1.0) * edge});
					const double dz = std::max({z * edge - center.y, 0.0, center.y - (z + 1.0) * edge});
					if (dx * dx + dz * dz <= reach * reach)
					{
						selected.push_back({{x, z, ring}, static_cast<float>(std::sqrt(dx * dx + dz * dz + above * above))});
					}
				}
			}
		}
		std::sort(selected.begin(), selected.end(), [](const auto& a, const auto& b) { return a.distance == b.distance ? a.key < b.key : a.distance < b.distance; });
		return {};
	}

	Expected<GrassTile> GrassField::GenerateTile(GrassTileKey key) const
	{
		const GrassRings rings = m_impl ? GrassRingLayout(m_impl->settings) : GrassRings{};
		if (!m_impl || key.ring >= rings.count)
		{
			AE_UNEXPECTED(AetherError::Asset("Invalid grass tile"));
		}
		const auto& s = m_impl->settings;
		const double spacing = rings.Spacing(key.ring), edge = rings.TileEdge(key.ring);
		const glm::dvec2 origin{key.x * edge, key.z * edge};
		GrassTile tile;
		tile.origin = {static_cast<float>(origin.x), 0.0f, static_cast<float>(origin.y)};
		const glm::dvec2 lo = glm::max(origin, glm::dvec2(s.regionMin)), hi = glm::min(origin + edge, glm::dvec2(s.regionMax));
		if (lo.x >= hi.x || lo.y >= hi.y)
		{
			return tile;
		}
		// Each ring keeps 3/4 of its own grid, so ring k adds 3/4 of 1/4^k density and the outermost ring tops the sum up to 1/s0^2
		const std::uint32_t seed = Mix(s.seed ^ (0x9e3779b9u * (key.ring + 1)));
		const bool outermost = key.ring + 1 == rings.count;
		std::vector<Impl::CellSample> cells;
		cells.reserve(kGrassTileBlades);
		const std::int64_t firstX = static_cast<std::int64_t>(key.x) * kGrassTileCells, firstZ = static_cast<std::int64_t>(key.z) * kGrassTileCells;
		for (std::int64_t cz = firstZ; cz < firstZ + kGrassTileCells; ++cz)
		{
			for (std::int64_t cx = firstX; cx < firstX + kGrassTileCells; ++cx)
			{
				const auto x = static_cast<std::int32_t>(cx), z = static_cast<std::int32_t>(cz);
				if (!outermost && GrassCellLayer(x, z, seed) != 0)
				{
					continue;
				}
				if (auto cell = m_impl->SampleCell(x, z, spacing, seed, lo, hi))
				{
					cells.push_back(*cell);
				}
			}
		}
		if (cells.empty())
		{
			return tile;
		}
		float yMin = std::numeric_limits<float>::max(), yMax = std::numeric_limits<float>::lowest();
		for (const auto& cell: cells)
		{
			yMin = std::min(yMin, cell.ground.height);
			yMax = std::max(yMax, cell.ground.height);
		}
		auto& header = tile.header;
		header.baseColor = s.baseColor;
		header.dryTint = s.dryTint;
		header.tipColor = s.tipColor;
		header.heightMax = s.heightRange.y;
		header.yMin = yMin;
		header.yStep = (yMax - yMin) / 65535.0f;
		header.positionStep = static_cast<float>(edge / 65536.0);
		header.bladeCount = static_cast<std::uint32_t>(cells.size());
		header.fadeStart = 0.75f * rings.Radius(key.ring);
		header.fadeEnd = rings.Radius(key.ring);
		header.ring = key.ring;
		const auto quantize = [](double value, double step, double limit, bool round)
		{
			return step > 0 ? static_cast<std::uint32_t>(std::clamp(std::floor(value / step + (round ? 0.5 : 0.0)), 0.0, limit)) : 0u;
		};
		glm::vec2 lowest{std::numeric_limits<float>::max()}, highest{std::numeric_limits<float>::lowest()};
		tile.records.reserve(cells.size());
		for (const auto& cell: cells)
		{
			const std::uint32_t x = quantize(cell.position.x - origin.x, header.positionStep, 65535, false);
			const std::uint32_t z = quantize(cell.position.y - origin.y, header.positionStep, 65535, false);
			const std::uint32_t y = quantize(cell.ground.height - yMin, header.yStep, 65535, true);
			const std::uint32_t height = quantize(cell.height, header.heightMax / 255.0, 255, true);
			const std::uint32_t dry = quantize(cell.dry, 1.0 / 255.0, 255, true);
			tile.records.push_back({x | (z << 16), y | (height << 16) | (dry << 24)});
			lowest = glm::min(lowest, glm::vec2(x, z) * header.positionStep);
			highest = glm::max(highest, glm::vec2(x, z) * header.positionStep);
		}
		// Wind leans a tip at most 1.1 blade heights, plus the bend baked into the blade
		const glm::vec3 low{lowest.x, yMin, lowest.y}, high{highest.x, yMax + header.heightMax, highest.y};
		tile.bounds = {(low + high) * 0.5f, glm::length(high - low) * 0.5f + 1.25f * header.heightMax + 0.05f};
		return tile;
	}

	std::uint64_t GrassMeshKey(const GrassComponent& settings)
	{
		std::uint64_t hash = 14695981039346656037ull;
		const auto add = [&hash](std::uint64_t value)
		{
			for (int i = 0; i < 8; ++i)
			{
				hash = (hash ^ (value & 0xffu)) * 1099511628211ull;
				value >>= 8;
			}
		};
		add(3); // Geometry format version.
		for (const auto* path: {&settings.surfaceMesh, &settings.exclusionMesh})
		{
			add(path->size());
			for (const unsigned char byte: *path)
			{
				hash = (hash ^ byte) * 1099511628211ull;
			}
			if (!path->empty())
			{
				add(io::FileSystem::ContentStamp(*path));
				add(io::FileSystem::ContentStamp(assets::GltfAsset::ResolveMeshPath(*path)));
			}
		}
		add(settings.seed);
		add(settings.surfaceMask);
		for (const float value: {settings.regionMin.x, settings.regionMin.y, settings.regionMax.x, settings.regionMax.y, settings.spacing, settings.chunkSize, settings.heightRange.x, settings.heightRange.y,
		        settings.bladeWidth, settings.lodDistances.x, settings.lodDistances.y, settings.drawDistance, settings.baseColor.x, settings.baseColor.y, settings.baseColor.z, settings.tipColor.x, settings.tipColor.y, settings.tipColor.z,
		        settings.jitter, settings.dryTint})
		{
			add(std::bit_cast<std::uint32_t>(value));
		}
		return hash;
	}

	std::uint32_t GrassCellLayer(std::int32_t x, std::int32_t z, std::uint32_t seed)
	{
		// Salted apart from the jitter stream; integer buckets keep the shares exact and GPU-portable
		const std::uint32_t bucket = Mix(CellHash(x, z, seed) ^ 0x68bc21ebu) >> 28;
		return bucket < 12 ? 0 : bucket < 15 ? 1 : 2;
	}

	float GrassCellOffset(float random, float jitter)
	{
		return 0.5f + (random - 0.5f) * jitter;
	}

	GrassRings GrassRingLayout(const GrassComponent& settings)
	{
		GrassRings rings{settings.spacing, settings.lodDistances.x, settings.drawDistance, 1};
		while (rings.count < kGrassMaxRings && std::ldexp(rings.radius, static_cast<int>(rings.count) - 1) < rings.drawDistance)
		{
			++rings.count;
		}
		return rings;
	}

	glm::vec4 GrassTileMaterialParams(const GrassComponent& settings)
	{
		// Live edits of these never pass GrassField::Create because they are not part of the mesh key
		const float farWidth = std::isfinite(settings.farWidth) ? std::max(settings.farWidth, 1.0f) : 1.0f;
		const float backlight = std::isfinite(settings.backlight) ? std::max(settings.backlight, 0.0f) : 1.0f;
		return {settings.bladeWidth, settings.lodDistances.x, farWidth, backlight};
	}

	GrassBladeSample DecodeGrassBlade(const GrassTile& tile, GrassBladeRecord record)
	{
		const auto& header = tile.header;
		const glm::vec3 local{static_cast<float>(record.x & 0xffffu) * header.positionStep, header.yMin + static_cast<float>(record.y & 0xffffu) * header.yStep, static_cast<float>(record.x >> 16) * header.positionStep};
		return {tile.origin + local, static_cast<float>((record.y >> 16) & 0xffu) / 255.0f * header.heightMax, static_cast<float>(record.y >> 24) / 255.0f};
	}
}
