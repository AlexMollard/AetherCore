#include "AetherCore.hpp"
#include "debug/BuildPanel.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/InspectorWidgets.hpp"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include <imgui.h>

#ifdef _WIN32
#	include <Windows.h>
#	include <shellapi.h>
#endif

#include "Icons.hpp"
#include "io/PlatformPaths.hpp"
#include "editor/EditorProjectContext.hpp"
#include "debug/EditorWindowActions.hpp"
#include "editor/EditorProjectPublisher.hpp"
#include "editor/Notifications.hpp"
#include "platform/Window.hpp"
#include "editor/publish/PublishIcon.hpp"
#include "editor/publish/PublishSteps.hpp"
#include "editor/publish/PublishVerify.hpp"
#include "layers/AppLayer.hpp"
#include "project/ProjectStartupScene.hpp"
#include "scripting/CSharpScriptingSubsystem.hpp"
#include "utils/Profiler.hpp"

namespace aether::editor
{
	namespace
	{
		std::string DisplayPath(const std::filesystem::path& path)
		{
			return io::PlatformPaths::PathToUtf8(path.lexically_normal());
		}

		bool FolderExists(const std::filesystem::path& path)
		{
			std::error_code ec;
			return std::filesystem::is_directory(path, ec);
		}

		void OpenFolderInShell(const std::filesystem::path& path)
		{
#ifdef _WIN32
			if (path.empty())
			{
				return;
			}
			ShellExecuteW(nullptr, L"open", path.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
			static_cast<void>(path);
#endif
		}

		// Launch the published game detached, with its working directory set to the build
		// folder so the runtime resolves data/ (engine.pak, project.pak, ...).
		void LaunchGameBuild(const std::filesystem::path& exe)
		{
#ifdef _WIN32
			ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, exe.parent_path().c_str(), SW_SHOWNORMAL);
#else
			static_cast<void>(exe);
#endif
		}

		using chrome::StateRow;
	} // namespace

	BuildPanel::~BuildPanel()
	{
		// A future from std::async blocks in its destructor until the task finishes, so
		// tearing the editor down mid-publish would stall shutdown until the pack + shader +
		// dotnet build completed. The task is self-contained, so hand an in-flight future to
		// a detached waiter instead of blocking teardown on it.
		if (m_publishFuture.valid())
		{
			std::thread([f = std::move(m_publishFuture)]() mutable { f.wait(); }).detach();
		}
	}

	void BuildPanel::SetStatus(const EditorProjectActionResult& result)
	{
		m_status.ok = result.succeeded;
		m_status.message = result.message;
		m_status.remediation = result.remediation;
		m_status.output = result.outputPath;
		m_status.report = result.reportPath;
		m_status.executable = result.executable;
		m_status.warnings = result.warnings;
	}

	void BuildPanel::DrawTarget(const app::EditorProjectContext& project, const PublishPlan& plan)
	{
		ImGui::BeginDisabled(Publishing());
		const std::string targets = std::format("Desktop, {}", plan.platformName.empty() || m_publish_target == 1 ? "Windows" : plan.platformName);
		const char* names[] = {targets.c_str(), "Web, 2D games in the browser"};
		iw::PropLabel("Target");
		if (ImGui::BeginCombo("##target", names[m_publish_target]))
		{
			for (int i = 0; i < 2; ++i)
			{
				if (ImGui::Selectable(names[i], i == m_publish_target))
				{
					m_publish_target = i;
				}
			}
			ImGui::EndCombo();
		}
		ImGui::EndDisabled();

		// Inside the project the short path says enough; the tooltip has the whole of it.
		const std::filesystem::path shortDir = plan.outputDir.lexically_relative(project.root);
		const bool inside = !shortDir.empty() && *shortDir.begin() != "..";
		std::string output = inside ? shortDir.generic_string() : DisplayPath(plan.outputDir);
		const float square = ImGui::GetFrameHeight();
		iw::LabelColumn("Output");
		ImGui::SetNextItemWidth(-(square + 6.0f));
		ImGui::PushStyleColor(ImGuiCol_Text, chrome::kMuted);
		ImGui::InputText("##output", output.data(), output.size() + 1, ImGuiInputTextFlags_ReadOnly);
		ImGui::PopStyleColor();
		ImGui::SetItemTooltip("%s", DisplayPath(plan.outputDir).c_str());
		ImGui::SameLine(0.0f, 6.0f);
		const bool exists = FolderExists(plan.outputDir);
		ImGui::BeginDisabled(!exists);
		if (chrome::GhostIconButton(ICON_FA_FOLDER_OPEN, "##openOutput", ImVec2(square, square)))
		{
			OpenFolderInShell(plan.outputDir);
		}
		ImGui::EndDisabled();
		ImGui::SetItemTooltip("%s", exists ? "Open this folder" : "Made by the first publish");
	}

