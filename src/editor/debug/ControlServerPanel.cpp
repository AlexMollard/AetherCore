#include "debug/ControlServerPanel.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/InspectorWidgets.hpp"

#include <algorithm>
#include <ctime>
#include <string>

#include <imgui.h>

#include "editor/ControlServer.hpp"
#include "Icons.hpp"
#include "layers/AppLayer.hpp"
#include "utils/TomlConfig.hpp"

namespace aether::editor
{
	namespace
	{
		std::string ClockText(const std::time_t time)
		{
			std::tm local{};
#ifdef _WIN32
			localtime_s(&local, &time);
#else
			localtime_r(&time, &local);
#endif
			char text[16]{};
			std::strftime(text, sizeof(text), "%H:%M:%S", &local);
			return text;
		}

		void DrawRequest(const ControlServer::RequestLogEntry& entry, const int repeats)
		{
			const float font = ImGui::GetFontSize();
			const float small = font * 0.9f;
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			const float width = ImGui::GetContentRegionAvail().x;
			const float height = font + 7.0f;
			const float y = pos.y + 3.5f;
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			ImGui::Dummy(ImVec2(width, height));
			if (!ImGui::IsItemVisible())
			{
				return;
			}
			if (!entry.ok)
			{
				drawList->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height), chrome::U32(chrome::WithAlpha(chrome::kError, 0.14f)));
			}
			else if (ImGui::IsItemHovered())
			{
				drawList->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height), chrome::U32(chrome::kHoverBg));
			}

			float right = pos.x + width - 4.0f;
			if (!entry.ok)
			{
				right -= ImGui::CalcTextSize(ICON_FA_CIRCLE_EXCLAMATION).x;
				drawList->AddText(ImVec2(right, y), chrome::U32(chrome::kError), ICON_FA_CIRCLE_EXCLAMATION);
				right -= 8.0f;
			}
			if (repeats > 1)
			{
				const std::string count = "\xC3\x97" + std::to_string(repeats);
				right -= chrome::MeasureSized(small, count.c_str()).x;
				chrome::TextSized(drawList, small, ImVec2(right, y + font * 0.05f), chrome::kMuted, count.c_str());
				right -= 8.0f;
			}

			const std::string time = ClockText(entry.time);
			chrome::TextSized(drawList, small, ImVec2(pos.x + 6.0f, y + font * 0.05f), chrome::kFaint, time.c_str());
			const float nameX = pos.x + 6.0f + chrome::MeasureSized(small, "00:00:00").x + font * 0.7f;
			drawList->PushClipRect(ImVec2(nameX, pos.y), ImVec2(std::max(nameX, right), pos.y + height), true);
			drawList->AddText(ImVec2(nameX, y), chrome::U32(chrome::kText), entry.method.c_str());
			const float detailX = nameX + ImGui::CalcTextSize(entry.method.c_str()).x + font * 0.6f;
			chrome::TextSized(drawList, small, ImVec2(detailX, y + font * 0.05f), chrome::kMuted, entry.detail.c_str());
			drawList->PopClipRect();
			if (detailX + chrome::MeasureSized(small, entry.detail.c_str()).x > right)
			{
				ImGui::SetItemTooltip("%s", entry.detail.c_str());
			}
		}
	} // namespace

	void ControlServerPanel::OnUpdate(app::LayerContext& context)
	{
		if (m_didAutoStart)
		{
			return;
		}
		m_didAutoStart = true;
		if (!m_autoStart)
		{
			return;
		}
		if (auto* server = context.TryGet<editor::ControlServer>(); server != nullptr && !server->IsRunning())
		{
			server->Start(m_port);
		}
	}

	void ControlServerPanel::DrawRequests(ControlServer& server)
	{
		const bool open = iw::SectionHeader(ICON_FA_LIST_UL "  Requests", ImGuiTreeNodeFlags_DefaultOpen);
		const ImVec2 min = ImGui::GetItemRectMin();
		const ImVec2 max = ImGui::GetItemRectMax();
		const ImVec2 after = ImGui::GetCursorScreenPos();
		const float height = ImGui::GetFontSize() + 6.0f;
		const float y = min.y + (max.y - min.y - height) * 0.5f;
		ImGui::SetCursorScreenPos(ImVec2(max.x - height - 2.0f, y));
		if (chrome::GhostIconButton(ICON_FA_TRASH, "##clearRequests", ImVec2(height, height)))
		{
			server.ClearRequests();
		}
		ImGui::SetItemTooltip("Clear this list");
		const char* failed = ICON_FA_CIRCLE_EXCLAMATION "  Failed only";
		const float width = ImGui::CalcTextSize(failed).x + 18.0f;
		ImGui::SetCursorScreenPos(ImVec2(max.x - height - width - 8.0f, y));
		const ImVec2 size(width, height);
		if (m_failedOnly ? chrome::PrimaryButton(failed, size) : chrome::GhostButton(failed, size))
		{
			m_failedOnly = !m_failedOnly;
		}
		ImGui::SetCursorScreenPos(after);
		if (!open)
		{
			return;
		}

		auto log = server.RecentRequests();
		if (m_failedOnly)
		{
			std::erase_if(log, [](const auto& entry) { return entry.ok; });
		}
		if (log.empty())
		{
			ImGui::Dummy(ImVec2(0.0f, 2.0f));
			ImGui::TextDisabled("%s", m_failedOnly ? "Nothing has failed." : "Nothing yet.");
			return;
		}
		ImGui::BeginChild("##requests");
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
		// Newest first, and a run of the same request is one row with a count.
		for (std::size_t end = log.size(); end > 0;)
		{
			const auto& last = log[end - 1];
			std::size_t begin = end - 1;
			while (begin > 0 && log[begin - 1].method == last.method && log[begin - 1].detail == last.detail && log[begin - 1].ok == last.ok)
			{
				--begin;
			}
			DrawRequest(last, static_cast<int>(end - begin));
			end = begin;
		}
		ImGui::PopStyleVar();
		ImGui::EndChild();
	}

	void ControlServerPanel::OnImGui(app::LayerContext& context)
	{
		BeginWindow();
		auto* server = context.TryGet<editor::ControlServer>();
		if (server == nullptr)
		{
			chrome::EmptyState(ICON_FA_PLUG, "Not available here", "The control server is part of the full editor.");
			ImGui::End();
			return;
		}

		const bool running = server->IsRunning();
		const float font = ImGui::GetFontSize();
		ImGui::AlignTextToFramePadding();
		const ImVec2 dot = ImGui::GetCursorScreenPos();
		ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(dot.x + font * 0.5f, dot.y + ImGui::GetFrameHeight() * 0.5f), font * 0.28f, chrome::U32(running ? chrome::kSuccess : chrome::kFaint));
		ImGui::Indent(font * 1.3f);
		if (running)
		{
			ImGui::Text("Listening on port %d", server->Port());
		}
		else
		{
			ImGui::TextUnformatted("Stopped");
		}
		ImGui::Unindent(font * 1.3f);
		const char* action = running ? ICON_FA_STOP "  Stop" : ICON_FA_PLAY "  Start";
		const float actionWidth = chrome::ButtonWidth(action) + 12.0f;
		ImGui::SameLine(ImGui::GetContentRegionMax().x - actionWidth);
		if (running ? chrome::OutlineButton(action, ImVec2(actionWidth, 0.0f)) : chrome::PrimaryButton(action, ImVec2(actionWidth, 0.0f)))
		{
			if (running)
			{
				server->Stop();
			}
			else
			{
				server->Start(m_port);
			}
		}

		ImGui::Dummy(ImVec2(0.0f, 2.0f));
		if (running)
		{
			const int clients = server->ConnectedClients();
			iw::PropText("Connected", clients == 1 ? "%d client" : "%d clients", clients);
			iw::PropText("Requests", "%llu handled", static_cast<unsigned long long>(server->RequestCount()));
		}
		else
		{
			iw::LabelColumn("Port");
			ImGui::SetNextItemWidth(font * 9.0f);
			if (ImGui::InputInt("##port", &m_port))
			{
				m_port = std::clamp(m_port, 1, 65535);
			}
		}
		iw::PropCheckbox("Start with editor", &m_autoStart);

		if (iw::SectionHeader(ICON_FA_PLUG "  Connect", ImGuiTreeNodeFlags_DefaultOpen))
		{
			std::string command = "aether-ctl --port " + std::to_string(running ? server->Port() : m_port) + " info";
			const float square = ImGui::GetFrameHeight();
			ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - square - 4.0f);
			ImGui::InputText("##command", command.data(), command.size() + 1, ImGuiInputTextFlags_ReadOnly);
			ImGui::SameLine(0.0f, 4.0f);
			if (chrome::GhostIconButton(ICON_FA_COPY, "##copyCommand", ImVec2(square, square)))
			{
				ImGui::SetClipboardText(command.c_str());
			}
			ImGui::SetItemTooltip("Copy this command");
			ImGui::TextDisabled("Or use the AetherCore MCP, see tools/mcp");
		}
		DrawRequests(*server);
		ImGui::End();
	}

	void ControlServerPanel::LoadSettings(TomlConfig& config, app::LayerContext& /*context*/)
	{
		m_port = static_cast<int>(config.GetFloat("controlserver.port", static_cast<float>(m_port)));
		m_port = std::clamp(m_port, 1, 65535);
		m_autoStart = config.GetBool("controlserver.autostart", m_autoStart);
	}

	void ControlServerPanel::SaveSettings(TomlConfig& config, app::LayerContext& /*context*/) const
	{
		config.Set("controlserver.port", static_cast<float>(m_port));
		config.Set("controlserver.autostart", m_autoStart);
	}
} // namespace aether::editor
