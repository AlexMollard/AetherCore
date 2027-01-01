#include "debug/MaterialAssetEditor.hpp"

#include <cfloat>
#include <filesystem>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "assets/AssetManager.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/InspectorWidgets.hpp"
#include "Icons.hpp"
#include "EditorDragDrop.hpp"
#include "io/FileSystem.hpp"
#include "layers/AppLayer.hpp"
#include "material/MaterialSystem.hpp"
#include "material/TextureRegistry.hpp"
#include "scene/Components.hpp"
#include "scene/World.hpp"

namespace aether::editor
{
	namespace
	{
		void ReleaseMaterialAssetTextures(AssetManager& assets, const MaterialAsset& material)
		{
			auto& textures = assets.GetTextureRegistry();
			for (const TextureHandle h: {material.albedoTex, material.normalTex, material.metallicRoughnessTex, material.occlusionTex, material.emissiveTex})
			{
				if (h.IsValid())
				{
					textures.Release(h);
				}
			}
		}

	// Same field mapping the scene serde uses, keyed by the scene TOML names so the
	// component, the file and both copiers agree on what a field is called.
	void ApplyMaterialOverridesTo(MaterialAsset& onto, const MaterialAsset& from, const std::vector<std::string>& keys)
	{
		for (const std::string& key: keys)
		{
			if (key == "base_color") { onto.baseColorFactor = from.baseColorFactor; }
			else if (key == "metallic") { onto.metallicFactor = from.metallicFactor; }
			else if (key == "roughness") { onto.roughnessFactor = from.roughnessFactor; }
			else if (key == "occlusion") { onto.occlusionStrength = from.occlusionStrength; }
			else if (key == "alpha_cutoff") { onto.alphaCutoff = from.alphaCutoff; }
			else if (key == "emissive") { onto.emissiveFactor = from.emissiveFactor; }
			else if (key == "double_sided") { onto.doubleSided = from.doubleSided; }
			else if (key == "alpha_blend") { onto.alphaBlend = from.alphaBlend; }
			else if (key == "alpha_mask") { onto.alphaMask = from.alphaMask; }
			else if (key == "vertex_color") { onto.modulateVertexColor = from.modulateVertexColor; }
			else if (key == "receive_shadows") { onto.receiveShadows = from.receiveShadows; }
			else if (key == "baked_lighting") { onto.bakedLighting = from.bakedLighting; }
			else if (key == "object_lit") { onto.objectLit = from.objectLit; }
			else if (key == "foliage") { onto.foliage = from.foliage; }
			else if (key == "sky") { onto.sky = from.sky; }
			else if (key == "light_shaft") { onto.lightShaft = from.lightShaft; }
			else if (key == "gem") { onto.gem = from.gem; }
			else if (key == "sheen") { onto.sheen = from.sheen; }
			else if (key == "water") { onto.water = from.water; }
			else if (key == "character") { onto.character = from.character; }
			else if (key == "additive_blend") { onto.additiveBlend = from.additiveBlend; }
			else if (key == "uv_scroll") { onto.uvScroll = from.uvScroll; }
			else if (key == "distance_fade") { onto.distanceFade = from.distanceFade; }
			else if (key == "anime") { onto.anime = from.anime; }
		}
	}

	} // namespace

	bool DrawAnimeRoleCombo(const char* id, AnimeMaterialRole& role)
	{
		int index = static_cast<int>(role);
		const bool changed = ImGui::Combo(id, &index, [](void*, int i) { return kAnimeRoleNames[static_cast<std::size_t>(i)].data(); }, nullptr, static_cast<int>(kAnimeRoleNames.size()));
		role = static_cast<AnimeMaterialRole>(index);
		return changed;
	}

	bool MaterialSpecEquals(const MaterialPresetSpec& a, const MaterialPresetSpec& b)
	{
		const MaterialAsset& x = a.material;
		const MaterialAsset& y = b.material;
		return x.baseColorFactor == y.baseColorFactor && x.emissiveFactor == y.emissiveFactor
		        && x.metallicFactor == y.metallicFactor && x.roughnessFactor == y.roughnessFactor
		        && x.occlusionStrength == y.occlusionStrength && x.alphaCutoff == y.alphaCutoff
		        && x.doubleSided == y.doubleSided && x.alphaBlend == y.alphaBlend && x.alphaMask == y.alphaMask
		        && x.modulateVertexColor == y.modulateVertexColor && x.receiveShadows == y.receiveShadows && x.anime == y.anime
		        && a.albedoPath == b.albedoPath && a.normalPath == b.normalPath
		        && a.metallicRoughnessPath == b.metallicRoughnessPath && a.occlusionPath == b.occlusionPath
		        && a.emissivePath == b.emissivePath && a.shaderVfsPath == b.shaderVfsPath;
	}


