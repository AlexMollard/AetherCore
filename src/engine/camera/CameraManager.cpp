#include "camera/CameraManager.hpp"

#include "utils/Assert.hpp"
#include "utils/Profiler.hpp"

namespace aether
{

	CameraHandle CameraManager::Create(const CameraDesc& desc)
	{
		AE_PROFILE_ZONE();
		const uint32_t id = m_nextId++;
		m_cameras.emplace(id, Camera{desc});
		return CameraHandle{id};
	}

	void CameraManager::Destroy(CameraHandle handle)
	{
		AE_PROFILE_ZONE();
		if (!handle.IsValid())
		{
			return;
		}

		m_cameras.erase(handle.id);

		if (m_mainCamera == handle)
		{
			m_mainCamera = {};
		}
	}

	Camera& CameraManager::Get(CameraHandle handle)
	{
		auto it = m_cameras.find(handle.id);
		AE_ASSERT_ALWAYS(it != m_cameras.end(), "CameraManager::Get: invalid camera handle.");
		return it->second;
	}

	const Camera& CameraManager::Get(CameraHandle handle) const
	{
		auto it = m_cameras.find(handle.id);
		AE_ASSERT_ALWAYS(it != m_cameras.end(), "CameraManager::Get: invalid camera handle.");
		return it->second;
	}

	Camera* CameraManager::TryGet(CameraHandle handle)
	{
		auto it = m_cameras.find(handle.id);
		return (it != m_cameras.end()) ? &it->second : nullptr;
	}

	const Camera* CameraManager::TryGet(CameraHandle handle) const
	{
		auto it = m_cameras.find(handle.id);
		return (it != m_cameras.end()) ? &it->second : nullptr;
	}

	void CameraManager::SetMainCamera(CameraHandle handle)
	{
		AE_PROFILE_ZONE();
		m_mainCamera = handle;
	}

	Camera* CameraManager::TryGetMainCamera()
	{
		return TryGet(m_mainCamera);
	}

	const Camera* CameraManager::TryGetMainCamera() const
	{
		return TryGet(m_mainCamera);
	}

	const Camera* CameraManager::TryGetEditorCamera() const
	{
		const Camera* const editor = TryGet(m_editorCamera);
		return editor != nullptr ? editor : TryGetMainCamera();
	}

	Camera* CameraManager::TryGetEditorCamera()
	{
		Camera* const editor = TryGet(m_editorCamera);
		return editor != nullptr ? editor : TryGetMainCamera();
	}

	void CameraManager::Update(const Input& input, float dt)
	{
		AE_PROFILE_ZONE();
		for (auto& [id, cam]: m_cameras)
		{
			cam.Update(input, dt);
		}
	}
} // namespace aether
