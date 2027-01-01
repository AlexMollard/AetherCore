#include "debug/KenneyBrowserPanel.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <format>

#include <imgui.h>

#include "AetherCore.hpp"
#include "Color.hpp"
#include "debug/DebugPanel.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/InspectorWidgets.hpp"
#include "debug/ViewportWidgets.hpp"
#include "Icons.hpp"
#include "editor/EditorProjectContext.hpp"
#include "layers/AppLayer.hpp"

#ifdef _WIN32
#	ifndef WIN32_LEAN_AND_MEAN
#		define WIN32_LEAN_AND_MEAN
#	endif
#	ifndef NOMINMAX
#		define NOMINMAX
#	endif
#	include <windows.h>

#	include <shellapi.h>
#endif

namespace aether::editor
{
	namespace
	{
		ImVec4 ToImVec4(const glm::vec4& c) noexcept
		{
			return {c.r, c.g, c.b, c.a};
		}

		void OpenUrlInOS(const std::string& url)
		{
			if (url.empty())
			{
				return;
			}
#ifdef _WIN32
			ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
			std::system(("xdg-open \"" + url + "\" &").c_str());
#endif
		}

		bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle)
		{
			if (needle.empty())
			{
				return true;
			}
			const auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(), [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
			return it != haystack.end();
		}

		template<std::size_t N>
		void CopyToBuffer(char (&buffer)[N], std::string_view text)
		{
			const std::size_t len = std::min(text.size(), N - 1);
			std::memcpy(buffer, text.data(), len);
			buffer[len] = '\0';
		}

		struct PackLook
		{
			const char* icon;
			const char* contents;
		};

		// The manifest names a folder of models or, for everything else, nothing.
		PackLook DescribePack(const kenney::PackInfo& pack)
		{
			if (!pack.modelDir.empty())
			{
				return {ICON_FA_CUBES, "Models"};
			}
			return ContainsCaseInsensitive(pack.name, "texture") ? PackLook{ICON_FA_IMAGE, "Textures"} : PackLook{ICON_FA_KEYBOARD, "Sprites and fonts"};
		}

		// What the download tool's exit code means for the person waiting on it.
		const char* PlainReason(const std::string_view error)
		{
			const auto exited = [&](const std::string_view code) { return error.find("exit " + std::string(code) + ")") != std::string_view::npos; };
			if (exited("22"))
			{
				return "The download link is no longer valid.";
			}
			if (exited("6") || exited("7"))
			{
				return "kenney.nl could not be reached. Check the internet connection.";
			}
			return exited("28") ? "The download took too long." : "The pack could not be read. Copy the details to see why.";
		}

		void DrawMetricRowFormatted(const char* label, const std::string& value)
		{
			DrawMetricRow(label, value.c_str());
		}
	} // namespace

	void KenneyBrowserPanel::OnDetach(app::LayerContext& /*context*/)
	{
		// Every future is std::async and blocks in its destructor until the worker
		// finishes; resetting them here explicitly (rather than only relying on the panel's
		// own destructor running later) guarantees no curl/tar/bake subprocess is still
		// writing into .temp/kenney-cache or a project's assets folder once the layer that
		// owns this panel starts tearing down. A running bulk import is also told to stop
		// (the worker still finishes its current item before its future resolves, but
		// starts no more) rather than left to run unattended after the panel is gone.
		if (m_bulking)
		{
			m_bulking->cancel->store(true);
		}
		m_packLoad.reset();
		m_importing.reset();
		m_bulking.reset();
	}

	void KenneyBrowserPanel::OnUpdate(app::LayerContext& context)
	{
		PollPackLoad(context);
		PollImport(context);
		PollBulkImport(context);
	}

	void KenneyBrowserPanel::EnsureManifestLoaded()
	{
		if (m_manifestLoaded)
		{
			return;
		}
		m_manifestLoaded = true;
		m_manifestError.clear();
		m_packs = kenney::LoadManifest(AETHERCORE_KENNEY_MANIFEST, m_manifestError);
	}