	// Push a just-saved material asset into every entity linked to it, leaving each
	// entity's own overridden fields alone. This is the half of "linked" that you can
	// actually see: edit the asset, and the objects using it change now rather than on
	// the next scene load.
	int PropagateMaterialAsset(app::LayerContext& context, World& world, const std::string& assetPath)
	{
		auto* assets = context.TryGet<AssetManager>();
		if (assets == nullptr)
		{
			return 0;
		}
		auto loaded = assets->LoadMaterialPreset(assetPath);
		if (!loaded)
		{
			return 0;
		}

		std::vector<std::pair<Entity, MaterialAsset>> pending;
		for (const auto& [enttE, link]: world.GetRegistry().view<MaterialLinkComponent>().each())
		{
			if (link.assetPath != assetPath)
			{
				continue;
			}
			const Entity entity = World::FromEntt(enttE);
			MaterialAsset merged = *loaded;
			if (const auto* inst = world.TryGet<MaterialInstanceComponent>(entity))
			{
				// Re-applying the asset must not undo what this entity overrode.
				ApplyMaterialOverridesTo(merged, inst->asset, link.overrides);
			}
			pending.emplace_back(entity, merged);
		}

		// Collected first: AssignMaterial touches components the view is iterating.
		for (const auto& [entity, material]: pending)
		{
			MaterialSystem::AssignMaterial(world, entity, assets->GetMaterialRegistry(), assets->GetPipelineCache(), material);
		}
		ReleaseMaterialAssetTextures(*assets, *loaded);
		return static_cast<int>(pending.size());
	}


