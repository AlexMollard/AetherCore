#include "debug/TextureInspectorPanel.hpp"
#include "debug/ComponentDrawers.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/InspectorWidgets.hpp"
#include "debug/ViewportWidgets.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <charconv>
#include <cmath>
#include <format>
#include <ranges>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <imgui.h>

#include "Color.hpp"
#include "debug/DebugPanel.hpp"
#include "Icons.hpp"
#include "assets/AssetSubsystem.hpp"
#include "gpu/ResourceRegistry.hpp"
#include "imgui/ImguiSubsystem.hpp"
#include "material/MaterialAsset.hpp"
#include "material/MaterialRegistry.hpp"
#include "material/TextureRegistry.hpp"
#include "layers/AppLayer.hpp"
#include "rendering/RenderingSubsystem.hpp"
#include "scene/Components.hpp"
#include "scene/World.hpp"
#include "utils/FuzzyMatch.hpp"
#include "utils/Profiler.hpp"
#include "utils/TomlConfig.hpp"

namespace aether::editor
{
	namespace
	{
		template<typename Enum>
		bool HasFlag(Enum value, Enum flag) noexcept
		{
			using Underlying = std::underlying_type_t<Enum>;
			return (static_cast<Underlying>(value) & static_cast<Underlying>(flag)) != 0;
		}

		void DrawCheckerboard(ImDrawList* drawList, ImVec2 origin, ImVec2 size)
		{
			constexpr float cell = 12.0f;
			for (float y = 0.0f; y < size.y; y += cell)
			{
				for (float x = 0.0f; x < size.x; x += cell)
				{
					const bool dark = (static_cast<int>(x / cell) + static_cast<int>(y / cell)) % 2 == 0;
					drawList->AddRectFilled(ImVec2(origin.x + x, origin.y + y), ImVec2(origin.x + std::min(x + cell, size.x), origin.y + std::min(y + cell, size.y)), dark ? IM_COL32(72, 76, 84, 255) : IM_COL32(112, 116, 124, 255));
				}
			}
		}

		template<typename... Args>
		void DrawMetricRowFormat(const char* label, std::format_string<Args...> fmt, Args&&... args)
		{
			std::array<char, 128> buffer{};
			const auto result = std::format_to_n(buffer.begin(), buffer.size() - 1, fmt, std::forward<Args>(args)...);
			*result.out = '\0';
			DrawMetricRow(label, buffer.data());
		}

		// The n in "RenderGraph.Transient.Aliased[n]"; the same target is "Pooled[n]" while it has memory of its own.
		std::optional<std::uint32_t> TransientIndex(const std::string_view name)
		{
			const std::size_t open = name.find('[');
			std::uint32_t index = 0;
			if (!name.starts_with("RenderGraph.Transient.") || open == std::string_view::npos || std::from_chars(name.data() + open + 1, name.data() + name.size(), index).ec != std::errc{})
			{
				return std::nullopt;
			}
			return index;
		}
	} // namespace

	TextureInspectorPanel::~TextureInspectorPanel()
	{
	}

	std::string& TextureInspectorPanel::ShowRequest()
	{
		static std::string request;
		return request;
	}

	void TextureInspectorPanel::OnDetach(app::LayerContext& context)
	{
		ReleaseTextures(context);
		m_shownTransient.reset();
		KeepShownTarget(context);
	}

	void TextureInspectorPanel::KeepShownTarget(app::LayerContext& context)
	{
		if (m_shownTransient == m_keptTransient)
		{
			return;
		}
		if (auto* rendering = context.TryGet<RenderingSubsystem>())
		{
			rendering->GetRenderGraph().KeepTransientContents(m_shownTransient);
			m_keptTransient = m_shownTransient;
		}
	}

	void TextureInspectorPanel::OnUpdate(app::LayerContext& context)
	{
		AE_PROFILE_ZONE();

		// Render targets share memory, so the one on show needs its own or it holds what a later
		// pass wrote there. Drawing the window asks for it again each frame.
		KeepShownTarget(context);
		m_shownTransient.reset();

		if (auto* rendering = context.TryGet<RenderingSubsystem>())
		{
			rendering->SetTexturePreviewRequest(0xFFFFFFFFu, gpu::Extent2D{}, 0, 1.0f, 0, 0, false);
		}
	}

