#include "debug/AddToScene.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <system_error>
#include <utility>

#include <imgui.h>

#include "EditorDragDrop.hpp"
#include "Icons.hpp"
#include "SceneSelection.hpp"
#include "assets/AssetManager.hpp"
#include "assets/SpriteAssetStore.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/EditorCommand.hpp"
#include "debug/ViewportWidgets.hpp"
#include "editor/ComponentCatalog.hpp"
#include "editor/EditorProjectContext.hpp"
#include "editor/ModelImport.hpp"
#include "editor/UndoStack.hpp"
#include "io/PlatformPaths.hpp"
#include "layers/AppLayer.hpp"
#include "material/MaterialAsset.hpp"
#include "material/MaterialSystem.hpp"
#include "mesh/PrimitiveMeshes.hpp"
#include "particles/ParticleComponents.hpp"
#include "scene/CameraComponents.hpp"
#include "scene/Components.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/LightComponents.hpp"
#include "scene/World.hpp"
#include "ui/UiComponents.hpp"
#include "ui/UiEntities.hpp"
#include "ui/UiLayoutSystem.hpp"
#include "utils/FuzzyMatch.hpp"
#include "utils/Logger.hpp"

namespace aether::editor
{
	namespace ui_rows = viewportui;

	namespace
	{
		Entity Named(World& world, const char* name)
		{
			const Entity entity = world.Create();
			world.Emplace<NameComponent>(entity, NameComponent{.name = name});
			return entity;
		}

		Entity Placed(World& world, const char* name)
		{
			const Entity entity = Named(world, name);
			world.Emplace<TransformComponent>(entity);
			return entity;
		}

		Entity CreatePrimitive(app::LayerContext& context, const PrimitiveMeshInfo& primitive)
		{
			auto* primitives = context.TryGet<PrimitiveMeshes>();
			auto* assets = context.TryGet<AssetManager>();
			if (!primitives || !assets)
			{
				return {};
			}
			World& world = context.Get<World>();
			const Entity e = Placed(world, primitive.display);
			world.Emplace<MeshComponent>(e, MeshComponent{.mesh = &primitives->Get(primitive.mesh)});
			world.Emplace<MeshSourceComponent>(e, MeshSourceComponent{.kind = MeshSourceComponent::Kind::Primitive, .path = primitive.name, .primitiveIndex = 0});
			MaterialAsset asset{};
			asset.baseColorFactor = glm::vec4(0.85f, 0.85f, 0.82f, 1.f);
			asset.roughnessFactor = 0.6f;
			asset.metallicFactor = 0.0f;
			asset.doubleSided = true;
			MaterialSystem::AssignMaterial(world, e, assets->GetMaterialRegistry(), assets->GetPipelineCache(), asset);
			return e;
		}

		std::string ToLower(std::string text)
		{
			std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return text;
		}

		void ApplySpriteRegion(SpriteRendererComponent& renderer, const SpriteAtlasAsset& atlas, const SpriteRegion& region, std::string_view atlasPath)
		{
			renderer.texturePath = atlas.texturePath;
			renderer.atlasPath = atlasPath;
			renderer.spriteId = region.id;
			renderer.uvRect = region.uvRect;
			renderer.pixelSize = region.pixelSize;
			renderer.pivot = region.pivot;
			renderer.pixelsPerUnit = atlas.pixelsPerUnit;
			renderer.visible = true;
		}

		// Shows the picture, atlas or animation selected in the Files window, if one is.
		Entity CreateSprite(app::LayerContext& context, bool animated)
		{
			World& world = context.Get<World>();
			const auto& selection = context.Get<SceneSelection>();
			const std::string selectedPath = selection.HasAsset() ? selection.SelectedAsset().path : std::string{};
			const std::string lowerPath = ToLower(selectedPath);
			const Entity entity = Placed(world, animated ? "Animated Sprite" : "Sprite");
			auto& renderer = world.Emplace<SpriteRendererComponent>(entity);
			SpriteAnimatorComponent* animator = animated ? &world.Emplace<SpriteAnimatorComponent>(entity) : nullptr;

			if (auto* sprites = context.TryGet<SpriteAssetStore>(); sprites != nullptr && !selectedPath.empty())
			{
				std::string atlasPath;
				AssetObjectId spriteId{};
				if (lowerPath.ends_with(".spriteanim.toml"))
				{
					if (const auto loaded = sprites->LoadAnimation(selectedPath); loaded.has_value())
					{
						const SpriteAnimationAsset& animation = **loaded;
						atlasPath = animation.atlasPath;
						if (!animation.frames.empty())
						{
							spriteId = animation.frames.front().spriteId;
						}
						if (animator != nullptr)
						{
							animator->animationPath = selectedPath;
						}
					}
				}
				else if (lowerPath.ends_with(".spriteatlas.toml"))
				{
					atlasPath = selectedPath;
				}

				if (!atlasPath.empty())
				{
					if (const auto loaded = sprites->LoadAtlas(atlasPath); loaded.has_value())
					{
						const SpriteAtlasAsset& atlas = **loaded;
						const SpriteRegion* region = spriteId.IsValid() ? atlas.Find(spriteId) : (atlas.sprites.empty() ? nullptr : &atlas.sprites.front());
						if (region != nullptr)
						{
							ApplySpriteRegion(renderer, atlas, *region, atlasPath);
						}
					}
				}
			}
			if (renderer.texturePath.empty() && (lowerPath.ends_with(".png") || lowerPath.ends_with(".jpg") || lowerPath.ends_with(".jpeg") || lowerPath.ends_with(".bmp") || lowerPath.ends_with(".tga")))
			{
				renderer.texturePath = selectedPath;
			}
			return entity;
		}

