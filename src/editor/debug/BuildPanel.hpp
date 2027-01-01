#pragma once

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "debug/DebugPanel.hpp"
#include "editor/EditorProjectActions.hpp"
#include "editor/publish/PublishPlan.hpp"

namespace aether::app
{
	struct EditorProjectContext;
}

namespace aether::editor
{
	// Everything that turns the open project into something runnable: publish, and the repairs
	// it sometimes needs. Split out of ProjectPanel, which is about what the project IS
	// rather than what you build from it.
	class BuildPanel final : public DebugPanel
	{
	public:
		~BuildPanel() override;

		std::string_view GetName() const override
		{
			return "Build";
		}

		[[nodiscard]] bool DefaultVisible() const override
		{
			return false;
		}

		// Follows a running publish, whether or not the window is open.
		void OnUpdate(app::LayerContext& context) override;
		void OnImGui(app::LayerContext& context) override;

	private:
		struct PublishTask
		{
			std::atomic<float> completion = 0.0f;
			std::atomic<bool> cancelled = false;
			std::mutex mutex;
			std::string stage;
		};

		// One status for the whole panel. Four parallel status/succeeded pairs was the old
		// shape, and it meant a stale pack message sat under a fresh publish failure.
		struct ActionStatus
		{
			std::string message;
			std::string remediation;
			bool ok = false;
			std::filesystem::path output;
			std::filesystem::path report;
			std::filesystem::path executable;
			std::vector<std::string> warnings;
		};

		[[nodiscard]] bool Publishing() const
		{
			return m_publishFuture.valid();
		}

		void DrawTarget(const app::EditorProjectContext& project, const PublishPlan& plan);
		// Returns whether a publish could get through.
		[[nodiscard]] bool DrawChecks(app::LayerContext& context, const app::EditorProjectContext& project, const PublishPlan& plan);
		void StartPublish(const EditorProjectActions& actions, const app::EditorProjectContext& project);
		void DrawPublishProgress();
		void DrawStatus();
		void DrawRepairs(const EditorProjectActions& actions, const app::EditorProjectContext& project);
		void NotifyPublished(app::LayerContext& context, const EditorProjectActionResult& result);
		void SetStatus(const EditorProjectActionResult& result);

		int m_publish_target = 0;
		ActionStatus m_status;
		std::filesystem::path m_lastPublishPath;
		std::future<EditorProjectActionResult> m_publishFuture;
		// Kept after the publish ends, so its steps stay readable.
		std::shared_ptr<PublishTask> m_publishTask;
		// Empty for a web publish, which reports itself as one step.
		std::vector<std::string> m_steps;
		std::size_t m_step = 0;
		std::string m_publishedProject;
		std::chrono::steady_clock::time_point m_publishStart;
		// The stage last sent to the notification.
		std::string m_notifiedStage;

		double m_checkAgain = 0.0;
		std::filesystem::path m_checkedProject;
		std::string m_startupScene;
		std::string m_startupError;
		bool m_runtimeMissing = false;
		bool m_hasIcon = false;
	};
} // namespace aether::editor