	void TextureInspectorPanel::OnImGui(app::LayerContext& context)
	{
		AE_PROFILE_ZONE();

		if (!BeginWindow())
		{
			ImGui::End();
			return;
		}

		const std::vector<gpu::DebugTextureInfo> textures = gpu::ResourceRegistry::ListDebugTextures();
		if (auto* imgui = context.TryGet<aether::ImguiSubsystem>())
		{
			for (auto it = m_textureInspectorTextureIds.begin(); it != m_textureInspectorTextureIds.end();)
			{
				const bool stillLive = std::ranges::any_of(textures, [bits = it->first](const gpu::DebugTextureInfo& texture) { return texture.handle.bits == bits; });
				if (!stillLive)
				{
					imgui->UnregisterTexture(static_cast<ImTextureID>(it->second));
					it = m_textureInspectorTextureIds.erase(it);
				}
				else
				{
					++it;
				}
			}
		}
		if (textures.empty())
		{
			ImGui::TextDisabled("No registered textures");
			ImGui::End();
			return;
		}


		RefreshSources(context, textures);
		if (std::string& wanted = ShowRequest(); !wanted.empty())
		{
			const auto asked = std::ranges::find_if(textures, [&](const gpu::DebugTextureInfo& texture) { return ShortRenderPassName(texture.debugName) == wanted || TransientIndex(texture.debugName) == TransientIndex(wanted).value_or(UINT32_MAX); });
			if (asked != textures.end())
			{
				m_list = 1;
				m_texSearch[0] = '\0';
				m_selectedTextureBits = asked->handle.bits;
				m_selectedTransient = TransientIndex(asked->debugName);
				m_scrollToSelected = true;
			}
			wanted.clear();
		}
		const float font = ImGui::GetFontSize();
		const float segments = ImGui::CalcTextSize("FilesRender targets").x + 44.0f;
		viewportui::SearchInput("##texsearch", "Search textures", m_texSearch, sizeof(m_texSearch), std::max(font * 6.0f, ImGui::GetContentRegionAvail().x - segments - 6.0f));
		ImGui::SameLine(0.0f, 6.0f);
		viewportui::Segments("##texKind", {"Files", "Render targets"}, m_list);

		std::vector<const gpu::DebugTextureInfo*> filtered;
		filtered.reserve(textures.size());
		for (const gpu::DebugTextureInfo& candidate: textures)
		{
			const auto source = m_sources.find(candidate.handle.bits);
			const bool file = source != m_sources.end() && !source->second.file.empty();
			// This window's own scratch picture comes and goes with the channel picked.
			if (file == (m_list == 1) || ShortRenderPassName(candidate.debugName) == "Debug.TexturePreview")
			{
				continue;
			}
			const std::string& words = file ? source->second.file : candidate.debugName;
			if (m_texSearch[0] != '\0' && !FuzzyMatch(m_texSearch, words).has_value() && !(file && FuzzyMatch(m_texSearch, source->second.usedBy).has_value()))
			{
				continue;
			}
			filtered.push_back(&candidate);
		}
		// Targets go by number, so one keeps its place when it gets memory of its own and a new name.
		const auto order = [this](const gpu::DebugTextureInfo* texture) { return m_list == 1 ? std::pair(TransientIndex(texture->debugName).value_or(UINT32_MAX), texture->debugName) : std::pair(0u, m_sources[texture->handle.bits].name); };
		std::ranges::stable_sort(filtered, {}, order);
		if (filtered.empty())
		{
			ImGui::Dummy(ImVec2(0.0f, 2.0f));
			ImGui::TextDisabled("%s", m_texSearch[0] != '\0' ? "No texture matches." : "No textures are loaded.");
			ImGui::End();
			return;
		}
		auto current = std::ranges::find_if(filtered, [this](const gpu::DebugTextureInfo* texture) { return texture->handle.bits == m_selectedTextureBits; });
		if (current == filtered.end() && m_selectedTransient.has_value())
		{
			// A render target that was made again, at a new size for one, is still the one picked.
			current = std::ranges::find_if(filtered, [this](const gpu::DebugTextureInfo* texture) { return TransientIndex(texture->debugName) == m_selectedTransient; });
		}
		if (current == filtered.end())
		{
			current = filtered.begin();
		}
		const gpu::DebugTextureInfo& texture = **current;
		m_selectedTextureBits = texture.handle.bits;
		m_selectedTransient = TransientIndex(texture.debugName);
		m_shownTransient = m_selectedTransient;
		// In a wide, short tray the list and the picture sit side by side.
		const ImVec2 body = ImGui::GetContentRegionAvail();
		const bool sideBySide = body.x > body.y * 1.6f;
		DrawList(context, filtered, sideBySide);
		if (sideBySide)
		{
			ImGui::SameLine(0.0f, 8.0f);
			ImGui::BeginChild("##picture");
		}

		RetainForFrame(context, texture);

		// 0 is the picture as it is, then red, green, blue and alpha: the shader's own order.
		m_texturePreviewChannel = std::clamp(m_texturePreviewChannel, 0, 4);
		ImGui::Dummy(ImVec2(0.0f, 1.0f));
		viewportui::Segments("##channel", {"RGB", "R", "G", "B", "A"}, m_texturePreviewChannel);
		const float fitWidth = ImGui::CalcTextSize("Fit1:1").x + 44.0f;
		ImGui::SameLine(std::max(ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + 6.0f, ImGui::GetContentRegionMax().x - fitWidth));
		int scale = m_texturePreviewFit ? 0 : m_texturePreviewZoom == 1.0f ? 1 : -1;
		if (viewportui::Segments("##scale", {"Fit", "1:1"}, scale))
		{
			m_texturePreviewFit = scale == 0;
			m_texturePreviewZoom = scale == 1 ? 1.0f : m_texturePreviewZoom;
		}

		auto* rendering = context.TryGet<RenderingSubsystem>();
		const bool canShaderPreview = rendering != nullptr && texture.hasBindlessSampled && HasFlag(texture.usage, gpu::ImageUsage::Sampled) && HasFlag(texture.aspect, gpu::ImageAspect::Color);
		// Light values run past white, so those pictures get the controls that bring them back.
		const bool bright = texture.format == gpu::Format::R16G16B16A16Sfloat || texture.format == gpu::Format::R32G32B32A32Sfloat;
		if (bright && canShaderPreview)
		{
			iw::PropFloat("Exposure", &m_previewExposure, 0.02f, 0.01f, 16.0f, "%.2f");
			iw::PropCheckbox("Tone map", &m_previewTonemap);
		}
		const bool shaderPreview = canShaderPreview && (m_texturePreviewChannel != 0 || (bright && (m_previewTonemap || m_previewExposure != 1.0f)));
		if (rendering != nullptr)
		{
			const std::uint32_t flags = m_previewTonemap ? 1u : 0u;
			rendering->SetTexturePreviewRequest(shaderPreview ? texture.bindlessSampledSlot : 0xFFFFFFFFu, texture.extent, static_cast<std::uint32_t>(m_texturePreviewChannel), bright ? m_previewExposure : 1.0f, bright ? flags : 0u, 0u, shaderPreview);
		}
		const auto found = m_sources.find(texture.handle.bits);
		const Source* source = found != m_sources.end() ? &found->second : nullptr;
		const std::string footerName = source != nullptr ? source->file : ShortRenderPassName(texture.debugName);
		std::string footerUse = source != nullptr && !source->usedBy.empty() ? source->usedBy : std::format("{} x {}", texture.extent.width, texture.extent.height);

		const bool canPreview = texture.view != nullptr && HasFlag(texture.usage, gpu::ImageUsage::Sampled) && HasFlag(texture.aspect, gpu::ImageAspect::Color);
		if (canPreview)
		{
			std::uint64_t cachedTextureId = 0;
			ImVec2 uvMax(1.0f, 1.0f);
			if (shaderPreview)
			{
				// The preview image is allocated on demand and released when nothing has
				// asked for it in a while, so a cached backend handle only stays valid
				// while the generation does.
				const std::uint32_t previewGeneration = rendering->GetTexturePreviewGeneration();
				if (previewGeneration != m_previewGeneration)
				{
					if (m_previewTextureId != 0)
					{
						if (auto* imgui = context.TryGet<aether::ImguiSubsystem>())
						{
							imgui->UnregisterTexture(static_cast<ImTextureID>(m_previewTextureId));
						}
						m_previewTextureId = 0;
					}
					m_previewGeneration = previewGeneration;
				}
				if (m_previewTextureId == 0 && rendering->GetTexturePreviewView() != nullptr)
				{
					if (auto* imgui = context.TryGet<aether::ImguiSubsystem>())
					{
						const ImTextureID textureId = imgui->RegisterTexture(rendering->GetTexturePreviewView(), gpu::ImageLayout::ShaderReadOnly);
						if (textureId != ImTextureID_Invalid)
						{
							m_previewTextureId = static_cast<std::uint64_t>(textureId);
						}
					}
				}
				cachedTextureId = m_previewTextureId;
				const float edge = static_cast<float>(RenderingSubsystem::kTexturePreviewSize);
				uvMax = ImVec2(std::min(static_cast<float>(texture.extent.width), edge) / edge, std::min(static_cast<float>(texture.extent.height), edge) / edge);
			}
			else
			{
				cachedTextureId = PictureId(context, texture);
			}

			if (cachedTextureId != 0 && static_cast<ImTextureID>(cachedTextureId) != ImTextureID_Invalid)
			{
				// The channel pass copies pixel for pixel, so of a larger picture it holds the corner.
				const float limit = shaderPreview ? static_cast<float>(RenderingSubsystem::kTexturePreviewSize) : 65536.0f;
				const float texW = std::min(static_cast<float>(texture.extent.width), limit);
				const float texH = std::min(static_cast<float>(texture.extent.height), limit);
				const float childHeight = std::max(120.0f, ImGui::GetContentRegionAvail().y - font - 12.0f);
				// A scrollbar on a fitted picture would shrink the room it is fitted to.
				ImGui::BeginChild("##texpreviewregion", ImVec2(0.0f, childHeight), ImGuiChildFlags_Borders, m_texturePreviewFit ? ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse : ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

				const ImVec2 viewRegion = ImGui::GetContentRegionAvail();
				if (m_texturePreviewFit && texW > 0.0f && texH > 0.0f)
				{
					m_texturePreviewZoom = std::clamp(std::min(viewRegion.x / texW, viewRegion.y / texH), 0.02f, 32.0f);
				}

				ImVec2 contentOrigin = ImGui::GetCursorScreenPos();
				// Smaller than the window, it sits in the middle of it.
				contentOrigin.x += std::max(0.0f, std::floor((viewRegion.x - texW * m_texturePreviewZoom) * 0.5f));
				contentOrigin.y += std::max(0.0f, std::floor((viewRegion.y - texH * m_texturePreviewZoom) * 0.5f));

				const float wheel = ImGui::GetIO().MouseWheel;
				if (ImGui::IsWindowHovered() && wheel != 0.0f && m_texturePreviewZoom > 0.0f)
				{
					const float oldZoom = m_texturePreviewZoom;
					m_texturePreviewZoom = std::clamp(m_texturePreviewZoom * std::pow(1.15f, wheel), 0.02f, 32.0f);
					m_texturePreviewFit = false;
					const ImVec2 mouse = ImGui::GetMousePos();
					const float texelX = (mouse.x - contentOrigin.x) / oldZoom;
					const float texelY = (mouse.y - contentOrigin.y) / oldZoom;
					ImGui::SetScrollX(ImGui::GetScrollX() + contentOrigin.x + texelX * m_texturePreviewZoom - mouse.x);
					ImGui::SetScrollY(ImGui::GetScrollY() + contentOrigin.y + texelY * m_texturePreviewZoom - mouse.y);
				}

				const ImVec2 imgSize(texW * m_texturePreviewZoom, texH * m_texturePreviewZoom);
				ImDrawList* drawList = ImGui::GetWindowDrawList();
				// Only behind the picture, where it can show through.
				const ImVec2 windowMin = ImGui::GetWindowPos();
				const ImVec2 windowMax(windowMin.x + ImGui::GetWindowWidth(), windowMin.y + ImGui::GetWindowHeight());
				const ImVec2 backMin(std::max(contentOrigin.x, windowMin.x), std::max(contentOrigin.y, windowMin.y));
				const ImVec2 backMax(std::min(contentOrigin.x + imgSize.x, windowMax.x), std::min(contentOrigin.y + imgSize.y, windowMax.y));
				DrawCheckerboard(drawList, backMin, ImVec2(backMax.x - backMin.x, backMax.y - backMin.y));
				// Without a slot the shader can read, a channel can still be shown in its own colour.
				const ImU32 tint = shaderPreview ? IM_COL32_WHITE
				                                 : (m_texturePreviewChannel == 1          ? IM_COL32(255, 0, 0, 255)
				                                           : m_texturePreviewChannel == 2 ? IM_COL32(0, 255, 0, 255)
				                                           : m_texturePreviewChannel == 3 ? IM_COL32(0, 0, 255, 255)
				                                                                          : IM_COL32_WHITE);
				drawList->AddImage(ImTextureRef(static_cast<ImTextureID>(cachedTextureId)), contentOrigin, ImVec2(contentOrigin.x + imgSize.x, contentOrigin.y + imgSize.y), ImVec2(0.0f, 0.0f), uvMax, tint);
				ImGui::Dummy(imgSize); // reserve layout space so the child scrolls

				if (ImGui::IsWindowHovered() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
				{
					const ImVec2 drag = ImGui::GetIO().MouseDelta;
					ImGui::SetScrollX(ImGui::GetScrollX() - drag.x);
					ImGui::SetScrollY(ImGui::GetScrollY() - drag.y);
				}

				bool hovering = false;
				int hoverPx = 0;
				int hoverPy = 0;
				ImVec2 hoverUv(0.0f, 0.0f);
				if (ImGui::IsWindowHovered() && imgSize.x > 0.0f && imgSize.y > 0.0f)
				{
					const ImVec2 mouse = ImGui::GetMousePos();
					hoverUv.x = std::clamp((mouse.x - contentOrigin.x) / imgSize.x, 0.0f, 1.0f);
					hoverUv.y = std::clamp((mouse.y - contentOrigin.y) / imgSize.y, 0.0f, 1.0f);
					hoverPx = static_cast<int>(hoverUv.x * texW);
					hoverPy = static_cast<int>(hoverUv.y * texH);
					hovering = true;
				}

				ImGui::EndChild();

				if (hovering)
				{
					footerUse = std::format("pixel {}, {}   uv {:.3f}, {:.3f}   {:.0f}%", hoverPx, hoverPy, hoverUv.x, hoverUv.y, m_texturePreviewZoom * 100.0f);
				}
			}
		}
		else
		{
			const ImVec2 room = ImGui::GetContentRegionAvail();
			ImGui::BeginChild("##noPreview", ImVec2(0.0f, std::max(120.0f, room.y - font - 12.0f)));
			chrome::EmptyState(ICON_FA_IMAGE, "No picture to show", HasFlag(texture.aspect, gpu::ImageAspect::Depth) ? "This one holds depth, which cannot be shown here." : "The GPU keeps this one in a form that cannot be shown here.");
			ImGui::EndChild();
		}

		ImGui::AlignTextToFramePadding();
		ImGui::TextDisabled("%s", footerName.c_str());
		DrawDetailTooltip(texture);
		const float useWidth = ImGui::CalcTextSize(footerUse.c_str()).x;
		ImGui::SameLine();
		if (ImGui::GetContentRegionAvail().x >= useWidth)
		{
			ImGui::SetCursorPosX(ImGui::GetContentRegionMax().x - useWidth);
			ImGui::TextDisabled("%s", footerUse.c_str());
		}
		else
		{
			ImGui::NewLine();
		}

		if (sideBySide)
		{
			ImGui::EndChild();
		}
		ImGui::End();
	}

	void TextureInspectorPanel::RefreshSources(app::LayerContext& context, const std::vector<gpu::DebugTextureInfo>& textures)
	{
		// Walks every material in the scene, which nothing here needs more than once a second.
		if (ImGui::GetTime() < m_refreshAt && textures.size() == m_refreshedCount)
		{
			return;
		}
		m_refreshAt = ImGui::GetTime() + 1.0;
		m_refreshedCount = textures.size();
		m_sources.clear();
		m_writers.clear();
		if (auto* rendering = context.TryGet<RenderingSubsystem>())
		{
			for (const RenderGraph::PassInfo& pass: rendering->GetRenderGraph().GetPasses())
			{
				for (const auto& resource: pass.resources)
				{
					if (resource.writes && resource.transientImage.has_value())
					{
						m_writers.try_emplace(*resource.transientImage, ShortRenderPassName(pass.name));
					}
				}
			}
		}
		auto* assets = context.TryGet<AssetSubsystem>();
		if (assets == nullptr)
		{
			return;
		}
		TextureRegistry& registry = assets->GetTextureRegistry();

		struct Use
		{
			const char* kind = "";
			std::string first;
			int count = 0;
		};
		std::unordered_map<std::uint32_t, Use> uses;
		const World& world = context.Get<World>();
		const auto& materials = assets->GetMaterialRegistry();
		for (const entt::entity handle: world.View<const MaterialComponent>())
		{
			const Entity entity = World::FromEntt(handle);
			MaterialAsset material;
			if (!materials.TryDescribe(world.Get<MaterialComponent>(entity).handle, material))
			{
				continue;
			}
			const auto add = [&](const TextureHandle texture, const char* kind)
			{
				if (!texture.IsValid())
				{
					return;
				}
				Use& use = uses[registry.ResolveSlot(texture)];
				if (use.count++ == 0)
				{
					use.kind = kind;
					use.first = EntityDisplayName(world, entity);
				}
			};
			add(material.albedoTex, "Color");
			add(material.normalTex, "Normal");
			add(material.metallicRoughnessTex, "Roughness");
			add(material.occlusionTex, "Occlusion");
			add(material.emissiveTex, "Glow");
		}

		for (const gpu::DebugTextureInfo& texture: textures)
		{
			if (!texture.hasBindlessSampled)
			{
				continue;
			}
			const TextureHandle handle = registry.FindAndAcquireSlot(texture.bindlessSampledSlot);
			if (!handle.IsValid())
			{
				continue;
			}
			std::string path;
			const bool named = registry.TryGetPath(handle, path) && !path.empty();
			registry.Release(handle);
			if (!named)
			{
				continue;
			}
			Source& source = m_sources[texture.handle.bits];
			source.file = path.substr(path.find_last_of("/\\") + 1);
			source.name = source.file.substr(0, source.file.rfind('.'));
			if (const auto use = uses.find(texture.bindlessSampledSlot); use != uses.end())
			{
				source.kind = use->second.kind;
				source.usedBy = use->second.count == 1 ? "Used by " + use->second.first : std::format("Used by {} and {} more", use->second.first, use->second.count - 1);
			}
		}
	}

	void TextureInspectorPanel::RetainForFrame(app::LayerContext& context, const gpu::DebugTextureInfo& texture)
	{
		// The cached descriptor alone does not own its image view. Retain the
		// streamed texture for every captured frame that can reference the picture.
		auto* assets = context.TryGet<AssetSubsystem>();
		auto* imgui = context.TryGet<aether::ImguiSubsystem>();
		if (!texture.hasBindlessSampled || assets == nullptr || imgui == nullptr)
		{
			return;
		}
		auto& registry = assets->GetTextureRegistry();
		const TextureHandle handle = registry.FindAndAcquireSlot(texture.bindlessSampledSlot);
		if (handle.IsValid())
		{
			imgui->RetainFrameResource(std::shared_ptr<const void>(&registry, [&registry, handle](const void*) { registry.Release(handle); }));
		}
	}

	std::uint64_t TextureInspectorPanel::PictureId(app::LayerContext& context, const gpu::DebugTextureInfo& texture)
	{
		std::uint64_t& id = m_textureInspectorTextureIds[texture.handle.bits];
		if (id == 0)
		{
			if (auto* imgui = context.TryGet<aether::ImguiSubsystem>())
			{
				const ImTextureID textureId = imgui->RegisterTexture(texture.view, gpu::ImageLayout::ShaderReadOnly);
				if (textureId != ImTextureID_Invalid)
				{
					id = static_cast<std::uint64_t>(textureId);
				}
			}
		}
		return id;
	}

	void TextureInspectorPanel::DrawDetailTooltip(const gpu::DebugTextureInfo& texture)
	{
		if (!ImGui::BeginItemTooltip())
		{
			return;
		}
		if (ImGui::BeginTable("TextureMetadata", 2, ImGuiTableFlags_SizingFixedFit))
		{
			DrawMetricRow("Name", ShortRenderPassName(texture.debugName).c_str());
			DrawMetricRow("Format", FormatName(texture.format));
			DrawMetricRowFormat("Size", "{} x {}", texture.extent.width, texture.extent.height);
			DrawMetricRowFormat("Mips", "{}", texture.mipLevels);
			DrawMetricRowFormat("Layers", "{}", texture.arrayLayers);
			DrawMetricRow("Usage", ImageUsageText(texture.usage).c_str());
			DrawMetricRow("Aspect", ImageAspectText(texture.aspect).c_str());
			if (texture.hasBindlessSampled)
			{
				DrawMetricRowFormat("Bindless slot", "{}", texture.bindlessSampledSlot);
			}
			DrawMetricRowFormat("Handle", "0x{:08X}", texture.handle.bits);
			ImGui::EndTable();
		}
		ImGui::EndTooltip();
	}

	void TextureInspectorPanel::DrawList(app::LayerContext& context, const std::vector<const gpu::DebugTextureInfo*>& rows, const bool sideBySide)
	{
		const float font = ImGui::GetFontSize();
		const float height = font * 2.0f + 10.0f;
		const float room = ImGui::GetContentRegionAvail().y;
		const float wanted = height * static_cast<float>(rows.size()) + 4.0f;
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
		if (sideBySide)
		{
			ImGui::BeginChild("##textureListWide", ImVec2(ImGui::GetContentRegionAvail().x * 0.42f, 0.0f));
		}
		else
		{
			ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, height), ImVec2(FLT_MAX, std::max(height, room - 200.0f)));
			ImGui::BeginChild("##textureList", ImVec2(0.0f, std::min(wanted, std::max(height * 2.0f, room * 0.38f))), ImGuiChildFlags_ResizeY);
		}
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		if (m_scrollToSelected)
		{
			const auto at = std::ranges::find_if(rows, [this](const gpu::DebugTextureInfo* row) { return row->handle.bits == m_selectedTextureBits; });
			ImGui::SetScrollY(std::max(0.0f, static_cast<float>(at - rows.begin()) * height - ImGui::GetWindowHeight() * 0.4f));
			m_scrollToSelected = false;
		}
		ImGuiListClipper clipper;
		clipper.Begin(static_cast<int>(rows.size()), height);
		while (clipper.Step())
		{
			for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
			{
				const gpu::DebugTextureInfo& texture = *rows[static_cast<std::size_t>(i)];
				const bool selected = texture.handle.bits == m_selectedTextureBits;
				const ImVec2 pos = ImGui::GetCursorScreenPos();
				const float width = ImGui::GetContentRegionAvail().x;
				const auto source = m_sources.find(texture.handle.bits);
				const bool file = source != m_sources.end();
				const std::string name = file ? source->second.name : ShortRenderPassName(texture.debugName);
				ImGui::PushID(static_cast<int>(texture.handle.bits));
				app::NameNextWidget(name);
				if (ImGui::InvisibleButton("##row", ImVec2(width, height)))
				{
					m_selectedTextureBits = texture.handle.bits;
				}
				ImGui::PopID();
				const bool hovered = ImGui::IsItemHovered();
				DrawDetailTooltip(texture);
				if (selected || hovered)
				{
					drawList->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height), chrome::U32(selected ? chrome::kSelectionBg : chrome::kHoverBg));
				}
				if (selected)
				{
					drawList->AddRectFilled(pos, ImVec2(pos.x + 3.0f, pos.y + height), chrome::U32(chrome::kSelectionBar));
				}

				const float edge = height - 8.0f;
				const ImVec2 thumb(pos.x + 8.0f, pos.y + 4.0f);
				const ImVec2 thumbMax(thumb.x + edge, thumb.y + edge);
				drawList->AddRectFilled(thumb, thumbMax, chrome::U32(file ? chrome::kPictureBacking : chrome::kPanelHi), 2.0f);
				// A render target may be mid-write this frame, so only files show their picture.
				const std::uint64_t picture = file && texture.view != nullptr && HasFlag(texture.usage, gpu::ImageUsage::Sampled) ? PictureId(context, texture) : 0;
				if (picture != 0)
				{
					RetainForFrame(context, texture);
					drawList->AddImageRounded(ImTextureRef(static_cast<ImTextureID>(picture)), thumb, thumbMax, ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), IM_COL32_WHITE, 2.0f);
				}
				else
				{
					const ImVec2 glyph = ImGui::CalcTextSize(ICON_FA_LAYER_GROUP);
					drawList->AddText(ImVec2(thumb.x + (edge - glyph.x) * 0.5f, thumb.y + (edge - glyph.y) * 0.5f), chrome::U32(chrome::kMuted), ICON_FA_LAYER_GROUP);
				}