	// Edits the .material.toml itself, rather than a copy living on some entity. This is
	// what makes a material an asset: change it here and every object that references it
	// changes, instead of you re-applying a preset object by object.
	void DrawMaterialAssetEditor(const std::string& assetPath, MaterialAssetEditState& state)
	{
		if (!state.loaded || state.path != assetPath)
		{
			state.path = assetPath;
			state.loaded = false;
			state.dirty = false;
			state.error.clear();
			auto text = io::FileSystem::ReadFileText(assetPath);
			if (!text)
			{
				// Never offer to save over a file we could not read - that turns an
				// unreadable material into an overwritten one.
				state.error = "Could not read this material.";
				state.spec = {};
			}
			else
			{
				// A file that does not parse yields a DEFAULT spec, and saving that back is
				// exactly the "unreadable material into an overwritten one" this guard exists
				// to prevent - the read check above only caught a file that could not be read
				// at all.
				bool parsed = false;
				// The cooked "MATL" form is binary; handing it to the TOML parser only logs an error.
				if (!text->starts_with("MATL"))
				{
					state.spec = MaterialSerializer::Parse(assetPath, *text, &parsed);
				}
				if (!parsed)
				{
					state.error = MaterialParseError(*text);
					state.spec = {};
					state.loaded = false;
				}
				else
				{
					state.saved = state.spec;
					state.loaded = true;
				}
			}
		}

		if (!state.error.empty())
		{
			ImGui::TextColored(chrome::kWarning, "%s", state.error.c_str());
			return;
		}

		MaterialAsset& m = state.spec.material;
		constexpr ImGuiTreeNodeFlags kOpen = ImGuiTreeNodeFlags_DefaultOpen;
		if (iw::SectionHeader(ICON_FA_IMAGE "  Textures", kOpen))
		{
			const std::pair<const char*, std::string*> slots[] = {
			        {"Base color", &state.spec.albedoPath},
			        {"Normal", &state.spec.normalPath},
			        {"Metallic / roughness", &state.spec.metallicRoughnessPath},
			        {"Occlusion", &state.spec.occlusionPath},
			        {"Emissive", &state.spec.emissivePath},
			};
			for (const auto& [label, path]: slots)
			{
				ImGui::PushID(label);
				iw::LabelColumn(label);
				const bool assigned = !path->empty();
				const std::string name = (assigned ? std::filesystem::path(*path).filename().generic_string() : std::string("Empty")) + "###slot";
				// A framed slot the width of the row, so an empty one still looks like
				// somewhere a texture goes and all of it is the drop target.
				const float side = ImGui::GetFrameHeight();
				const ImVec2 slotSize(std::max(1.0f, ImGui::GetContentRegionAvail().x - side - 4.0f), 0.0f);
				ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
				ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(assigned ? ImGuiCol_Text : ImGuiCol_TextDisabled));
				ImGui::ButtonEx(name.c_str(), slotSize, ImGuiButtonFlags_AlignTextBaseLine);
				ImGui::PopStyleColor(2);
				ImGui::SetItemTooltip("%s", assigned ? path->c_str() : "Drag a texture from the File Explorer onto this slot.");
				if (ImGui::BeginDragDropTarget())
				{
					if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(dragdrop::kFilePayload);
					        payload != nullptr && payload->DataSize == sizeof(dragdrop::FilePayload))
					{
						const auto* file = static_cast<const dragdrop::FilePayload*>(payload->Data);
						if (file->kind == dragdrop::FileKind::Texture)
						{
							*path = file->path;
						}
					}
					ImGui::EndDragDropTarget();
				}

				ImGui::SameLine(0.0f, 4.0f);
				ImGui::BeginDisabled(!assigned);
				if (chrome::GhostIconButton(ICON_FA_XMARK, "##clear", ImVec2(side, side)))
				{
					path->clear();
				}
				ImGui::EndDisabled();
				if (assigned)
				{
					ImGui::SetItemTooltip("Clear this slot");
				}
				ImGui::PopID();
			}
		}

		if (iw::SectionHeader(ICON_FA_SLIDERS "  Surface", kOpen))
		{
			iw::PropColor4("Base color", &m.baseColorFactor.x);
			iw::PropSlider("Metallic", &m.metallicFactor, 0.0f, 1.0f, "%.2f", "0 for everything except bare metal.");
			iw::PropSlider("Roughness", &m.roughnessFactor, 0.0f, 1.0f, "%.2f", "0 is a mirror, 1 is chalk.");
			iw::PropSlider("Occlusion", &m.occlusionStrength, 0.0f, 1.0f, "%.2f", "How strongly the occlusion texture darkens ambient light.");
			iw::PropColor3("Emissive", &m.emissiveFactor.x, "Light this surface gives off. Not affected by lighting.", /*mixed*/ false, /*hdr*/ true);
		}

		if (iw::SectionHeader(ICON_FA_GEAR "  Options", kOpen))
		{
			iw::PropCheckbox("Two-sided", &m.doubleSided, "Draw back faces as well as front faces.");
			iw::PropCheckbox("Blend", &m.alphaBlend, "Blend with what is behind, using the base color's alpha.");
			iw::PropCheckbox("Alpha mask", &m.alphaMask, "Discard pixels below the cutoff instead of blending.");
			if (m.alphaMask)
			{
				iw::PropSlider("Cutoff", &m.alphaCutoff, 0.0f, 1.0f, "%.2f", "Pixels below this alpha are discarded.");
			}
			iw::PropCheckbox("Receives shadows", &m.receiveShadows, "Show shadows cast by other objects.");
			iw::PropCheckbox("Vertex color", &m.modulateVertexColor, "Multiply the base color by the mesh's own vertex colors.");
		}

		if (iw::SectionHeader(ICON_FA_PAINTBRUSH "  Anime shading", m.anime.has_value() ? kOpen : ImGuiTreeNodeFlags_None))
		{
			bool animeEnabled = m.anime.has_value();
			if (iw::PropCheckbox("Enabled", &animeEnabled))
			{
				m.anime = animeEnabled ? std::optional<AnimeMaterialSettings>(AnimeMaterialSettings{}) : std::nullopt;
			}
			if (m.anime.has_value())
			{
				AnimeMaterialSettings& anime = *m.anime;
				iw::PropLabel("Role");
				DrawAnimeRoleCombo("##role", anime.role);
				ImGui::SetItemTooltip("Which shading conventions apply: faces, hair and eyes are lit unlike cloth.");
				ForEachAnimeField(anime,
				        [](const char* key, const char* label, auto& value, float maximum, const char* tip)
				        {
					        ImGui::PushID(key);
					        if constexpr (std::is_same_v<std::remove_reference_t<decltype(value)>, float>)
					        {
						        iw::PropSlider(label, &value, 0.0f, maximum, "%.3f", tip);
					        }
					        else
					        {
						        iw::PropColor3(label, &value.x, tip, /*mixed*/ false, /*hdr*/ maximum > 1.0f);
					        }
					        ImGui::PopID();
				        });
			}
		}

		// A comparison with the file, not a flag from the widgets: it also drives the preview.
		// Nothing is written here. There is no undo for a file, so its window saves when asked.
		state.dirty = !MaterialSpecEquals(state.spec, state.saved);
	}

} // namespace aether::editor