	bool BuildPanel::DrawChecks(app::LayerContext& context, const app::EditorProjectContext& project, const PublishPlan& plan)
	{
		// The project file can change under the editor, but not sixty times a second.
		if (ImGui::GetTime() >= m_checkAgain || m_checkedProject != project.projectFile)
		{
			m_checkAgain = ImGui::GetTime() + 1.0;
			m_checkedProject = project.projectFile;
			m_startupScene = app::ReadProjectStartupScene(project.projectFile);
			m_startupError.clear();
			app::ValidateProjectStartupScene(project.scenesDir, m_startupScene, m_startupError, project.root);
			const auto* host = scripting::DotNetHost::Active();
			m_runtimeMissing = project.language == app::GameplayLanguage::CSharp && VerifyManagedRuntimeSource(plan.bundleDir, host != nullptr ? host->Runtime() : scripting::DotNetRuntimePaths{}).has_value();
			std::error_code ec;
			m_hasIcon = std::filesystem::is_regular_file(project.root / kProjectIconPath, ec);
		}
		const bool startup = m_startupError.empty();
		// Publishing finds this out too, but only after it has packed the whole project.
		const bool runtime = !m_runtimeMissing || plan.target == PublishTarget::Web;
		if (!iw::SectionHeader(ICON_FA_LIST_CHECK "  Ready to publish?", ImGuiTreeNodeFlags_DefaultOpen))
		{
			return startup && runtime;
		}

		constexpr const char* kGood = ICON_FA_CIRCLE_CHECK;
		constexpr const char* kCareful = ICON_FA_TRIANGLE_EXCLAMATION;
		StateRow(startup ? kGood : ICON_FA_CIRCLE_XMARK, startup ? chrome::kSuccess : chrome::kError, "Startup scene", startup ? m_startupScene : m_startupScene.empty() ? "not set" : m_startupScene + " is missing");
		if (!startup)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, chrome::kMuted);
			ImGui::TextWrapped("Choose one in the Project window, or with the star in the Scenes list.");
			ImGui::PopStyleColor();
		}

		if (project.language == app::GameplayLanguage::CSharp)
		{
			const auto* scripting = context.TryGet<app::scripting::CSharpScriptingSubsystem>();
			if (scripting != nullptr && scripting->IsBuilding())
			{
				StateRow(ICON_FA_ARROWS_ROTATE, chrome::kAccentHi, "C# scripts", "building");
			}
			else if (scripting != nullptr && !scripting->ScriptErrors().empty())
			{
				StateRow(kCareful, chrome::kWarning, "C# scripts", "errors, see the Console");
			}
			else
			{
				const std::size_t count = scripting != nullptr ? scripting->GetScriptTypeNames().size() : 0;
				StateRow(kGood, chrome::kSuccess, "C# scripts", count == 0 ? "none" : "built");
			}
			if (!runtime)
			{
				StateRow(ICON_FA_CIRCLE_XMARK, chrome::kError, ".NET runtime", "not with this editor");
				ImGui::PushStyleColor(ImGuiCol_Text, chrome::kMuted);
				ImGui::TextWrapped("A published C# game carries its own .NET. Install the .NET 10 runtime, then reopen the project.");
				ImGui::PopStyleColor();
			}
		}
		StateRow(m_hasIcon ? kGood : ICON_FA_CIRCLE_INFO, m_hasIcon ? chrome::kSuccess : chrome::kMuted, "Icon", m_hasIcon ? "assets/icon.png" : "the engine's");
		if (!m_hasIcon)
		{
			ImGui::SetItemTooltip("Save a square picture as assets/icon.png to give the game its own.");
		}
		if (plan.shippableConfig || plan.target == PublishTarget::Web)
		{
			StateRow(kGood, chrome::kSuccess, "Build type", plan.target == PublishTarget::Web ? "Release" : plan.configName);
		}
		else
		{
			StateRow(kCareful, chrome::kWarning, "Build type", plan.configName + ", for testing");
		}
		ImGui::Dummy(ImVec2(0.0f, 2.0f));
		return startup && runtime;
	}

	void BuildPanel::StartPublish(const EditorProjectActions& actions, const app::EditorProjectContext& project)
	{
		m_status = {};
		m_steps.clear();
		m_step = 0;
		m_lastPublishPath.clear();
		if (m_publish_target == 0)
		{
			for (const PublishStep& step: PublishStepList())
			{
				m_steps.emplace_back(step.name);
			}
		}
		m_publishedProject = project.name;
		m_publishStart = std::chrono::steady_clock::now();
		m_notifiedStage.clear();
		m_publishTask = std::make_shared<PublishTask>();
		const auto publishAction = m_publish_target == 1 ? actions.publishWebProject : actions.publishProject;
		m_publishFuture = std::async(std::launch::async,
		        [publishAction, projectCopy = project, task = m_publishTask]()
		        {
			        return publishAction(projectCopy,
			                [task](const float completion, const std::string_view stage)
			                {
				                task->completion.store(completion, std::memory_order_release);
				                const std::scoped_lock lock(task->mutex);
				                task->stage = std::string(stage);
				                return !task->cancelled.load(std::memory_order_acquire);
			                });
		        });
	}

	void BuildPanel::DrawPublishProgress()
	{
		if (m_publishTask == nullptr)
		{
			return;
		}
		std::string stage;
		{
			const std::scoped_lock lock(m_publishTask->mutex);
			stage = m_publishTask->stage;
		}
		const float completion = m_publishTask->completion.load(std::memory_order_acquire);
		const bool running = Publishing();
		if (running)
		{
			m_step = static_cast<std::size_t>(std::lround(completion * static_cast<float>(m_steps.size())));
		}

		const ImVec2 header = ImGui::GetCursorScreenPos();
		const float width = ImGui::GetContentRegionAvail().x;
		const bool cancelled = m_publishTask->cancelled.load(std::memory_order_acquire);
		const bool open = iw::SectionHeader(running ? (cancelled ? ICON_FA_CLOCK "  Cancelling###publishing" : ICON_FA_CLOCK "  Publishing###publishing") : cancelled && !m_status.ok ? ICON_FA_CIRCLE_XMARK "  Cancelled###publishing" : m_status.ok ? ICON_FA_CIRCLE_CHECK "  Published###publishing" : ICON_FA_CIRCLE_XMARK "  Could not publish###publishing", ImGuiTreeNodeFlags_DefaultOpen);
		if (!m_steps.empty() && running)
		{
			const float font = ImGui::GetFontSize() * 0.9f;
			const std::string count = std::format("{} of {}", std::min(m_step + 1, m_steps.size()), m_steps.size());
			const ImVec2 size = chrome::MeasureSized(font, count.c_str());
			chrome::TextSized(ImGui::GetWindowDrawList(), font, ImVec2(header.x + width - size.x - 4.0f, header.y + (ImGui::GetItemRectSize().y - size.y) * 0.5f), chrome::kMuted, count.c_str());
		}
		if (!open)
		{
			return;
		}

		if (running)
		{
			const ImVec2 bar = ImGui::GetCursorScreenPos();
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			drawList->AddRectFilled(bar, ImVec2(bar.x + width, bar.y + 7.0f), chrome::U32(chrome::kPanelHi), 3.0f);
			drawList->AddRectFilled(bar, ImVec2(bar.x + width * std::max(completion, 0.03f), bar.y + 7.0f), chrome::U32(chrome::kAccent), 3.0f);
			ImGui::Dummy(ImVec2(width, 9.0f));
			if (m_steps.empty())
			{
				StateRow(ICON_FA_ARROWS_ROTATE, chrome::kAccentHi, stage.empty() ? "Starting" : stage.c_str(), "Working");
			}
		}
		for (std::size_t i = 0; i < m_steps.size(); ++i)
		{
			if (i < m_step || (!running && m_status.ok))
			{
				StateRow(ICON_FA_CIRCLE_CHECK, chrome::kSuccess, m_steps[i].c_str(), "Done");
			}
			else if (i > m_step || (!running && cancelled))
			{
				StateRow(std::to_string(i + 1).c_str(), chrome::kMuted, m_steps[i].c_str(), "", chrome::kMuted);
			}
			else if (running)
			{
				StateRow(ICON_FA_ARROWS_ROTATE, chrome::kAccentHi, m_steps[i].c_str(), "Working");
			}
			else
			{
				StateRow(ICON_FA_CIRCLE_XMARK, chrome::kError, m_steps[i].c_str(), "Failed");
			}
		}
		if (running && !m_steps.empty() && !cancelled && chrome::OutlineButton("Cancel##publish", ImVec2(110.0f, 0.0f)))
		{
			m_publishTask->cancelled.store(true, std::memory_order_release);
		}
		ImGui::Dummy(ImVec2(0.0f, 2.0f));
	}

	void BuildPanel::NotifyPublished(app::LayerContext& context, const EditorProjectActionResult& result)
	{
		if (auto* window = context.TryGet<Window>())
		{
			window->SetTaskbarProgress(-1.0f);
			window->RequestAttention();
		}
		const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - m_publishStart).count();
		Notice notice{.key = "publish", .replaces = true};
		if (result.succeeded)
		{
			std::uintmax_t bytes = 0;
			std::error_code ec;
			for (const auto& entry: std::filesystem::recursive_directory_iterator(result.outputPath, ec))
			{
				const std::uintmax_t size = entry.is_regular_file(ec) ? entry.file_size(ec) : 0;
				bytes += ec ? 0 : size;
			}
			notice.kind = NoticeKind::Success;
			notice.title = "Published " + m_publishedProject;
			notice.detail = std::format("{:.1f} MB in {} s", static_cast<double>(bytes) / (1024.0 * 1024.0), seconds);
			if (!result.executable.empty())
			{
				notice.actions.push_back({"Run it", [exe = result.executable](app::LayerContext&) { LaunchGameBuild(exe); }});
			}
			notice.actions.push_back({"Open folder", [folder = result.outputPath](app::LayerContext&) { OpenFolderInShell(folder); }});
		}
		else if (m_publishTask->cancelled.load(std::memory_order_acquire))
		{
			notice.kind = NoticeKind::Info;
			notice.title = "Publishing cancelled";
			notice.detail = "The last good build is as it was.";
		}
		else
		{
			notice.kind = NoticeKind::Error;
			notice.title = "Could not publish " + m_publishedProject;
			notice.detail = result.message + (result.remediation.empty() ? "" : "\n" + result.remediation);
			notice.actions.push_back({"Show steps", [](app::LayerContext& now) { now.Get<EditorWindowActions>().focusWindow("Build"); }});
		}
		Notifications::Get().Post(std::move(notice));
	}

	void BuildPanel::OnUpdate(app::LayerContext& context)
	{
		if (!m_publishFuture.valid())
		{
			return;
		}
		// The publish itself runs on a worker, but this poll is what notices it finished and
		// what keeps the progress readable. An idle editor would check once every idle
		// interval and show a frozen panel until then.
		if (auto* engine = context.TryGet<AetherCore>())
		{
			engine->RequestActivity();
		}
		if (m_publishFuture.wait_for(std::chrono::seconds{0}) != std::future_status::ready)
		{
			const bool cancelled = m_publishTask->cancelled.load(std::memory_order_acquire);
			std::string stage;
			{
				const std::scoped_lock lock(m_publishTask->mutex);
				stage = cancelled ? "Stopping after this step" : m_publishTask->stage.empty() ? "Starting" : m_publishTask->stage;
			}
			if (stage == m_notifiedStage)
			{
				return;
			}
			m_notifiedStage = stage;
			// A web publish is one long step, so there is neither a fraction to show nor a place to stop.
			const float progress = m_steps.empty() ? -1.0f : m_publishTask->completion.load(std::memory_order_acquire);
			if (auto* window = context.TryGet<Window>(); window != nullptr && progress >= 0.0f)
			{
				window->SetTaskbarProgress(progress);
			}
			Notice notice{.kind = NoticeKind::Progress, .title = "Publishing " + m_publishedProject, .detail = std::move(stage), .key = "publish", .progress = progress, .replaces = true};
			if (!m_steps.empty() && !cancelled)
			{
				notice.actions.push_back({"Cancel", [task = m_publishTask](app::LayerContext&) { task->cancelled.store(true, std::memory_order_release); }, true});
			}
			Notifications::Get().Post(std::move(notice));
			return;
		}
		// The last step to report before a failure is the one that failed.
		m_step = static_cast<std::size_t>(std::lround(m_publishTask->completion.load(std::memory_order_acquire) * static_cast<float>(m_steps.size())));
		EditorProjectActionResult result;
		try
		{
			result = m_publishFuture.get();
		}
		catch (const std::exception& ex)
		{
			result = {.succeeded = false, .message = std::string("Publishing failed: ") + ex.what()};
		}
		// Cancelling is no failure to give advice on; the list of steps already says it.
		if (result.succeeded || !m_publishTask->cancelled.load(std::memory_order_acquire))
		{
			SetStatus(result);
		}
		if (result.succeeded)
		{
			m_lastPublishPath = result.outputPath;
		}
		NotifyPublished(context, result);
	}

	void BuildPanel::DrawStatus()
	{
		if (!m_status.message.empty())
		{
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextColored(m_status.ok ? chrome::kSuccess : chrome::kError, "%s", m_status.message.c_str());
			if (!m_status.remediation.empty())
			{
				ImGui::TextDisabled("%s", m_status.remediation.c_str());
			}
			for (const std::string& warning: m_status.warnings)
			{
				ImGui::TextColored(chrome::kWarning, ICON_FA_TRIANGLE_EXCLAMATION "  %s", warning.c_str());
			}
			if (!m_status.report.empty())
			{
				ImGui::TextDisabled("Verification report: %s", DisplayPath(m_status.report).c_str());
			}
			ImGui::PopTextWrapPos();
			ImGui::Dummy(ImVec2(0.0f, 2.0f));
		}
		if (m_lastPublishPath.empty())
		{
			return;
		}

		const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
		const bool web = m_lastPublishPath.parent_path().filename() == "Web";
		if (!web)
		{
			std::error_code ec;
			ImGui::BeginDisabled(!std::filesystem::exists(m_status.executable, ec));
			if (chrome::OutlineButton(ICON_FA_PLAY "  Run the game", ImVec2(half, 0.0f)))
			{
				LaunchGameBuild(m_status.executable);
			}
			ImGui::EndDisabled();
			ImGui::SameLine();
		}
		ImGui::BeginDisabled(!FolderExists(m_lastPublishPath));
		if (chrome::OutlineButton(ICON_FA_FOLDER_OPEN "  Open folder", ImVec2(half, 0.0f)))
		{
			OpenFolderInShell(m_lastPublishPath);
		}
		ImGui::EndDisabled();
		if (web)
		{
			ImGui::TextWrapped("Upload the ZIP to a game host, or serve this folder over HTTPS or localhost. Browser games cannot run from file://.");
		}
		ImGui::Dummy(ImVec2(0.0f, 2.0f));
	}

	void BuildPanel::DrawRepairs(const EditorProjectActions& actions, const app::EditorProjectContext& project)
	{
		if (!iw::SectionHeader(ICON_FA_GEAR "  Repair and rebuild", ImGuiTreeNodeFlags_DefaultOpen))
		{
			return;
		}
		const auto row = [this](const char* icon, const char* name, const char* when, const auto& run)
		{
			if (!run)
			{
				return;
			}
			const float font = ImGui::GetFontSize();
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			const float width = ImGui::GetContentRegionAvail().x;
			const float height = font * 2.1f + 8.0f;
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			drawList->AddText(ImVec2(pos.x + 4.0f, pos.y + (height - font) * 0.5f), chrome::U32(chrome::kMuted), icon);
			drawList->AddText(ImVec2(pos.x + font * 1.8f, pos.y + 3.0f), chrome::U32(chrome::kText), name);
			chrome::TextSized(drawList, font * 0.88f, ImVec2(pos.x + font * 1.8f, pos.y + 4.0f + font * 1.1f), chrome::kMuted, when);
			const float button = chrome::ButtonWidth("Run") + 8.0f;
			ImGui::SetCursorScreenPos(ImVec2(pos.x + width - button, pos.y + (height - ImGui::GetFrameHeight()) * 0.5f));
			ImGui::PushID(name);
			if (chrome::OutlineButton("Run", ImVec2(button, 0.0f)))
			{
				// Whatever the last publish said is no longer the news.
				m_publishTask.reset();
				m_lastPublishPath.clear();
				SetStatus(run());
			}
			ImGui::PopID();
			ImGui::SetCursorScreenPos(pos);
			ImGui::Dummy(ImVec2(width, height));
		};
		using Run = std::function<EditorProjectActionResult()>;
		ImGui::BeginDisabled(Publishing());
		row(ICON_FA_CUBES, "Rebuild engine pak", "When engine files look out of date", actions.rebuildEnginePak);
		row(ICON_FA_BOLT, "Recompile shaders", "When materials look wrong", actions.recompileShaders);
		row(ICON_FA_FOLDER, "Pack project only", "Without building the game", actions.packProject ? Run([&] { return actions.packProject(project); }) : Run{});
		ImGui::EndDisabled();
	}

	void BuildPanel::OnImGui(app::LayerContext& context)
	{
		AE_PROFILE_ZONE();

		BeginWindow();

		const auto* project = context.TryGet<app::EditorProjectContext>();
		const auto* actions = context.TryGet<EditorProjectActions>();
		if (project == nullptr || !project->IsLoaded() || actions == nullptr)
		{
			chrome::EmptyState(ICON_FA_CUBE, "No project open");
			ImGui::End();
			return;
		}

		const PublishPlan plan = PlanPublish(*project, m_publish_target == 1 ? PublishTarget::Web : PublishTarget::Desktop);
		chrome::PanelHeader(("Publish " + project->name).c_str(), nullptr, ICON_FA_ROCKET);
		DrawTarget(*project, plan);
		ImGui::Dummy(ImVec2(0.0f, 2.0f));

		const bool ready = DrawChecks(context, *project, plan);
		const bool canPublish = static_cast<bool>(m_publish_target == 1 ? actions->publishWebProject : actions->publishProject);
		ImGui::BeginDisabled(!ready || !canPublish || Publishing());
		if (chrome::PrimaryButton(ICON_FA_ROCKET "  Publish", ImVec2(-FLT_MIN, ImGui::GetFrameHeight() * 1.35f)))
		{
			StartPublish(*actions, *project);
		}
		ImGui::EndDisabled();
		ImGui::Dummy(ImVec2(0.0f, 2.0f));

		DrawPublishProgress();
		DrawStatus();
		DrawRepairs(*actions, *project);
		ImGui::End();
	}
} // namespace aether::editor