		// The first camera of a scene is the one the game starts on.
		Entity AsMainIfFirst(World& world, Entity camera)
		{
			if (!ecs::GetMainCameraEntity(world).IsValid())
			{
				ecs::SetMainCameraEntity(world, camera);
			}
			return camera;
		}

		Entity FindOrCreateCanvas(World& world)
		{
			Entity firstCanvas{};
			world.View<ui::UICanvas>().each(
			        [&](entt::entity canvasEntity, ui::UICanvas&)
			        {
				        if (!firstCanvas.IsValid())
				        {
					        firstCanvas = World::FromEntt(canvasEntity);
				        }
			        });
			return firstCanvas.IsValid() ? firstCanvas : ui::CreateCanvasEntity(world);
		}

		// Selects what `make` made and records it. Something put in a new canvas brings the canvas.
		void Add(app::LayerContext& context, const std::string& label, const std::function<Entity(app::LayerContext&)>& make)
		{
			World& world = context.Get<World>();
			const std::vector<Entity> before = world.Roots();
			const Entity made = make(context);
			if (!made.IsValid())
			{
				return;
			}
			Entity root = made;
			for (const auto* link = world.TryGet<HierarchyComponent>(root); link != nullptr && link->parent.IsValid(); link = world.TryGet<HierarchyComponent>(root))
			{
				root = link->parent;
			}
			if (std::ranges::contains(before, root))
			{
				root = made;
			}
			context.Get<SceneSelection>().Select(made);
			if (auto* undo = context.TryGet<UndoStack>())
			{
				if (auto command = SubtreeLifetimeCommand::Capture(world, context.services, {root}, /*createdByThisEdit=*/true, ("Add " + label).c_str()))
				{
					undo->Record(std::move(command));
				}
			}
		}

		struct ModelFile
		{
			std::string name;
			std::string path;
		};

