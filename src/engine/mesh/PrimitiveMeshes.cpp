#include "mesh/PrimitiveMeshes.hpp"

#include <cstdint>

#include "mesh/PrimitiveMeshData.hpp"
#include "utils/Profiler.hpp"

namespace aether
{
	void PrimitiveMeshes::Initialize(gpu::UploadContext& uploadContext)
	{
		AE_PROFILE_ZONE();

		for (const PrimitiveMeshInfo& info: kPrimitiveMeshes)
		{
			const auto data = GeneratePrimitiveMesh(info.mesh);
			AE_ASSERT_ALWAYS(data.has_value(), "Every listed primitive needs generated geometry.");
			const glm::vec3 min = -info.halfExtents;
			constexpr glm::vec3 kCenter{0.0f};
			m_meshes[static_cast<std::size_t>(info.mesh)] = Mesh::Create(uploadContext, data->vertices, data->indices, &min.x, &info.halfExtents.x, &kCenter.x, info.boundingRadius);
		}
	}

	void PrimitiveMeshes::Destroy()
	{
		AE_PROFILE_ZONE();
		for (Mesh& mesh: m_meshes)
		{
			mesh.Destroy();
		}
	}

	const Mesh& PrimitiveMeshes::Get(PrimitiveMesh primitive) const
	{
		return m_meshes.at(static_cast<std::size_t>(primitive));
	}
} // namespace aether
