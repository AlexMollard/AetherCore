#pragma once

#include <string>
#include <string_view>

#include "material/MaterialSerializer.hpp"

namespace aether
{
	class World;
}

namespace aether::app
{
	struct LayerContext;
}

namespace aether::editor
{
	// Editing state for one open material asset.
	//
	// Held by whichever panel is showing it, so a slider drag mutates one in-memory copy and
	// the file is written once the drag ends rather than on every frame.
	struct MaterialAssetEditState
	{
		std::string path;
		MaterialPresetSpec spec;
		// The material as it currently is ON DISK. A write only happens when `spec` actually
		// differs from this, so an ImGui "changed" that carries no change - a widget rebuilt
		// under the cursor, a panel moving beneath a slider - cannot silently rewrite the
		// asset. It did exactly that once, turning a roughness of 0.85 into 0.04.
		MaterialPresetSpec saved;
		bool loaded = false;
		bool dirty = false;
		std::string error;
	};

	// Why a material's text would not parse. Imported models write the cooked form, which is
	// not a broken file, so it must not be reported as one.
	[[nodiscard]] inline std::string MaterialParseError(const std::string_view text)
	{
		return text.starts_with("MATL") ? "It was imported with a model. Open the Material window to see it or make an editable copy."
		                                : "The file is not readable TOML, and editing it would overwrite it with defaults. Fix the file first.";
	}

	// Draws the material's own fields and keeps `state.dirty` true while they differ from the
	// file. The window holding it does the saving.
	void DrawMaterialAssetEditor(const std::string& assetPath, MaterialAssetEditState& state);

	// Role picker shared with the inspector's per-entity material section.
	bool DrawAnimeRoleCombo(const char* id, AnimeMaterialRole& role);

	// True when two materials carry the same values. Used to decide whether anything actually
	// changed - both for enabling Save and for deciding the preview needs rebuilding.
	[[nodiscard]] bool MaterialSpecEquals(const MaterialPresetSpec& a, const MaterialPresetSpec& b);

	// Re-applies a material asset to every entity linked to it, leaving each entity's
	// overridden fields alone. Returns how many entities were updated.
	int PropagateMaterialAsset(app::LayerContext& context, World& world, const std::string& assetPath);
} // namespace aether::editor
