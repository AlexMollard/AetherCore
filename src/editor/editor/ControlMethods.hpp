#pragma once

#include <charconv>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "rendering/ScreenshotService.hpp"

namespace aether
{
	class ServiceContainer;
}

namespace aether::editor
{
	// render graph, so they only ever run on the main thread (see
	struct MethodContext
	{
		ServiceContainer& services;
		std::uint64_t frameIndex = 0;
		double fps = 0.0;
		// Set by a handler whose result needs more frames. The server ignores the handler's
		// return value, polls this once per frame, and replies when it yields a result.
		std::function<std::optional<nlohmann::json>()> later;
	};

	// The n in "RenderGraph.Transient.Aliased[n]" or "...Pooled[n]"; nothing for any other texture.
	[[nodiscard]] inline std::optional<std::uint32_t> ParseHeapTransient(std::string_view name)
	{
		constexpr std::string_view kAliased = "RenderGraph.Transient.Aliased[";
		constexpr std::string_view kPooled = "RenderGraph.Transient.Pooled[";
		const std::string_view prefix = name.starts_with(kAliased) ? kAliased : kPooled;
		if (!name.starts_with(prefix) || !name.ends_with(']'))
		{
			return std::nullopt;
		}
		const std::string_view digits = name.substr(prefix.size(), name.size() - prefix.size() - 1);
		std::uint32_t index = 0;
		const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), index);
		if (error != std::errc{} || end != digits.data() + digits.size())
		{
			return std::nullopt;
		}
		return index;
	}

	// The render thread writes a capture from a frame the main thread has not produced yet,
	// so a handler that waited for it here would stop the frame it is waiting for.
	[[nodiscard]] inline std::function<std::optional<nlohmann::json>()> ReplyWhenCaptured(std::future<std::string> capture,
	        std::string path,
	        std::string failure,
	        bool preview = false,
	        std::chrono::milliseconds timeout = std::chrono::seconds(8))
	{
		return [preview, capture = std::make_shared<std::future<std::string>>(std::move(capture)), path = std::move(path), failure = std::move(failure),
		               deadline = std::chrono::steady_clock::now() + timeout]() -> std::optional<nlohmann::json>
		{
			if (capture->wait_for(std::chrono::seconds(0)) == std::future_status::ready)
			{
				const std::string saved = capture->get();
				nlohmann::json reply = saved.empty() ? nlohmann::json{{"error", failure}} : nlohmann::json{{"path", saved}};
				if (preview && !saved.empty())
				{
					reply["preview"] = ScreenshotService::PreviewPath(saved);
				}
				return reply;
			}
			if (std::chrono::steady_clock::now() >= deadline)
			{
				return nlohmann::json{{"path", path}, {"status", "requested (still saving)"}};
			}
			return std::nullopt;
		};
	}

	using MethodHandler = std::function<nlohmann::json(const nlohmann::json& params, MethodContext& ctx)>;

	struct ControlMethod
	{
		std::string name;
		std::string tool;
		std::string description;
		bool mutates = false;
		nlohmann::json paramsSchema;
		MethodHandler handler;
	};

	[[nodiscard]] std::vector<ControlMethod> BuildControlMethods();

	// scene.add_script, also used by scene.create_many. Defined in ControlMethods2D.cpp.
	[[nodiscard]] nlohmann::json AddGameplayScript(const nlohmann::json& params, MethodContext& ctx);

	// 2D authoring group (tile painting, atlas slicing, animation creation,
	// editor camera, asset discovery) - defined in ControlMethods2D.cpp.
	void Append2DAuthoringMethods(std::vector<ControlMethod>& methods);

	// Character clips and animation graphs - defined in ControlMethodsAnimation.cpp.
	void AppendAnimationMethods(std::vector<ControlMethod>& methods);

	// Twinsanity flavor group (the beach level bake) - defined in ControlMethodsTwinsanity.cpp.
	void AppendTwinsanityMethods(std::vector<ControlMethod>& methods);

	// Pixel-art canvas group (new/open/save, per-pixel + shape edits, read-back) -
	// defined in ControlMethodsPixel.cpp. Operates on the shared PixelArtDocument.
	void AppendPixelArtMethods(std::vector<ControlMethod>& methods);
} // namespace aether::editor
