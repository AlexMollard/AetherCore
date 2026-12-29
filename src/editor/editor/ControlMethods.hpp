#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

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

	// The render thread writes a capture from a frame the main thread has not produced yet,
	// so a handler that waited for it here would stop the frame it is waiting for.
	[[nodiscard]] inline std::function<std::optional<nlohmann::json>()> ReplyWhenCaptured(std::future<std::string> capture,
	        std::string path,
	        std::string failure,
	        std::chrono::milliseconds timeout = std::chrono::seconds(8))
	{
		return [capture = std::make_shared<std::future<std::string>>(std::move(capture)), path = std::move(path), failure = std::move(failure),
		               deadline = std::chrono::steady_clock::now() + timeout]() -> std::optional<nlohmann::json>
		{
			if (capture->wait_for(std::chrono::seconds(0)) == std::future_status::ready)
			{
				const std::string saved = capture->get();
				return saved.empty() ? nlohmann::json{{"error", failure}} : nlohmann::json{{"path", saved}};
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

	// 2D authoring group (tile painting, atlas slicing, animation creation,
	// editor camera, asset discovery) - defined in ControlMethods2D.cpp.
	void Append2DAuthoringMethods(std::vector<ControlMethod>& methods);

	// Twinsanity flavor group (the beach level bake) - defined in ControlMethodsTwinsanity.cpp.
	void AppendTwinsanityMethods(std::vector<ControlMethod>& methods);

	// Pixel-art canvas group (new/open/save, per-pixel + shape edits, read-back) -
	// defined in ControlMethodsPixel.cpp. Operates on the shared PixelArtDocument.
	void AppendPixelArtMethods(std::vector<ControlMethod>& methods);
} // namespace aether::editor