	void KenneyBrowserPanel::SelectPack(const std::string& slug)
	{
		if (m_selectedSlug == slug)
		{
			return;
		}
		m_selectedSlug = slug;
		m_selectedZipMemberPath.clear();
		m_selectedFileName.clear();
		m_modelFilter[0] = '\0';
	}

	void KenneyBrowserPanel::SelectModel(const kenney::PackEntry& entry)
	{
		if (m_selectedZipMemberPath == entry.zipMemberPath)
		{
			return;
		}
		m_selectedZipMemberPath = entry.zipMemberPath;
		m_selectedFileName = entry.fileName;
		const std::string suggestedProp = kenney::SuggestPropName(entry.fileName);
		CopyToBuffer(m_propNameBuf, suggestedProp);
		CopyToBuffer(m_displayNameBuf, kenney::SuggestDisplayName(suggestedProp));
	}

	void KenneyBrowserPanel::StartPackLoadIfNeeded(const kenney::PackInfo& pack)
	{
		if (m_packModels.contains(pack.slug))
		{
			return;
		}
		if (m_packLoad)
		{
			// One fetch at a time - the same reasoning as MaterialGraphPanel's RequestCompile.
			// This pack's turn comes as soon as the in-flight one lands and this function
			// runs again next frame.
			return;
		}

		PendingPackLoad pending;
		pending.slug = pack.slug;
		const kenney::PackInfo packCopy = pack;
		pending.future = std::async(std::launch::async,
		        [packCopy]() -> PackModelsResult
		        {
			        PackModelsResult out;
			        const std::filesystem::path cacheDir(AETHERCORE_KENNEY_CACHE_DIR);
			        const kenney::CacheResult cache = kenney::EnsurePackCached(packCopy, cacheDir);
			        if (!cache.ok)
			        {
				        out.error = cache.error;
				        return out;
			        }
			        out.wasAlreadyCached = cache.wasAlreadyCached;
			        std::string listError;
			        out.models = kenney::ListPackModels(cache.zipPath, packCopy.modelDir, listError);
			        if (!listError.empty())
			        {
				        out.error = listError;
				        return out;
			        }
			        out.ok = true;
			        return out;
		        });
		m_packLoad = std::move(pending);
	}

	void KenneyBrowserPanel::StartImport(const kenney::PackInfo& pack, const std::filesystem::path& projectRoot)
	{
		if (m_importing)
		{
			return;
		}

		kenney::ImportRequest request;
		request.pack = pack;
		request.zipMemberPath = m_selectedZipMemberPath;
		request.projectRoot = projectRoot;
		request.cacheDir = std::filesystem::path(AETHERCORE_KENNEY_CACHE_DIR);
		request.category = m_categoryBuf;
		request.propName = m_propNameBuf;
		request.displayName = m_displayNameBuf;
		request.mass = m_mass;
		request.registerInCatalog = m_registerInCatalog;

		PendingImport pending;
		pending.future = std::async(std::launch::async, [request]() { return kenney::ImportModel(request); });
		m_importing = std::move(pending);
		m_hasImportResult = false;
	}

	void KenneyBrowserPanel::StartBulkImport(const kenney::PackInfo& pack, const std::filesystem::path& projectRoot, const std::string& filter)
	{
		if (m_bulking)
		{
			return;
		}

		kenney::BulkImportRequest request;
		request.pack = pack;
		request.projectRoot = projectRoot;
		request.cacheDir = std::filesystem::path(AETHERCORE_KENNEY_CACHE_DIR);
		request.category = m_bulkCategoryBuf;
		request.filter = filter;
		request.mass = m_bulkMass;
		request.registerInCatalog = m_bulkRegisterInCatalog;

		PendingBulkImport pending;
		request.progress = pending.progress.get();
		request.cancel = pending.cancel.get();
		pending.future = std::async(std::launch::async, [request]() { return kenney::ImportModels(request); });
		m_bulking = std::move(pending);
		m_hasBulkResult = false;
	}