		// Read again each time a menu that lists them opens.
		std::vector<ModelFile> FindModels(const app::EditorProjectContext* project)
		{
			std::vector<ModelFile> models;
			if (project == nullptr || !project->IsLoaded())
			{
				return models;
			}
			std::error_code ec;
			for (auto it = std::filesystem::recursive_directory_iterator(project->assetsDir, std::filesystem::directory_options::skip_permission_denied, ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
			{
				const std::filesystem::path& file = it->path();
				// A .mesh is what a source model is baked into, so it is listed only on its own.
				const bool baked = file.extension() == ".mesh";
				if (dragdrop::ClassifyFile(file) != dragdrop::FileKind::Model || (baked && std::ranges::any_of(std::array{".glb", ".gltf", ".vrm"}, [&](const char* source) { return std::filesystem::exists(std::filesystem::path(file).replace_extension(source)); })))
				{
					continue;
				}
				models.push_back({io::PlatformPaths::PathToUtf8(file.stem()), "project://" + io::PlatformPaths::PathToUtf8(file.lexically_relative(project->root))});
				std::ranges::replace(models.back().path, '\\', '/');
			}
			std::ranges::sort(models, {}, &ModelFile::name);
			return models;
		}

		std::vector<ModelFile> g_models;

		void ModelRow(app::LayerContext& context, const ModelFile& model)
		{
			ImGui::PushID(model.path.c_str());
			if (ui_rows::MenuRow(ICON_FA_CUBES, model.name.c_str()))
			{
				AddModelToScene(context, model.name, model.path);
			}
			ImGui::SetItemTooltip("%s", model.path.c_str());
			ImGui::PopID();
		}
	} // namespace

	void AddModelToScene(app::LayerContext& context, const std::string& name, const std::string& path)
	{
		Add(context, name, [&](app::LayerContext& ctx)
		{
			std::string error;
			const Entity root = ImportModelIntoScene(ctx.Get<World>(), ctx.services, path, glm::mat4(1.0f), std::string{}, error);
			if (!root.IsValid())
			{
				AE_WARN(LogCategory::App, "Could not add '{}': {}", path, error);
			}
			return root;
		});
	}

	const std::vector<AddItem>& AddItems()
	{
		static const std::vector<AddItem> items = []
		{
			using Context = app::LayerContext;
			std::vector<AddItem> list;
			const auto add = [&](AddGroup group, const char* icon, const char* label, std::function<Entity(Context&)> make) { list.push_back({icon, label, group, std::move(make)}); };
			const auto addUi = [&](const char* icon, const char* label, Entity (*make)(World&, Entity)) 
			{
				add(AddGroup::Ui, icon, label, [make](Context& c)
				{
					World& world = c.Get<World>();
					// Inside the selected UI element, or on the first canvas.
					const Entity parent = c.Get<SceneSelection>().Primary();
					const Entity canvas = ui::FindOwningCanvas(world, parent);
					const Entity made = make(world, canvas.IsValid() ? canvas : FindOrCreateCanvas(world));
					if (canvas.IsValid() && parent != canvas)
					{
						ecs::SetParent(world, made, parent);
					}
					return made;
				});
			};

			add(AddGroup::Other, ICON_FA_CUBE, "Empty Entity", [](Context& c) { return Named(c.Get<World>(), "Entity"); });
			for (const PrimitiveMeshInfo& primitive: kPrimitiveMeshes)
			{
				add(AddGroup::Shapes, PrimitiveMeshIcon(primitive.mesh), primitive.display, [&primitive](Context& c) { return CreatePrimitive(c, primitive); });
			}
			add(AddGroup::Lights, ICON_FA_LIGHTBULB, "Point Light", [](Context& c) { return ecs::CreatePointLightEntity(c.Get<World>(), {0.0f, 5.0f, 0.0f}, PointLightComponent{}); });
			add(AddGroup::Lights, ICON_FA_LIGHTBULB, "Spot Light", [](Context& c) { return ecs::CreateSpotLightEntity(c.Get<World>(), {0.0f, 8.0f, 0.0f}, {0.0f, -0.85f, -0.5f}, SpotLightComponent{}); });
			add(AddGroup::Other, ICON_FA_VIDEO, "Camera", [](Context& c)
			{
				World& world = c.Get<World>();
				return AsMainIfFirst(world, ecs::CreateCameraEntity(world, {0.0f, 3.0f, 8.0f}, {0.0f, -0.35f, -1.0f}, CameraComponent{}));
			});
			add(AddGroup::Other, ICON_FA_WAND_MAGIC_SPARKLES, "Particles", [](Context& c)
			{
				World& world = c.Get<World>();
				const Entity entity = Placed(world, "Particle Emitter");
				world.Emplace<ParticleEmitterComponent>(entity);
				return entity;
			});
			add(AddGroup::Other, ICON_FA_CLOUD_SUN, "Sky", [](Context& c)
			{
				World& world = c.Get<World>();
				const Entity entity = Named(world, "Sky");
				world.Emplace<SkyComponent>(entity);
				return entity;
			});
			add(AddGroup::TwoD, ICON_FA_IMAGE, "Sprite", [](Context& c) { return CreateSprite(c, false); });
			add(AddGroup::TwoD, ICON_FA_FILM, "Animated Sprite", [](Context& c) { return CreateSprite(c, true); });
			add(AddGroup::TwoD, ICON_FA_LAYER_GROUP, "Tile Map", [](Context& c)
			{
				World& world = c.Get<World>();
				const Entity entity = Placed(world, "Tile Map");
				world.Emplace<TileMapComponent>(entity);
				return entity;
			});
			add(AddGroup::TwoD, ICON_FA_VIDEO, "2D Camera", [](Context& c)
			{
				World& world = c.Get<World>();
				CameraComponent camera{};
				camera.projection = CameraProjection::Orthographic;
				camera.orthographicHeight = 10.0f;
				camera.background = CameraBackground::SolidColour;
				return AsMainIfFirst(world, ecs::CreateCameraEntity(world, {0.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f}, camera, "2D Camera"));
			});
			add(AddGroup::Ui, ICON_FA_WINDOW_MAXIMIZE, "Canvas", [](Context& c) { return ui::CreateCanvasEntity(c.Get<World>()); });
			addUi(ICON_FA_IMAGE, "Image", [](World& w, Entity canvas) { return ui::CreateImageEntity(w, canvas); });
			addUi(ICON_FA_FONT, "Text", [](World& w, Entity canvas) { return ui::CreateTextEntity(w, canvas); });
			addUi(ICON_FA_SLIDERS, "Slider", [](World& w, Entity canvas) { return ui::CreateSliderEntity(w, canvas); });
			addUi(ICON_FA_TOGGLE_ON, "Toggle", [](World& w, Entity canvas) { return ui::CreateToggleEntity(w, canvas); });
			addUi(ICON_FA_SQUARE, "Button", [](World& w, Entity canvas) { return ui::CreateButtonEntity(w, canvas); });
			addUi(ICON_FA_KEYBOARD, "Text Box", [](World& w, Entity canvas) { return ui::CreateTextBoxEntity(w, canvas); });
			addUi(ICON_FA_BARS_PROGRESS, "Progress Bar", [](World& w, Entity canvas) { return ui::CreateProgressBarEntity(w, canvas); });
			return list;
		}();
		return items;
	}

	void AddToScene(app::LayerContext& context, const AddItem& item)
	{
		Add(context, item.label, item.make);
	}

	void AddToScene(app::LayerContext& context, const std::string_view label)
	{
		if (const auto it = std::ranges::find(AddItems(), label, &AddItem::label); it != AddItems().end())
		{
			AddToScene(context, *it);
		}
	}

	void DrawModelRows(app::LayerContext& context)
	{
		if (ImGui::IsWindowAppearing())
		{
			g_models = FindModels(context.TryGet<app::EditorProjectContext>());
		}
		for (const ModelFile& model: g_models)
		{
			ModelRow(context, model);
		}
		if (g_models.empty())
		{
			ui_rows::MenuRow("", "No models in this project", {.enabled = false});
		}
	}

	void DrawAddMenu(app::LayerContext& context)
	{
		static char query[64]{};
		if (ImGui::IsWindowAppearing())
		{
			query[0] = '\0';
			g_models = FindModels(context.TryGet<app::EditorProjectContext>());
			ImGui::SetKeyboardFocusHere();
		}
		ImGui::SetCursorPos(ImVec2(10.0f, ImGui::GetCursorPosY() + 5.0f));
		const bool entered = ui_rows::SearchInput("##findAdd", "Search what to add", query, sizeof(query), ImGui::GetWindowWidth() - 20.0f, ImGuiInputTextFlags_EnterReturnsTrue);
		ImGui::Dummy(ImVec2(0.0f, 4.0f));

		const auto row = [&](const AddItem& item)
		{
			if (ui_rows::MenuRow(item.icon, item.label.c_str()))
			{
				AddToScene(context, item);
			}
		};
		if (query[0] != '\0')
		{
			const AddItem* first = nullptr;
			for (const AddItem& item: AddItems())
			{
				if (FuzzyMatch(query, item.label))
				{
					first = first == nullptr ? &item : first;
					row(item);
				}
			}
			bool any = first != nullptr;
			for (const ModelFile& model: g_models)
			{
				if (FuzzyMatch(query, model.name))
				{
					any = true;
					ModelRow(context, model);
				}
			}
			if (!any)
			{
				ui_rows::MenuRow("", "Nothing has that name", {.enabled = false});
			}
			if (entered && first != nullptr)
			{
				AddToScene(context, *first);
				ImGui::CloseCurrentPopup();
			}
			return;
		}

		const auto named = [&](std::string_view label) { row(*std::ranges::find(AddItems(), label, &AddItem::label)); };
		const auto group = [&](const char* icon, const char* label, const char* hint, AddGroup which)
		{
			ui_rows::SubMenu(icon, label, hint, [&]
			{
				for (const AddItem& item: AddItems())
				{
					if (item.group == which)
					{
						row(item);
					}
				}
			});
		};
		ui_rows::MenuCaption("Often used");
		named("Empty Entity");
		ui_rows::SubMenu(ICON_FA_CUBES, "Model", "From this project", [&] { DrawModelRows(context); });
		named("Point Light");
		named("Camera");
		ui_rows::MenuCaption("More");
		group(ICON_FA_CUBE, "Shapes", "Cube, Sphere, Plane", AddGroup::Shapes);
		group(ICON_FA_LIGHTBULB, "Lights", "Point, Spot", AddGroup::Lights);
		group(ICON_FA_IMAGE, "2D", "", AddGroup::TwoD);
		group(ICON_FA_TABLE_CELLS_LARGE, "UI", "", AddGroup::Ui);
		named("Particles");
		named("Sky");
	}
} // namespace aether::editor
