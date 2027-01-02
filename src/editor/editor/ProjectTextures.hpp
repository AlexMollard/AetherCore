#pragma once

#include <filesystem>
#include <memory>

namespace aether
{
	class ServiceContainer;
}

namespace aether::editor
{
	// Makes the editor load a project's images compressed, as its published game does. They come from the
	// packer's own cache: an image missing there shows uncompressed while a background thread cooks it.
	class ProjectTextures
	{
	public:
		explicit ProjectTextures(const std::filesystem::path& projectRoot);
		~ProjectTextures();

		ProjectTextures(const ProjectTextures&) = delete;
		ProjectTextures& operator=(const ProjectTextures&) = delete;

		// Swaps in what has finished cooking, a few images a frame. Main thread.
		void Update(ServiceContainer& services);

	private:
		struct State;
		std::shared_ptr<State> m_state;
	};
} // namespace aether::editor