	void KenneyBrowserPanel::PollPackLoad(app::LayerContext& context)
	{
		if (!m_packLoad)
		{
			return;
		}
		// Keeps the editor from throttling to its idle framerate while curl/tar are running
		// in the background, the same way MaterialGraphPanel::PollCompile does for slangc.
		if (auto* engine = context.TryGet<AetherCore>())
		{
			engine->RequestActivity();
		}
		if (m_packLoad->future.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
		{
			return;
		}

		PendingPackLoad finished = std::move(*m_packLoad);
		m_packLoad.reset();

		PackModelsResult result;
		try
		{
			result = finished.future.get();
		}
		catch (const std::exception& ex)
		{
			result.ok = false;
			result.error = std::string("Kenney pack fetch failed: ") + ex.what();
		}
		m_packModels[finished.slug] = std::move(result);
	}

	void KenneyBrowserPanel::PollImport(app::LayerContext& context)
	{
		if (!m_importing)
		{
			return;
		}
		if (auto* engine = context.TryGet<AetherCore>())
		{
			engine->RequestActivity();
		}
		if (m_importing->future.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
		{
			return;
		}

		PendingImport finished = std::move(*m_importing);
		m_importing.reset();

		try
		{
			m_importResult = finished.future.get();
		}
		catch (const std::exception& ex)
		{
			m_importResult = kenney::ImportResult{};
			m_importResult.ok = false;
			m_importResult.error = std::string("Kenney import failed: ") + ex.what();
		}
		m_hasImportResult = true;
	}

	void KenneyBrowserPanel::PollBulkImport(app::LayerContext& context)
	{
		if (!m_bulking)
		{
			return;
		}
		if (auto* engine = context.TryGet<AetherCore>())
		{
			engine->RequestActivity();
		}
		if (m_bulking->future.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
		{
			return;
		}

		PendingBulkImport finished = std::move(*m_bulking);
		m_bulking.reset();

		try
		{
			m_bulkResult = finished.future.get();
		}
		catch (const std::exception& ex)
		{
			m_bulkResult = kenney::BulkImportResult{};
			m_bulkResult.ok = false;
			m_bulkResult.error = std::string("Kenney bulk import failed: ") + ex.what();
		}
		m_hasBulkResult = true;
	}

	void KenneyBrowserPanel::DrawPackList()
	{
		const float font = ImGui::GetFontSize();
		const float segments = ImGui::CalcTextSize("AllModels2D").x + 66.0f;
		viewportui::SearchInput("##packFilter", "Search packs", m_packFilter, sizeof(m_packFilter), std::max(font * 6.0f, ImGui::GetContentRegionAvail().x - segments - 6.0f));
		ImGui::SameLine(0.0f, 6.0f);
		viewportui::Segments("##packKind", {"All", "Models", "2D"}, m_packKind);

		const bool allFree = std::ranges::all_of(m_packs, [](const kenney::PackInfo& pack) { return pack.license.starts_with("CC0"); });
		if (allFree)
		{
			ImGui::TextColored(chrome::kSuccess, ICON_FA_CIRCLE_CHECK);
			ImGui::SameLine();
			ImGui::TextDisabled("Every pack is CC0: free to use, no credit needed");
		}
		ImGui::Separator();

		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 2.0f));
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		bool any = false;
		for (const kenney::PackInfo& pack: m_packs)
		{
			const bool models = !pack.modelDir.empty();
			if ((m_packKind == 1 && !models) || (m_packKind == 2 && models) || !ContainsCaseInsensitive(pack.name, m_packFilter))
			{
				continue;
			}
			any = true;
			const PackLook look = DescribePack(pack);
			const bool selected = pack.slug == m_selectedSlug;
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			const ImVec2 size(ImGui::GetContentRegionAvail().x, font * 2.0f + 16.0f);
			if (ImGui::InvisibleButton(pack.slug.c_str(), size))
			{
				SelectPack(pack.slug);
			}
			const bool hovered = ImGui::IsItemHovered();
			const ImVec2 max(pos.x + size.x, pos.y + size.y);
			if (selected || hovered)
			{
				drawList->AddRectFilled(pos, max, chrome::U32(selected ? chrome::kSelectionBg : chrome::kHoverBg));
			}
			if (selected)
			{
				drawList->AddRectFilled(pos, ImVec2(pos.x + 3.0f, max.y), chrome::U32(chrome::kSelectionBar));
			}
			const ImVec2 tile(pos.x + 10.0f, pos.y + 6.0f);
			const float edge = size.y - 12.0f;
			drawList->AddRectFilled(tile, ImVec2(tile.x + edge, tile.y + edge), chrome::U32(chrome::kPanelHi), 3.0f);
			const ImVec2 glyph = ImGui::CalcTextSize(look.icon);
			drawList->AddText(ImVec2(tile.x + (edge - glyph.x) * 0.5f, tile.y + (edge - glyph.y) * 0.5f), chrome::U32(chrome::kAccentHi), look.icon);

			const auto loaded = m_packModels.find(pack.slug);
			const bool loading = m_packLoad && m_packLoad->slug == pack.slug;
			const bool failed = loaded != m_packModels.end() && !loaded->second.ok;
			const char* state = failed ? ICON_FA_TRIANGLE_EXCLAMATION : loading ? "Downloading" : selected ? "" : "Browse";
			const float stateWidth = ImGui::CalcTextSize(state).x;
			drawList->AddText(ImVec2(max.x - stateWidth - 10.0f, pos.y + (size.y - font) * 0.5f), chrome::U32(failed ? chrome::kWarning : hovered ? chrome::kText : chrome::kMuted), state);

			const float textX = tile.x + edge + 10.0f;
			drawList->PushClipRect(pos, ImVec2(max.x - stateWidth - 16.0f, max.y), true);
			drawList->AddText(ImVec2(textX, pos.y + 6.0f), chrome::U32(chrome::kText), pack.name.c_str());
			const std::string detail = std::string(look.contents) + ", version " + pack.version + (allFree ? "" : ", " + pack.license);
			chrome::TextSized(drawList, font * 0.88f, ImVec2(textX, pos.y + 8.0f + font * 1.05f), chrome::kMuted, detail.c_str());
			drawList->PopClipRect();
		}
		ImGui::PopStyleVar();
		if (!any)
		{
			ImGui::TextDisabled("No pack matches.");
		}
	}

	void KenneyBrowserPanel::DrawLoadFailure(const kenney::PackInfo& pack, const std::string& error)
	{
		const float font = ImGui::GetFontSize();
		ImGui::Dummy(ImVec2(0.0f, 4.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
		ImGui::PushStyleColor(ImGuiCol_ChildBg, chrome::kPanel);
		ImGui::BeginChild("##loadFailure", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY);
		ImGui::PopStyleColor();
		ImGui::PopStyleVar(2);
		ImGui::TextColored(chrome::kWarning, ICON_FA_TRIANGLE_EXCLAMATION);
		ImGui::SameLine(0.0f, font * 0.5f);
		ImGui::TextWrapped("%s could not be downloaded", pack.name.c_str());
		ImGui::PushStyleColor(ImGuiCol_Text, chrome::kMuted);
		ImGui::TextWrapped("%s", PlainReason(error));
		ImGui::PopStyleColor();
		ImGui::SetItemTooltip("%s", error.c_str());
		ImGui::Dummy(ImVec2(0.0f, 2.0f));

		ImGui::BeginDisabled(pack.pageUrl.empty());
		if (chrome::PrimaryButton(ICON_FA_GLOBE "  Open pack page"))
		{
			OpenUrlInOS(pack.pageUrl);
		}
		ImGui::EndDisabled();
		const char* again = ICON_FA_ROTATE "  Try again";
		const char* copy = ICON_FA_COPY "  Copy details";
		chrome::SameLineOrWrap(chrome::ButtonWidth(again));
		const bool retry = chrome::OutlineButton(again);
		chrome::SameLineOrWrap(chrome::ButtonWidth(copy));
		if (chrome::GhostButton(copy))
		{
			ImGui::SetClipboardText(error.c_str());
		}
		ImGui::EndChild();
		if (retry)
		{
			m_packModels.erase(pack.slug); // `error` lived in there
		}
	}

	void KenneyBrowserPanel::DrawModelList(app::LayerContext& context, const kenney::PackInfo& pack, const PackModelsResult& loaded)
	{
		ImGui::Dummy(ImVec2(0.0f, 2.0f));
		if (!iw::SectionHeader(ICON_FA_CUBES "  Models", ImGuiTreeNodeFlags_DefaultOpen))
		{
			return;
		}
		viewportui::SearchInput("##kenneyModelFilter", "Search models", m_modelFilter, sizeof(m_modelFilter), -1.0f);

		std::vector<const kenney::PackEntry*> filtered;
		filtered.reserve(loaded.models.size());
		for (const kenney::PackEntry& entry: loaded.models)
		{
			if (m_modelFilter[0] != '\0' && !ContainsCaseInsensitive(entry.fileName, m_modelFilter))
			{
				continue;
			}
			filtered.push_back(&entry);
		}

		ImGui::BeginChild("##kenneyModelList", ImVec2(0.0f, 150.0f), ImGuiChildFlags_Borders);
		for (const kenney::PackEntry* entry: filtered)
		{
			const bool selected = entry->zipMemberPath == m_selectedZipMemberPath;
			if (ImGui::Selectable(entry->fileName.c_str(), selected))
			{
				SelectModel(*entry);
			}
		}
		ImGui::EndChild();
		ImGui::TextDisabled("%zu of %zu models", filtered.size(), loaded.models.size());

		// Bulk import operates on exactly this filtered set - "import the whole pack" is
		// just an empty filter, never a separate code path, so the count shown here is
		// always the count that would actually land.
		const auto* project = context.TryGet<app::EditorProjectContext>();
		const bool hasProject = project != nullptr && project->IsLoaded();
		const bool bulking = m_bulking.has_value();
		ImGui::BeginDisabled(!hasProject || filtered.empty() || bulking);
		const std::string bulkLabel = std::format(ICON_FA_LAYER_GROUP "  Import {} model{}...", filtered.size(), filtered.size() == 1 ? "" : "s");
		if (chrome::OutlineButton(bulkLabel.c_str()))
		{
			CopyToBuffer(m_bulkCategoryBuf, kenney::SuggestCategory(pack.slug));
			m_showBulkConfirmPopup = true;
			ImGui::OpenPopup("Bulk Import?");
		}
		ImGui::EndDisabled();
		if (!hasProject)
		{
			ImGui::SameLine();
			ImGui::TextDisabled("Open a project to import.");
		}

		if (m_showBulkConfirmPopup)
		{
			DrawBulkImportConfirmPopup(pack, project != nullptr ? project->root : std::filesystem::path(), static_cast<int>(filtered.size()), m_modelFilter);
		}
	}

	void KenneyBrowserPanel::DrawBulkImportConfirmPopup(const kenney::PackInfo& pack, const std::filesystem::path& projectRoot, int matchCount, const std::string& filter)
	{
		ImGui::SetNextWindowSize(ImVec2(420.0f, 0.0f), ImGuiCond_Appearing);
		if (!ImGui::BeginPopupModal("Bulk Import?", &m_showBulkConfirmPopup, ImGuiWindowFlags_AlwaysAutoResize))
		{
			return;
		}

		ImGui::PushTextWrapPos(0.0f);
		if (filter.empty())
		{
			ImGui::TextColored(chrome::kWarning, ICON_FA_TRIANGLE_EXCLAMATION "  No filter set - this imports the ENTIRE pack (%d models).", matchCount);
		}
		else
		{
			ImGui::Text("Import %d model%s matching \"%s\"?", matchCount, matchCount == 1 ? "" : "s", filter.c_str());
		}
		ImGui::PopTextWrapPos();

		ImGui::InputText("Category", m_bulkCategoryBuf, sizeof(m_bulkCategoryBuf));
		ImGui::InputFloat("Mass (each)", &m_bulkMass);
		ImGui::Checkbox("Register each in spawn catalogue (PropSpawner.cs)", &m_bulkRegisterInCatalog);

		if (chrome::PrimaryButton(ICON_FA_DOWNLOAD "  Import"))
		{
			StartBulkImport(pack, projectRoot, filter);
			m_showBulkConfirmPopup = false;
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel"))
		{
			m_showBulkConfirmPopup = false;
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}

	void KenneyBrowserPanel::DrawImportForm(app::LayerContext& context, const kenney::PackInfo& pack)
	{
		const std::string title = ICON_FA_DOWNLOAD "  Import " + m_selectedFileName + "###kenneyImport";
		if (!iw::SectionHeader(title.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
		{
			return;
		}
		iw::PropInputText("Category", m_categoryBuf, sizeof(m_categoryBuf));
		iw::PropInputText("Prop name", m_propNameBuf, sizeof(m_propNameBuf));
		iw::PropInputText("Display name", m_displayNameBuf, sizeof(m_displayNameBuf));
		iw::PropFloat("Mass", &m_mass, 0.05f);
		iw::PropCheckbox("Spawn list", &m_registerInCatalog, "Also add it to PropSpawner.cs, so the game can spawn it by name");

		const auto* project = context.TryGet<app::EditorProjectContext>();
		const bool hasProject = project != nullptr && project->IsLoaded();
		const bool fieldsFilled = m_categoryBuf[0] != '\0' && m_propNameBuf[0] != '\0' && m_displayNameBuf[0] != '\0';
		const bool importing = m_importing.has_value();

		ImGui::BeginDisabled(!hasProject || !fieldsFilled || importing);
		if (chrome::PrimaryButton(importing ? "Importing..." : ICON_FA_DOWNLOAD "  Import"))
		{
			StartImport(pack, project->root);
		}
		ImGui::EndDisabled();
		if (!hasProject)
		{
			ImGui::SameLine();
			ImGui::TextDisabled("Open a project to import.");
		}
	}

	void KenneyBrowserPanel::DrawImportResult() const
	{
		if (!m_hasImportResult)
		{
			return;
		}

		ImGui::SeparatorText("Import Result");
		if (!m_importResult.ok)
		{
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextColored(chrome::kError, "%s", m_importResult.error.c_str());
			ImGui::PopTextWrapPos();
			return;
		}

		ImGui::TextColored(chrome::kSuccess, "Import succeeded");
		if (ImGui::BeginTable("KenneyImportResult", 2, ImGuiTableFlags_SizingStretchProp))
		{
			DrawMetricRow("Model", m_importResult.modelPath.generic_string().c_str());
			DrawMetricRow("Model status", m_importResult.modelAlreadyPresent ? "already present" : "written");
			if (!m_importResult.texturePath.empty())
			{
				DrawMetricRow("Texture", m_importResult.texturePath.generic_string().c_str());
				DrawMetricRow("Texture status", m_importResult.textureAlreadyPresent ? "already present" : "written");
			}
			DrawMetricRow("Baked now", m_importResult.bakedNow ? "yes" : "no");

			DrawMetricRowFormatted("Native size", std::format("{:.3f} x {:.3f} x {:.3f}", m_importResult.nativeSize.x, m_importResult.nativeSize.y, m_importResult.nativeSize.z));

			DrawMetricRow("Credits", m_importResult.creditsAlreadyPresent ? "already present" : (m_importResult.creditsAppended ? "appended" : "not written"));
			DrawMetricRow("Catalog", m_importResult.catalogSkipped ? "skipped (not registered)" : (m_importResult.catalogAlreadyPresent ? "already present" : (m_importResult.catalogAppended ? "appended" : "not written")));
			ImGui::EndTable();
		}


		for (const std::string& warning: m_importResult.warnings)
		{
			ImGui::TextColored(chrome::kWarning, ICON_FA_TRIANGLE_EXCLAMATION "  %s", warning.c_str());
		}
	}

	void KenneyBrowserPanel::DrawBulkImportResult() const
	{
		if (m_bulking)
		{
			const kenney::BulkProgress::State progress = m_bulking->progress->Read();
			ImGui::SeparatorText("Bulk Import In Progress");
			const float fraction = progress.total > 0 ? static_cast<float>(progress.done) / static_cast<float>(progress.total) : 0.0f;
			ImGui::ProgressBar(fraction, ImVec2(-1.0f, 0.0f), std::format("{} / {}", progress.done, progress.total).c_str());
			if (!progress.currentFile.empty())
			{
				ImGui::TextDisabled("%s", progress.currentFile.c_str());
			}
			if (chrome::OutlineButton(ICON_FA_STOP "  Stop"))
			{
				m_bulking->cancel->store(true);
			}
			return;
		}

		if (!m_hasBulkResult)
		{
			return;
		}

		ImGui::SeparatorText("Bulk Import Result");
		if (!m_bulkResult.ok)
		{
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextColored(chrome::kError, "%s", m_bulkResult.error.c_str());
			ImGui::PopTextWrapPos();
			return;
		}

		ImGui::TextColored(m_bulkResult.failed > 0 ? chrome::kWarning : chrome::kSuccess, "%s", m_bulkResult.cancelled ? "Bulk import stopped" : "Bulk import finished");
		if (ImGui::BeginTable("KenneyBulkImportResult", 2, ImGuiTableFlags_SizingStretchProp))
		{
			DrawMetricRowFormatted("Matched", std::format("{}", m_bulkResult.matched));
			DrawMetricRowFormatted("Imported", std::format("{}", m_bulkResult.imported));
			DrawMetricRowFormatted("Already present", std::format("{}", m_bulkResult.alreadyPresent));
			DrawMetricRowFormatted("Failed", std::format("{}", m_bulkResult.failed));
			ImGui::EndTable();
		}

		for (const std::string& failure: m_bulkResult.failures)
		{
			ImGui::TextColored(chrome::kError, ICON_FA_CIRCLE_XMARK "  %s", failure.c_str());
		}
		for (const std::string& warning: m_bulkResult.warnings)
		{
			ImGui::TextColored(chrome::kWarning, ICON_FA_TRIANGLE_EXCLAMATION "  %s", warning.c_str());
		}
	}

	void KenneyBrowserPanel::DrawPackDetail(app::LayerContext& context, const kenney::PackInfo& pack)
	{
		if (pack.modelDir.empty())
		{
			// Only models can be listed and imported, so there is nothing to download it for.
			ImGui::Dummy(ImVec2(0.0f, 4.0f));
			ImGui::PushStyleColor(ImGuiCol_Text, chrome::kMuted);
			ImGui::TextWrapped("This browser imports models. Get these files from the pack's page and drop them into the Files window.");
			ImGui::PopStyleColor();
			if (chrome::OutlineButton(ICON_FA_GLOBE "  Open pack page"))
			{
				OpenUrlInOS(pack.pageUrl);
			}
			return;
		}

		StartPackLoadIfNeeded(pack);

		const bool loadingThisPack = m_packLoad && m_packLoad->slug == pack.slug;
		const auto it = m_packModels.find(pack.slug);
		if (loadingThisPack)
		{
			ImGui::TextDisabled("Downloading %s...", pack.name.c_str());
			return;
		}
		if (it == m_packModels.end())
		{
			ImGui::TextDisabled("Waiting for the other pack to finish downloading...");
			return;
		}
		if (!it->second.ok)
		{
			DrawLoadFailure(pack, it->second.error);
			return;
		}

		DrawModelList(context, pack, it->second);

		if (!m_selectedZipMemberPath.empty())
		{
			DrawImportForm(context, pack);
		}
	}

	void KenneyBrowserPanel::OnImGui(app::LayerContext& context)
	{
		BeginWindow();

		EnsureManifestLoaded();

		if (!m_manifestError.empty())
		{
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextColored(chrome::kError, "%s", m_manifestError.c_str());
			ImGui::PopTextWrapPos();
		}

		if (m_packs.empty())
		{
			ImGui::TextDisabled("No Kenney packs in the manifest.");
			ImGui::End();
			return;
		}

		DrawPackList();

		const auto packIt = std::ranges::find_if(m_packs, [this](const kenney::PackInfo& pack) { return pack.slug == m_selectedSlug; });
		if (packIt != m_packs.end())
		{
			DrawPackDetail(context, *packIt);
		}
		else
		{
			chrome::EmptyState(ICON_FA_CUBES, "No pack selected", "Pick one above to see what is in it.");
		}

		DrawImportResult();
		DrawBulkImportResult();

		ImGui::End();
	}
} // namespace aether::editor
