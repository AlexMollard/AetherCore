#include "editor/ProjectTextures.hpp"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "AssetPipeline.hpp"
#include "AssetProcessor.hpp"
#include "CookCache.hpp"
#include "ThreadPool.hpp"

#include "IEngineRuntime.hpp"
#include "assets/AssetManager.hpp"
#include "imgui/ImguiSubsystem.hpp"
#include "material/Texture.hpp"
#include "material/TextureRegistry.hpp"
#include "utils/Logger.hpp"
#include "utils/ServiceContainer.hpp"

namespace aether::editor
{
	namespace fs = std::filesystem;

	namespace
	{
		constexpr std::string_view kMount = "project://";
		constexpr std::size_t kSwapsPerFrame = 4;
		constexpr int kRetryFrames = 60;

		std::optional<std::vector<std::byte>> Unpacked(std::vector<std::byte> data, std::uint32_t flags, std::uint64_t rawSize)
		{
			if ((flags & PAK_FLAG_ZSTD) == 0u)
			{
				return data;
			}
			std::vector<std::byte> raw(static_cast<std::size_t>(rawSize));
			if (ZSTD_isError(ZSTD_decompress(raw.data(), raw.size(), data.data(), data.size())) != 0u)
			{
				return std::nullopt;
			}
			return raw;
		}
	} // namespace

	// Loading threads reach this through the hook, so it may outlive its owner by one call.
	struct ProjectTextures::State
	{
		explicit State(const fs::path& projectRoot)
		      : root(projectRoot), cache(projectRoot, assetpipeline::PackOptions{}.target, assetpipeline::PackOptions{}.compressionLevel),
		        // Half the processor: whoever is editing needs the rest.
		        pool(std::max(1u, std::thread::hardware_concurrency() / 2))
		{
		}

		std::optional<std::vector<std::byte>> Find(std::string_view path, TextureColorSpace colorSpace, std::span<const std::byte> image)
		{
			if (!path.starts_with(kMount))
			{
				return std::nullopt;
			}
			std::string virtualPath(path.substr(kMount.size()));
			const fs::path diskPath = root / assetpipeline::Utf8Path(virtualPath);
			if (virtualPath.starts_with('.') || !assetpipeline::CookCache::Covers(diskPath))
			{
				return std::nullopt;
			}

			std::string key = cache.Key(virtualPath, image);
			assetpipeline::PakFileResult cooked;
			if (cache.Load(key, cooked))
			{
				if (colorSpace == TextureColorSpace::Srgb)
				{
					return Unpacked(std::move(cooked.data), cooked.flags, cooked.rawSize);
				}
				if (cooked.extraFiles.size() == 1)
				{
					auto& data = cooked.extraFiles.front();
					return Unpacked(std::move(data.data), data.flags, data.rawSize);
				}
				return std::nullopt;
			}

			const std::scoped_lock lock(mutex);
			if (!cancel && requested.insert(std::move(key)).second)
			{
				pool.submit([this, path = std::string(path), virtualPath = std::move(virtualPath), diskPath] { Cook(path, virtualPath, diskPath); });
			}
			return std::nullopt;
		}

		void Cook(const std::string& path, const std::string& virtualPath, const fs::path& diskPath)
		{
			std::vector<std::byte> source;
			if (cancel || !assetpipeline::ReadWholeFile(diskPath, source))
			{
				return;
			}
			const std::string key = cache.Key(virtualPath, source);
			const auto result = assetpipeline::ProcessBytes(std::move(source), virtualPath, diskPath, root, assetpipeline::PackOptions{}.compressionLevel, false, &cancel);
			if (cancel)
			{
				return;
			}
			if (!result.ok)
			{
				AE_WARN(LogCategory::App, "Could not compress '{}', so it stays uncompressed: {}", path, result.errorMsg);
				return;
			}
			cache.Store(key, result);
			const std::scoped_lock lock(mutex);
			ready.push_back(path);
		}

		const fs::path root;
		assetpipeline::CookCache cache;
		std::atomic_bool cancel = false;
		std::mutex mutex;
		std::set<std::string> requested; // cache keys, so an image that fails is not tried again
		std::vector<std::string> ready;
		int framesUntilRetry = 0;
		assetpipeline::ThreadPool pool; // last: its threads use everything above
	};

	ProjectTextures::ProjectTextures(const fs::path& projectRoot)
	      : m_state(std::make_shared<State>(projectRoot))
	{
		Texture::SetCookedSource([state = m_state](std::string_view path, TextureColorSpace colorSpace, std::span<const std::byte> image) { return state->Find(path, colorSpace, image); });
	}

	ProjectTextures::~ProjectTextures()
	{
		m_state->cancel = true;
		Texture::SetCookedSource({});
	}

	void ProjectTextures::Update(ServiceContainer& services)
	{
		State& state = *m_state;
		if (state.framesUntilRetry > 0)
		{
			--state.framesUntilRetry;
			return;
		}
		std::vector<std::string> paths;
		{
			const std::scoped_lock lock(state.mutex);
			const auto count = std::min(state.ready.size(), kSwapsPerFrame);
			paths.assign(std::make_move_iterator(state.ready.begin()), std::make_move_iterator(state.ready.begin() + static_cast<std::ptrdiff_t>(count)));
			state.ready.erase(state.ready.begin(), state.ready.begin() + static_cast<std::ptrdiff_t>(count));
		}
		if (paths.empty())
		{
			return;
		}

		auto& registry = services.Get<AssetManager>().GetTextureRegistry();
		const auto* imgui = services.TryGet<ImguiSubsystem>();
		std::vector<std::string> waiting;
		services.Get<IEngineRuntime>().RunExclusive(QuiesceMode::Drain, [&]
		{
			for (std::string& path: paths)
			{
				// An editor panel showing the image holds its view, so that one waits until the panel lets go.
				if (!registry.Reload(path, [imgui](gpu::ImageView view) { return imgui != nullptr && imgui->IsViewRegistered(view); }))
				{
					waiting.push_back(std::move(path));
				}
			}
		});
		if (!waiting.empty())
		{
			const std::scoped_lock lock(state.mutex);
			state.ready.insert(state.ready.end(), std::make_move_iterator(waiting.begin()), std::make_move_iterator(waiting.end()));
			if (state.ready.size() == waiting.size())
			{
				state.framesUntilRetry = kRetryFrames;
			}
		}
	}
} // namespace aether::editor
