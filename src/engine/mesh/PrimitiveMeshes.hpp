#pragma once

#include "gpu/UploadContext.hpp"

#include "mesh/Mesh.hpp"
#include "mesh/PrimitiveMesh.hpp"

namespace aether
{

	class PrimitiveMeshes
	{
	public:
		void Initialize(gpu::UploadContext& uploadContext);
		void Destroy();
		[[nodiscard]] const Mesh& Get(PrimitiveMesh primitive) const;

	private:
		std::array<Mesh, kPrimitiveMeshes.size()> m_meshes;
	};
} // namespace aether
