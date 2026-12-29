#pragma once

#include <cstddef>
#include <functional>
#include <span>
#include <string>
#include <string_view>

#include "material/MaterialAsset.hpp"
#include "utils/Expected.hpp"

namespace aether
{
	class BinaryReader;
	class TextureRegistry;

	// A material as it exists on DISK, before its textures have been acquired.
	//
	// MaterialAsset holds TextureHandles, which are registry indices and mean nothing in a
	// file. This is the same material with those slots still as paths, which is what both
	// reading and writing need.
	struct MaterialPresetSpec
	{
		MaterialAsset material{};
		std::string albedoPath;
		std::string normalPath;
		std::string metallicRoughnessPath;
		std::string occlusionPath;
		std::string emissivePath;
		std::string shaderVfsPath;
		// The node graph that generated this material's shader, as raw TOML, or empty when
		// the material was authored by hand.
		//
		// Carried as TEXT because the graph belongs to the editor and the engine has no
		// business knowing what a node is: it round-trips the block untouched, so a graph can
		// grow new node types without the engine changing at all. It lives in the material
		// file rather than beside it so that a material is ONE file - a sidecar meant every
		// material had a second file to keep in step, rename with it, and remember to delete.
		std::string graphSection;
	};

	// Read and write the authored TOML form of a material.
	//
	// Both directions live together on purpose: the writer must emit exactly the keys the
	// reader accepts, and when they lived apart the reader silently had no key for
	// modulateVertexColor or receiveShadows - a field the inspector could edit but a file
	// could never carry. Keeping them adjacent is what makes a round-trip testable, and
	// MaterialSerializerTests does exactly that.
	//
	// The binary `.material` the model importer emits is the COOKED form of the same data.
	// This text form is the one a person edits and git diffs.
	namespace MaterialSerializer
	{
		// Loads authored files, folder presets (properties.toml plus map aliases), and cooked binaries.
		// Texture references remain VFS paths; callers own texture acquisition and shader interning.
		[[nodiscard]] Expected<MaterialPresetSpec> Load(std::string_view path);
		// Parse already-reserved file bytes without another filesystem read.
		[[nodiscard]] Expected<MaterialPresetSpec> LoadBytes(std::string_view path, std::span<const std::byte> bytes, const std::function<bool(std::size_t)>& reserve);

		// The cooked file's optional last record (MATL_VERSION 4), shared with the model loader.
		// False when it is truncated or names an unknown role.
		[[nodiscard]] bool ReadAnimeRecord(BinaryReader& reader, std::uint32_t version, std::optional<AnimeMaterialSettings>& out);

		// `path` is the material's own VFS path, used to resolve relative texture references.
		// `ok` reports whether the text parsed. A malformed file yields a DEFAULT spec, and
		// writing that back over the user's material destroys it - so anything that may save
		// must refuse when this is false. (Scenes learned the same lesson: never save over a
		// file that did not parse.)
		[[nodiscard]] MaterialPresetSpec Parse(std::string_view path, const std::string& text, bool* ok = nullptr);

		[[nodiscard]] std::string ToToml(const MaterialPresetSpec& spec);

		// Resolves each texture handle back to the path it was acquired from, so a material
		// edited in memory can be written back out.
		[[nodiscard]] MaterialPresetSpec Describe(const MaterialAsset& material, const TextureRegistry& textures);
	} // namespace MaterialSerializer
} // namespace aether