				const std::string size = std::format("{} x {}", texture.extent.width, texture.extent.height);
				std::string detail = file ? (source->second.usedBy.empty() ? size : source->second.usedBy) : FormatName(texture.format);
				if (const auto writer = m_writers.find(TransientIndex(texture.debugName).value_or(UINT32_MAX)); writer != m_writers.end())
				{
					detail = "Written by " + writer->second;
				}
				const std::string side = file ? source->second.kind : size;
				const float small = font * 0.88f;
				const float sideWidth = chrome::MeasureSized(small, side.c_str()).x;
				chrome::TextSized(drawList, small, ImVec2(pos.x + width - sideWidth - 10.0f, pos.y + (height - small) * 0.5f), chrome::kMuted, side.c_str());
				drawList->PushClipRect(pos, ImVec2(pos.x + width - sideWidth - 16.0f, pos.y + height), true);
				drawList->AddText(ImVec2(thumbMax.x + 10.0f, pos.y + 4.0f), chrome::U32(chrome::kText), name.c_str());
				chrome::TextSized(drawList, small, ImVec2(thumbMax.x + 10.0f, pos.y + 5.0f + font * 1.05f), selected ? chrome::kText : chrome::kMuted, detail.c_str());
				drawList->PopClipRect();
			}
		}
		ImGui::EndChild();
		ImGui::PopStyleVar();
	}

	void TextureInspectorPanel::LoadSettings(TomlConfig& config, app::LayerContext& /*context*/)
	{
		m_texturePreviewChannel = static_cast<int>(config.GetFloat("textureInspector.PreviewChannel", static_cast<float>(m_texturePreviewChannel)));
		m_texturePreviewZoom = config.GetFloat("textureInspector.PreviewZoom", m_texturePreviewZoom);
		m_texturePreviewFit = config.GetBool("textureInspector.PreviewFit", m_texturePreviewFit);
	}

	void TextureInspectorPanel::SaveSettings(TomlConfig& config, app::LayerContext& /*context*/) const
	{
		config.Set("textureInspector.PreviewChannel", static_cast<float>(m_texturePreviewChannel));
		config.Set("textureInspector.PreviewZoom", m_texturePreviewZoom);
		config.Set("textureInspector.PreviewFit", m_texturePreviewFit);
	}

	void TextureInspectorPanel::OnRenderTargetsInvalidated(app::LayerContext& context)
	{
		ReleaseTextures(context);
		if (auto* rendering = context.TryGet<RenderingSubsystem>())
		{
			rendering->SetTexturePreviewRequest(0xFFFFFFFFu, gpu::Extent2D{}, 0, 1.0f, 0, 0, false);
		}
	}

	void TextureInspectorPanel::ReleaseTextures(app::LayerContext& context)
	{
		if (auto* imgui = context.TryGet<aether::ImguiSubsystem>())
		{
			for (const auto& [_, textureId]: m_textureInspectorTextureIds)
			{
				imgui->UnregisterTexture(static_cast<ImTextureID>(textureId));
			}
			if (m_previewTextureId != 0)
			{
				imgui->UnregisterTexture(static_cast<ImTextureID>(m_previewTextureId));
			}
		}
		m_textureInspectorTextureIds.clear();
		m_previewTextureId = 0;
	}

	const char* TextureInspectorPanel::FormatName(gpu::Format format) noexcept
	{
		switch (format)
		{
			case gpu::Format::R8Unorm:
				return "R8Unorm";
			case gpu::Format::R8G8B8A8Unorm:
				return "R8G8B8A8Unorm";
			case gpu::Format::R8G8B8A8Srgb:
				return "R8G8B8A8Srgb";
			case gpu::Format::B8G8R8A8Unorm:
				return "B8G8R8A8Unorm";
			case gpu::Format::B8G8R8A8Srgb:
				return "B8G8R8A8Srgb";
			case gpu::Format::R16G16B16A16Sfloat:
				return "R16G16B16A16Sfloat";
			case gpu::Format::R32Sfloat:
				return "R32Sfloat";
			case gpu::Format::R32G32Sfloat:
				return "R32G32Sfloat";
			case gpu::Format::R32G32B32Sfloat:
				return "R32G32B32Sfloat";
			case gpu::Format::R32G32B32A32Sfloat:
				return "R32G32B32A32Sfloat";
			case gpu::Format::D16Unorm:
				return "D16Unorm";
			case gpu::Format::D24UnormS8Uint:
				return "D24UnormS8Uint";
			case gpu::Format::X8D24UnormPack32:
				return "X8D24UnormPack32";
			case gpu::Format::D32Sfloat:
				return "D32Sfloat";
			case gpu::Format::D16UnormS8Uint:
				return "D16UnormS8Uint";
			case gpu::Format::D32SfloatS8Uint:
				return "D32SfloatS8Uint";
			case gpu::Format::BC4UnormBlock:
				return "BC4UnormBlock";
			case gpu::Format::BC7UnormBlock:
				return "BC7UnormBlock";
			case gpu::Format::BC7SrgbBlock:
				return "BC7SrgbBlock";
			case gpu::Format::Undefined:
			default:
				return "Undefined";
		}
	}

	std::string TextureInspectorPanel::ImageUsageText(gpu::ImageUsage usage)
	{
		std::string text;
		auto add = [&](std::string_view part)
		{
			if (!text.empty())
			{
				text += " | ";
			}
			text += part;
		};
		if (HasFlag(usage, gpu::ImageUsage::TransferSrc))
		{
			add("TransferSrc");
		}
		if (HasFlag(usage, gpu::ImageUsage::TransferDst))
		{
			add("TransferDst");
		}
		if (HasFlag(usage, gpu::ImageUsage::Sampled))
		{
			add("Sampled");
		}
		if (HasFlag(usage, gpu::ImageUsage::Storage))
		{
			add("Storage");
		}
		if (HasFlag(usage, gpu::ImageUsage::ColorAttachment))
		{
			add("ColorAttachment");
		}
		if (HasFlag(usage, gpu::ImageUsage::DepthStencilAttachment))
		{
			add("DepthStencilAttachment");
		}
		if (HasFlag(usage, gpu::ImageUsage::HostTransfer))
		{
			add("HostTransfer");
		}
		return text.empty() ? "None" : text;
	}

	std::string TextureInspectorPanel::ImageAspectText(gpu::ImageAspect aspect)
	{
		std::string text;
		auto add = [&](std::string_view part)
		{
			if (!text.empty())
			{
				text += " | ";
			}
			text += part;
		};
		if (HasFlag(aspect, gpu::ImageAspect::Color))
		{
			add("Color");
		}
		if (HasFlag(aspect, gpu::ImageAspect::Depth))
		{
			add("Depth");
		}
		if (HasFlag(aspect, gpu::ImageAspect::Stencil))
		{
			add("Stencil");
		}
		return text.empty() ? "None" : text;
	}
} // namespace aether::editor
