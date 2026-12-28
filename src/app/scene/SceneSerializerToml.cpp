#include "scene/SceneSerializer.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <filesystem>
#include <initializer_list>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <entt/entt.hpp>
#include <toml++/toml.hpp>

#include "utils/BinaryReader.hpp"
#include "utils/BinaryWriter.hpp"

#include "io/FileSystem.hpp"
#include "scene/TagSlots.hpp"
#include "scene/World.hpp"
#include "scene/reflection/Reflection.hpp"
#include "ui/UiComponents.hpp"
#include "utils/Logger.hpp"
#include "utils/TomlParse.hpp"
#include <sstream>

#include "scene/SceneSerializerDetail.hpp"

namespace aether::app::scene
{
	using namespace detail;

	namespace
	{
		const char* SceneKindName(SceneKind kind)
		{
			switch (kind)
			{
				case SceneKind::Scene2D:
					return "2d";
				case SceneKind::Mixed:
					return "mixed";
				case SceneKind::Scene3D:
				default:
					return "3d";
			}
		}

		SceneKind SceneKindFromName(std::string_view name)
		{
			if (name == "2d")
			{
				return SceneKind::Scene2D;
			}
			if (name == "mixed")
			{
				return SceneKind::Mixed;
			}
			return SceneKind::Scene3D;
		}

		void AppendSceneFeature(toml::array& values, SceneFeatureFlags features, SceneFeatureFlags feature, std::string_view name)
		{
			if (HasSceneFeature(features, feature))
			{
				values.push_back(std::string{name});
			}
		}

		toml::array SceneFeaturesToToml(SceneFeatureFlags features)
		{
			toml::array values;
			AppendSceneFeature(values, features, SceneFeatureFlags::Sprites, "sprites");
			AppendSceneFeature(values, features, SceneFeatureFlags::Tilemaps, "tilemaps");
			AppendSceneFeature(values, features, SceneFeatureFlags::Physics2D, "physics_2d");
			AppendSceneFeature(values, features, SceneFeatureFlags::Meshes3D, "meshes_3d");
			AppendSceneFeature(values, features, SceneFeatureFlags::Lighting3D, "lighting_3d");
			AppendSceneFeature(values, features, SceneFeatureFlags::Navigation, "navigation");
			AppendSceneFeature(values, features, SceneFeatureFlags::Physics3D, "physics_3d");
			AppendSceneFeature(values, features, SceneFeatureFlags::AnimeNpr, "anime_npr");
			return values;
		}

		SceneFeatureFlags SceneFeaturesFromToml(const toml::array* values, SceneKind kind)
		{
			if (values == nullptr)
			{
				return DefaultSceneFeatures(kind);
			}

			SceneFeatureFlags features = SceneFeatureFlags::None;
			for (const toml::node& value: *values)
			{
				const std::optional<std::string_view> name = value.value<std::string_view>();
				if (!name.has_value())
				{
					continue;
				}
				if (*name == "sprites")
				{
					features |= SceneFeatureFlags::Sprites;
				}
				else if (*name == "tilemaps")
				{
					features |= SceneFeatureFlags::Tilemaps;
				}
				else if (*name == "physics_2d")
				{
					features |= SceneFeatureFlags::Physics2D;
				}
				else if (*name == "meshes_3d")
				{
					features |= SceneFeatureFlags::Meshes3D;
				}
				else if (*name == "lighting_3d")
				{
					features |= SceneFeatureFlags::Lighting3D;
				}
				else if (*name == "navigation")
				{
					features |= SceneFeatureFlags::Navigation;
				}
				else if (*name == "physics_3d")
				{
					features |= SceneFeatureFlags::Physics3D;
				}
				else if (*name == "anime_npr")
				{
					features |= SceneFeatureFlags::AnimeNpr;
				}
				else
				{
					AE_WARN(LogCategory::App, "Ignoring unknown scene feature '{}'.", *name);
				}
			}
			return features;
		}

		void MigrateSceneFeaturesToV10(toml::table& root)
		{
			toml::table* scene = root["scene"].as_table();
			if (scene == nullptr || scene->contains("features"))
			{
				return;
			}
			const SceneKind kind = SceneKindFromName((*scene)["kind"].value_or(std::string{"3d"}));
			scene->insert("features", SceneFeaturesToToml(DefaultSceneFeatures(kind)));
		}

		// v14 made system activation and editor menus feature driven and added the
		// Physics3D flag. Scenes written earlier never recorded their kind's
		// physics flag, so grant it: physics_3d to 3D/Mixed scenes, physics_2d to
		// 2D scenes (both are now kind defaults).
		void MigratePhysicsFeaturesToV14(toml::table& root)
		{
			toml::table* scene = root["scene"].as_table();
			if (scene == nullptr)
			{
				return;
			}
			const SceneKind kind = SceneKindFromName((*scene)["kind"].value_or(std::string{"3d"}));
			toml::array* features = (*scene)["features"].as_array();
			if (features == nullptr)
			{
				return; // pre-v10 file: the v10 migration inserts kind defaults, which now include the physics flag
			}
			const std::string_view grant = kind == SceneKind::Scene2D ? "physics_2d" : "physics_3d";
			for (const toml::node& value: *features)
			{
				if (value.value<std::string_view>() == grant)
				{
					return;
				}
			}
			features->push_back(std::string{grant});
		}

		// v15 made Tilemaps a Scene2D default feature; grant it to older 2D
		// scenes so their editors show the tile tooling.
		void MigrateTilemapsFeatureToV15(toml::table& root)
		{
			toml::table* scene = root["scene"].as_table();
			if (scene == nullptr)
			{
				return;
			}
			if (SceneKindFromName((*scene)["kind"].value_or(std::string{"3d"})) != SceneKind::Scene2D)
			{
				return;
			}
			toml::array* features = (*scene)["features"].as_array();
			if (features == nullptr)
			{
				return; // pre-v10 file: the v10 migration inserts kind defaults, which now include tilemaps
			}
			for (const toml::node& value: *features)
			{
				if (value.value<std::string_view>() == "tilemaps")
				{
					return;
				}
			}
			features->push_back("tilemaps");
		}

		struct SceneMigration
		{
			int targetVersion;
			void (*apply)(toml::table&);
		};

		constexpr std::array kSceneMigrations{
		        SceneMigration{.targetVersion = 10, .apply = MigrateSceneFeaturesToV10},
		        SceneMigration{.targetVersion = 14, .apply = MigratePhysicsFeaturesToV14},
		        SceneMigration{.targetVersion = 15, .apply = MigrateTilemapsFeatureToV15},
		};

		void ApplySceneMigrations(toml::table& root, int sourceVersion)
		{
			for (const SceneMigration& migration: kSceneMigrations)
			{
				if (sourceVersion < migration.targetVersion)
				{
					migration.apply(root);
				}
			}
		}

		constexpr int kPrefabFormatVersion = 1;
		constexpr int kComponentFormatVersion = 1;

		bool SupportedVersion(const toml::table& table, std::string_view key, int current)
		{
			const auto node = table[key];
			if (!node)
			{
				return true; // Headerless legacy documents and components are v1.
			}
			const auto version = node.value<std::int64_t>();
			return node.is_integer() && version && *version >= 1 && *version <= current;
		}

		bool ValidateEntityComponents(const toml::table& entity)
		{
			for (const auto& [key, node]: entity)
			{
				if (const auto* component = node.as_table())
				{
					if (!SupportedVersion(*component, "schema_version", kComponentFormatVersion))
					{
						return false;
					}
				}
				else if (key == "scripts")
				{
					if (const auto* scripts = node.as_array())
					{
						for (const auto& script: *scripts)
						{
							if (const auto* scriptComponent = script.as_table(); scriptComponent && !SupportedVersion(*scriptComponent, "schema_version", kComponentFormatVersion))
							{
								return false;
							}
						}
					}
				}
			}
			return true;
		}

		bool ValidateEntityArray(const toml::array* entities)
		{
			if (entities)
			{
				for (const auto& node: *entities)
				{
					if (const auto* entity = node.as_table(); entity && !ValidateEntityComponents(*entity))
					{
						return false;
					}
				}
			}
			return true;
		}

		bool ValidateComponentVersions(const toml::table& root)
		{
			if (!ValidateEntityArray(root["entities"].as_array()))
			{
				return false;
			}
			if (const auto* instances = root["prefab_instances"].as_array())
			{
				for (const auto& node: *instances)
				{
					if (const auto* instance = node.as_table())
					{
						if (!ValidateEntityArray((*instance)["added"].as_array()) ||
						    !ValidateEntityArray((*instance)["overrides"].as_array()))
						{
							return false;
						}
					}
				}
			}
			return true;
		}

		bool RewriteAssetValue(toml::table& table, std::string_view key, bool encode)
		{
			auto* value = table[key].as_string();
			if (!value) return true;
			std::string& text = value->get();
			if (encode && text.starts_with("project://"))
				text = io::FileSystem::AssetReference(text);
			if (text.starts_with("uid://") && io::FileSystem::ResolveAssetPath(text).empty())
				return false;
			return true;
		}

		bool RewriteAssetReferences(toml::table& root, bool encode)
		{
			const auto entity = [encode](toml::table& record)
			{
				const auto component = [&](std::string_view name, std::initializer_list<std::string_view> fields)
				{
					if (auto* table = record[name].as_table())
					{
						for (const auto field: fields)
						{
							if (!RewriteAssetValue(*table, field, encode))
							{
								return false;
							}
						}
					}
					return true;
				};
				return component("mesh", {"path"})
				       && component("material", {"asset", "albedo", "normal", "metallic_roughness", "occlusion_tex", "emissive_tex"})
				       && component("physics", {"mesh_source"}) && component("ui_image", {"texture"})
				       && component("sprite", {"texture", "atlas"}) && component("sprite_animator", {"animation"})
				       && component("tile_map", {"tilemap"}) && component("grass", {"surface_mesh", "exclusion_mesh"})
				       && component("particles", {"texture"}) && component("audio_source", {"clipPath", "clippath", "clip_path"})
				       && component("ui_text", {"font"}) && component("ui_button", {"font"}) && component("ui_text_box", {"font"});
			};
			const auto entities = [&entity](toml::array* array)
			{
				if (array)
					for (auto& node: *array)
						if (auto* table = node.as_table(); table && !entity(*table)) return false;
				return true;
			};
			if (!entities(root["entities"].as_array())) return false;
			if (auto* assets = root["assets"].as_array())
				for (auto& node: *assets)
					if (auto* table = node.as_table(); table && !RewriteAssetValue(*table, "path", encode)) return false;
			if (auto* instances = root["prefab_instances"].as_array())
				for (auto& node: *instances)
					if (auto* table = node.as_table(); table &&
					    (!entities((*table)["added"].as_array()) || !entities((*table)["overrides"].as_array()))) return false;
			return true;
		}

		bool RewriteNamedReferences(toml::table& root, bool encode)
		{
			const auto rewrite = [encode](toml::table& entry, std::string_view key, std::string_view directory, std::string_view suffix)
			{
				auto* value = entry[key].as_string();
				if (!value) return true;
				std::string& name = value->get();
				if (encode && name.starts_with("project://"))
					name = io::FileSystem::AssetReference(name);
				else if (encode && !name.empty() && !name.contains("://"))
				{
					const std::string reference = io::FileSystem::AssetReference(std::string(directory) + name + std::string(suffix));
					if (reference.starts_with("uid://")) name = reference;
				}
				if (name.starts_with("uid://") || name.starts_with("project://"))
				{
					const std::string path = io::FileSystem::ResolveAssetPath(name);
					if (!path.starts_with("project://") || !path.ends_with(suffix) || path.size() <= std::string_view("project://").size() + suffix.size()) return false;
				}
				return true;
			};
			for (const auto& [arrayName, key, directory, suffix]: {
			             std::array<std::string_view, 4>{"prefab_instances", "prefab", "project://assets/prefabs/", ".prefab.toml"},
			             std::array<std::string_view, 4>{"includes", "scene", "project://scenes/", ".scene.toml"},
			             std::array<std::string_view, 4>{"stream_regions", "scene", "project://scenes/", ".scene.toml"}})
			{
				if (auto* entries = root[arrayName].as_array())
				{
					for (auto& node: *entries)
					{
						if (auto* entry = node.as_table(); entry && !rewrite(*entry, key, directory, suffix)) return false;
					}
				}
			}
			return true;
		}

		const char* ShapeName(PhysicsShapeType t)
		{
			switch (t)
			{
				case PhysicsShapeType::Sphere:
					return "sphere";
				case PhysicsShapeType::Capsule:
					return "capsule";
				case PhysicsShapeType::Cylinder:
					return "cylinder";
				case PhysicsShapeType::ConvexHull:
					return "convex_hull";
				case PhysicsShapeType::Mesh:
					return "mesh";
				case PhysicsShapeType::Box:
				default:
					return "box";
			}
		}

		PhysicsShapeType ShapeFromName(std::string_view s)
		{
			if (s == "sphere")
			{
				return PhysicsShapeType::Sphere;
			}
			if (s == "capsule")
			{
				return PhysicsShapeType::Capsule;
			}
			if (s == "cylinder")
			{
				return PhysicsShapeType::Cylinder;
			}
			if (s == "convex_hull")
			{
				return PhysicsShapeType::ConvexHull;
			}
			if (s == "mesh")
			{
				return PhysicsShapeType::Mesh;
			}
			return PhysicsShapeType::Box;
		}

		const char* JointTypeName(JointType t)
		{
			switch (t)
			{
				case JointType::Point:
					return "point";
				case JointType::Hinge:
					return "hinge";
				case JointType::Distance:
					return "distance";
				case JointType::Slider:
					return "slider";
				case JointType::SwingTwist:
					return "swing_twist";
				case JointType::Fixed:
				default:
					return "fixed";
			}
		}

		JointType JointTypeFromName(std::string_view s)
		{
			if (s == "point")
			{
				return JointType::Point;
			}
			if (s == "hinge")
			{
				return JointType::Hinge;
			}
			if (s == "distance")
			{
				return JointType::Distance;
			}
			if (s == "slider")
			{
				return JointType::Slider;
			}
			if (s == "swing_twist")
			{
				return JointType::SwingTwist;
			}
			return JointType::Fixed;
		}

		const char* MotionName(PhysicsMotionType t)
		{
			switch (t)
			{
				case PhysicsMotionType::Static:
					return "static";
				case PhysicsMotionType::Kinematic:
					return "kinematic";
				case PhysicsMotionType::Dynamic:
				default:
					return "dynamic";
			}
		}

		PhysicsMotionType MotionFromName(std::string_view s)
		{
			if (s == "static")
			{
				return PhysicsMotionType::Static;
			}
			if (s == "kinematic")
			{
				return PhysicsMotionType::Kinematic;
			}
			return PhysicsMotionType::Dynamic;
		}

		toml::array Vec2ToToml(const glm::vec2& v)
		{
			return toml::array{v.x, v.y};
		}

		toml::array Vec3ToToml(const glm::vec3& v)
		{
			return toml::array{v.x, v.y, v.z};
		}

		toml::array Vec4ToToml(const glm::vec4& v)
		{
			return toml::array{v.x, v.y, v.z, v.w};
		}

		// The scene data model is entirely float32, but glm floats promote to double
		// when inserted into toml, which then serializes them at full double precision
		// (0.30000001192092896 for 0.3f) - visual noise, and a source of churn. Round
		// each float node to the shortest decimal that round-trips to the SAME float32
		// (lossless for float32 storage) and normalize -0.0 to 0.0.
		double CleanFloatForToml(double value)
		{
			const float f = static_cast<float>(value);
			if (f == 0.0f)
			{
				return 0.0; // fold -0.0 into 0.0
			}
			if (!std::isfinite(f))
			{
				return value; // leave inf/nan untouched
			}
			char buffer[32];
			const std::to_chars_result out = std::to_chars(buffer, buffer + sizeof(buffer), f);
			double cleaned = value;
			std::from_chars(buffer, out.ptr, cleaned);
			return cleaned;
		}

		// Walk a built document and clean every floating-point node in place. Integers
		// (guids, sprite ids, sorting layers) are stored as int64 and left alone.
		void CleanFloatsInTree(toml::node& node)
		{
			if (auto* table = node.as_table())
			{
				for (auto&& [key, child]: *table)
				{
					CleanFloatsInTree(child);
				}
			}
			else if (auto* array = node.as_array())
			{
				for (auto&& child: *array)
				{
					CleanFloatsInTree(child);
				}
			}
			else if (auto* dbl = node.as_floating_point())
			{
				dbl->get() = CleanFloatForToml(dbl->get());
			}
		}

		glm::vec2 Vec2FromToml(const toml::node_view<const toml::node>& node, glm::vec2 fallback)
		{
			if (const auto* arr = node.as_array(); arr && arr->size() >= 2)
			{
				return {static_cast<float>((*arr)[0].value_or(0.0)), static_cast<float>((*arr)[1].value_or(0.0))};
			}
			return fallback;
		}

		glm::vec3 Vec3FromToml(const toml::node_view<const toml::node>& node, glm::vec3 fallback)
		{
			if (const auto* arr = node.as_array(); arr && arr->size() >= 3)
			{
				return {static_cast<float>((*arr)[0].value_or(0.0)), static_cast<float>((*arr)[1].value_or(0.0)), static_cast<float>((*arr)[2].value_or(0.0))};
			}
			return fallback;
		}

		glm::vec4 Vec4FromToml(const toml::node_view<const toml::node>& node, glm::vec4 fallback)
		{
			if (const auto* arr = node.as_array(); arr && arr->size() >= 4)
			{
				return {static_cast<float>((*arr)[0].value_or(0.0)), static_cast<float>((*arr)[1].value_or(0.0)), static_cast<float>((*arr)[2].value_or(0.0)), static_cast<float>((*arr)[3].value_or(0.0))};
			}
			return fallback;
		}

		// The two canonical reflected-field <-> TOML converters (defined below): every
		// component<->TOML path drives through these, so a FieldType is mapped in exactly
		// two switches. `fallback` supplies the value when the node is absent/mistyped -
		// the current component value to preserve it, or a default to reset to zero.
		void InsertReflectedFieldValue(toml::table& tbl, const std::string& key, const reflect::FieldDesc& f, const reflect::FieldValue& v);
		reflect::FieldValue ReadReflectedFieldValue(const toml::node_view<const toml::node>& node, const reflect::FieldDesc& f, const reflect::FieldValue& fallback = {});

		toml::table WriteReflectedToToml(std::string_view typeName, const void* comp)
		{
			toml::table tbl;
			const reflect::ComponentType* rt = reflect::FindComponentType(typeName);
			if (rt == nullptr)
			{
				return tbl;
			}
			for (const reflect::FieldDesc& f: rt->fields)
			{
				if (!f.meta.serialize)
				{
					continue;
				}
				const std::string key = f.meta.serializeName.empty() ? f.name : f.meta.serializeName;
				InsertReflectedFieldValue(tbl, key, f, f.get(comp));
			}
			return tbl;
		}

		// `comp` must point at a value pre-initialized to the component's defaults;
		void ReadReflectedFromToml(std::string_view typeName, const toml::table& src, void* comp)
		{
			const reflect::ComponentType* rt = reflect::FindComponentType(typeName);
			if (rt == nullptr)
			{
				return;
			}
			const toml::node_view<const toml::node> view{src};
			for (const reflect::FieldDesc& f: rt->fields)
			{
				const std::string key = f.meta.serializeName.empty() ? f.name : f.meta.serializeName;
				const auto node = view[key];
				if (!node)
				{
					continue;
				}
				// Fall back to the component's current (default) value on a mistyped node.
				f.set(comp, ReadReflectedFieldValue(node, f, f.get(comp)));
			}
		}

		// TOML key a generically-serialized component is stored under: lower-cased
		// display name with spaces as underscores ("Material Pulse" -> "material_pulse"),
		// matching the keys the hand-written serializer used.
		std::string ComponentTomlKey(std::string_view displayName)
		{
			std::string key(displayName);
			for (char& c: key)
			{
				c = (c == ' ') ? '_' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			}
			return key;
		}

		// The on-disk table key for a generically-serialized component: an explicit
		// serializeKey override (e.g. "particles") wins over the name-derived key.
		std::string GenericComponentKey(const reflect::ComponentType& ct)
		{
			return ct.serializeKey.empty() ? ComponentTomlKey(ct.name) : ct.serializeKey;
		}

		// A "flat" List (one element sub-field with an empty name) serializes as a bare
		// array of values (e.g. points = [[x,y], ...]) rather than an array of tables.
		bool IsFlatList(const reflect::FieldDesc& f)
		{
			return f.elementFields.size() == 1 && f.elementFields[0].name.empty();
		}

		// Push a single scalar/vector FieldValue onto a TOML array (flat-list elements).
		void AppendReflectedValue(toml::array& arr, reflect::FieldType type, const reflect::FieldValue& v)
		{
			switch (type)
			{
				case reflect::FieldType::Float:
					arr.push_back(v.num);
					break;
				case reflect::FieldType::Int:
				case reflect::FieldType::UInt:
					arr.push_back(static_cast<std::int64_t>(v.num));
					break;
				case reflect::FieldType::Bool:
					arr.push_back(v.boolean);
					break;
				case reflect::FieldType::Vec2:
					arr.push_back(Vec2ToToml(glm::vec2(v.vec)));
					break;
				case reflect::FieldType::Vec3:
				case reflect::FieldType::Color3:
					arr.push_back(Vec3ToToml(glm::vec3(v.vec)));
					break;
				case reflect::FieldType::Vec4:
				case reflect::FieldType::Color4:
					arr.push_back(Vec4ToToml(v.vec));
					break;
				case reflect::FieldType::String:
					arr.push_back(v.str);
					break;
				case reflect::FieldType::EntityRef:
					arr.push_back(static_cast<std::int64_t>(v.entity));
					break;
				case reflect::FieldType::Enum:
					arr.push_back(static_cast<std::int64_t>(v.enumValue));
					break;
				case reflect::FieldType::List:
					break; // nested lists are not modelled
			}
		}

		// The two canonical reflected-field <-> TOML converters (forward-declared above).
		void InsertReflectedFieldValue(toml::table& tbl, const std::string& key, const reflect::FieldDesc& f, const reflect::FieldValue& v)
		{
			switch (f.type)
			{
				case reflect::FieldType::Float:
					tbl.insert(key, f.meta.isAngleDegrees ? glm::radians(v.num) : v.num);
					break;
				case reflect::FieldType::Int:
				case reflect::FieldType::UInt:
					tbl.insert(key, static_cast<std::int64_t>(v.num));
					break;
				case reflect::FieldType::Bool:
					tbl.insert(key, v.boolean);
					break;
				case reflect::FieldType::Vec2:
					tbl.insert(key, Vec2ToToml(glm::vec2(v.vec)));
					break;
				case reflect::FieldType::Vec3:
				case reflect::FieldType::Color3:
					tbl.insert(key, Vec3ToToml(glm::vec3(v.vec)));
					break;
				case reflect::FieldType::Vec4:
				case reflect::FieldType::Color4:
					tbl.insert(key, Vec4ToToml(v.vec));
					break;
				case reflect::FieldType::Enum:
					tbl.insert(key, f.meta.enumTable != nullptr ? f.meta.enumTable->NameOf(v.enumValue) : std::to_string(v.enumValue));
					break;
				case reflect::FieldType::String:
					tbl.insert(key, v.str);
					break;
				case reflect::FieldType::EntityRef:
					tbl.insert(key, static_cast<std::int64_t>(v.entity));
					break;
				case reflect::FieldType::List:
				{
					// Flat list -> bare array of values; otherwise an array of tables, one
					// per element with its named sub-fields (reusing this same converter).
					toml::array arr;
					const bool flat = IsFlatList(f);
					for (const std::vector<reflect::FieldValue>& row: v.list)
					{
						if (flat && !row.empty())
						{
							AppendReflectedValue(arr, f.elementFields[0].type, row[0]);
							continue;
						}
						toml::table rowTbl;
						for (std::size_t i = 0; i < f.elementFields.size() && i < row.size(); ++i)
						{
							reflect::FieldDesc ef;
							ef.name = f.elementFields[i].name;
							ef.type = f.elementFields[i].type;
							InsertReflectedFieldValue(rowTbl, ef.name, ef, row[i]);
						}
						arr.push_back(std::move(rowTbl));
					}
					tbl.insert(key, std::move(arr));
					break;
				}
			}
		}

		reflect::FieldValue ReadReflectedFieldValue(const toml::node_view<const toml::node>& node, const reflect::FieldDesc& f, const reflect::FieldValue& fallback)
		{
			reflect::FieldValue v;
			v.type = f.type;
			switch (f.type)
			{
				case reflect::FieldType::Float:
					v.num = f.meta.isAngleDegrees ? glm::degrees(node.value_or(glm::radians(fallback.num))) : node.value_or(fallback.num);
					break;
				case reflect::FieldType::Int:
				case reflect::FieldType::UInt:
					v.num = static_cast<double>(node.value_or(static_cast<std::int64_t>(fallback.num)));
					break;
				case reflect::FieldType::Bool:
					v.boolean = node.value_or(fallback.boolean);
					break;
				case reflect::FieldType::Vec2:
					v.vec = glm::vec4(Vec2FromToml(node, glm::vec2(fallback.vec)), 0.0f, 0.0f);
					break;
				case reflect::FieldType::Vec3:
				case reflect::FieldType::Color3:
					v.vec = glm::vec4(Vec3FromToml(node, glm::vec3(fallback.vec)), 0.0f);
					break;
				case reflect::FieldType::Vec4:
				case reflect::FieldType::Color4:
					v.vec = Vec4FromToml(node, fallback.vec);
					break;
				case reflect::FieldType::Enum:
					if (f.meta.enumTable != nullptr)
					{
						v.enumValue = node.is_string() ? f.meta.enumTable->ValueOf(node.value_or(std::string{}), fallback.enumValue) : static_cast<int>(node.value_or(static_cast<std::int64_t>(fallback.enumValue)));
					}
					break;
				case reflect::FieldType::String:
					v.str = node.value_or(fallback.str);
					break;
				case reflect::FieldType::EntityRef:
					v.entity = static_cast<std::uint64_t>(node.value_or(static_cast<std::int64_t>(fallback.entity)));
					break;
				case reflect::FieldType::List:
					if (const auto* arr = node.as_array())
					{
						const bool flat = IsFlatList(f);
						for (const toml::node& elem: *arr)
						{
							if (flat)
							{
								reflect::FieldDesc ef;
								ef.type = f.elementFields[0].type;
								v.list.push_back({ReadReflectedFieldValue(toml::node_view<const toml::node>{elem}, ef)});
								continue;
							}
							const auto* rowTbl = elem.as_table();
							if (rowTbl == nullptr)
							{
								continue;
							}
							const toml::node_view<const toml::node> rowView{*rowTbl};
							std::vector<reflect::FieldValue> row;
							row.reserve(f.elementFields.size());
							for (const reflect::ListElementDesc& ed: f.elementFields)
							{
								reflect::FieldDesc ef;
								ef.name = ed.name;
								ef.type = ed.type;
								row.push_back(ReadReflectedFieldValue(rowView[ed.name], ef));
							}
							v.list.push_back(std::move(row));
						}
					}
					break;
			}
			return v;
		}

		const char* ScriptPropTypeTag(ScriptPropertyValue::Type type)
		{
			switch (type)
			{
				case ScriptPropertyValue::Type::Float:
					return "float";
				case ScriptPropertyValue::Type::Int:
					return "int";
				case ScriptPropertyValue::Type::Bool:
					return "bool";
				case ScriptPropertyValue::Type::Vector3:
					return "vec3";
				case ScriptPropertyValue::Type::String:
					return "string";
				case ScriptPropertyValue::Type::Enum:
					return "enum";
				case ScriptPropertyValue::Type::Entity:
					return "entity";
				case ScriptPropertyValue::Type::Component:
					return "component";
				case ScriptPropertyValue::Type::None:
				default:
					return "none";
			}
		}

		toml::table ScriptPropsToToml(const std::map<std::string, ScriptPropertyValue>& props, const std::map<std::string, std::uint64_t>& nodeRefs)
		{
			toml::table out;
			for (const auto& [name, value]: props)
			{
				toml::table entry;
				entry.insert("t", ScriptPropTypeTag(value.type));
				switch (value.type)
				{
					case ScriptPropertyValue::Type::Float:
						entry.insert("v", static_cast<double>(value.f4[0]));
						break;
					case ScriptPropertyValue::Type::Int:
					case ScriptPropertyValue::Type::Enum:
					case ScriptPropertyValue::Type::Entity:
						entry.insert("v", static_cast<std::int64_t>(value.i64));
						break;
					case ScriptPropertyValue::Type::Component:
						// c = required component's catalog name (self-describing so the
						entry.insert("v", static_cast<std::int64_t>(value.i64));
						entry.insert("c", value.str);
						break;
					case ScriptPropertyValue::Type::Bool:
						entry.insert("v", value.i64 != 0);
						break;
					case ScriptPropertyValue::Type::Vector3:
						entry.insert("v", toml::array{value.f4[0], value.f4[1], value.f4[2]});
						break;
					case ScriptPropertyValue::Type::String:
						entry.insert("v", value.str);
						break;
					case ScriptPropertyValue::Type::None:
					default:
						break;
				}
				if (const auto ref = nodeRefs.find(name); ref != nodeRefs.end() && (value.type == ScriptPropertyValue::Type::Entity || value.type == ScriptPropertyValue::Type::Component))
				{
					// Target outside this record set (see ScriptRecord::nodeRefs): v stays -1.
					entry.insert_or_assign("v", std::int64_t{-1});
					entry.insert("v_node", static_cast<std::int64_t>(ref->second));
				}
				out.insert(name, std::move(entry));
			}
			return out;
		}

		std::map<std::string, ScriptPropertyValue> ScriptPropsFromToml(const toml::table& tbl, std::vector<std::pair<std::string, std::uint64_t>>* pendingNodeRefs = nullptr)
		{
			std::map<std::string, ScriptPropertyValue> out;
			for (const auto& [key, node]: tbl)
			{
				const auto* entry = node.as_table();
				if (entry == nullptr)
				{
					continue;
				}
				const std::string tag = (*entry)["t"].value_or(std::string{});
				const auto value = (*entry)["v"];
				ScriptPropertyValue pv;
				if (tag == "float")
				{
					pv.type = ScriptPropertyValue::Type::Float;
					pv.f4[0] = static_cast<float>(value.value_or(0.0));
				}
				else if (tag == "int" || tag == "enum")
				{
					pv.type = tag == "enum" ? ScriptPropertyValue::Type::Enum : ScriptPropertyValue::Type::Int;
					pv.i64 = value.value_or(std::int64_t{0});
				}
				else if (tag == "entity" || tag == "component")
				{
					pv.type = tag == "entity" ? ScriptPropertyValue::Type::Entity : ScriptPropertyValue::Type::Component;
					pv.i64 = value.value_or(std::int64_t{0});
					if (tag == "component")
					{
						pv.str = (*entry)["c"].value_or(std::string{});
					}
					// `v` above is a positional index into the scene's entity array - the whole
					// bug this pairing fixes, since it goes stale the moment an out-of-band edit
					// inserts/removes/reorders entities. `v_node` is the referenced entity's
					// stable `node` id, written alongside `v` since the fix landed (see
					// AttachScriptPropertyNodeRefs); collect it here and let the caller re-derive
					// the correct index once every entity's own node id is known (that full list
					// isn't available mid-parse of a single entity - see BuildSceneFromToml).
					const auto nodeRef = (*entry)["v_node"].value<std::int64_t>();
					const bool hasNodeRef = nodeRef.has_value() && *nodeRef != 0;
					if (pv.i64 == 0 && !hasNodeRef)
					{
						// Legacy ambiguity: a file saved before this fix used v==0 for BOTH "no
						// reference assigned" and a genuine reference that happened to resolve to
						// array index 0 - the two are indistinguishable in that format. Treat it
						// as unset: an interactable with an unset input is visibly, inertly
						// broken, which is the correct tie-break over silently binding to
						// whatever is first in the scene (ScriptPropsFromSceneRefs already treats
						// any negative i64 as unresolved). A fresh capture never reaches this
						// branch - ScriptPropsToSceneRefs now encodes "unset" as -1, not 0 - so
						// this only fires for pre-fix files, and one resave migrates them for
						// good.
						pv.i64 = -1;
					}
					else if (pendingNodeRefs != nullptr && hasNodeRef)
					{
						pendingNodeRefs->push_back({std::string(key.str()), static_cast<std::uint64_t>(*nodeRef)});
					}
				}
				else if (tag == "bool")
				{
					pv.type = ScriptPropertyValue::Type::Bool;
					pv.i64 = value.value_or(false) ? 1 : 0;
				}
				else if (tag == "vec3")
				{
					pv.type = ScriptPropertyValue::Type::Vector3;
					const glm::vec3 v = Vec3FromToml(value, glm::vec3(0.0f));
					pv.f4[0] = v.x;
					pv.f4[1] = v.y;
					pv.f4[2] = v.z;
				}
				else if (tag == "string")
				{
					pv.type = ScriptPropertyValue::Type::String;
					pv.str = value.value_or(std::string{});
				}
				else
				{
					continue;
				}
				out.emplace(std::string(key.str()), std::move(pv));
			}
			return out;
		}

		// Also stamp each Entity/Component-typed script property with the referenced entity's
		// stable node id (mirrors parent/parent_node below): the positional `v` index captured
		// above stays for legacy readers, but a fresh load prefers `v_node`, so hand-editing
		// entity order/membership in the .toml can no longer silently rewire a script's
		// Entity/Component-typed field to a different entity. `entities` is the just-captured,
		// already node-id-stamped scene entity list, so `entities[v].nodeId` is always current.
		void AttachScriptPropertyNodeRefs(toml::table& entityTable, const std::vector<EntityRecord>& entities)
		{
			auto* scripts = entityTable["scripts"].as_array();
			if (scripts == nullptr)
			{
				return;
			}
			for (toml::node& scriptNode: *scripts)
			{
				auto* scriptTable = scriptNode.as_table();
				if (scriptTable == nullptr)
				{
					continue;
				}
				auto* props = (*scriptTable)["properties"].as_table();
				if (props == nullptr)
				{
					continue;
				}
				for (auto&& [_, propNode]: *props)
				{
					auto* propTable = propNode.as_table();
					if (propTable == nullptr)
					{
						continue;
					}
					const std::string tag = (*propTable)["t"].value_or(std::string{});
					if (tag != "entity" && tag != "component")
					{
						continue;
					}
					const auto index = (*propTable)["v"].value<std::int64_t>();
					// Node ids are guaranteed non-zero (GenerateSceneNodeId never returns 0), so
					// stamping one for index 0 is exactly as truthful as for any other index -
					// this is what lets a real reference to the scene's first entity survive an
					// entity inserted ahead of it, the same as every other index. This is only
					// reachable for a genuine reference now: ScriptPropsToSceneRefs encodes
					// "unset" as -1, not 0 (see SceneSerializerDetail.hpp), so index 0 here can
					// no longer mean "no reference assigned" for anything captured after that
					// fix landed.
					if (!index.has_value() || *index < 0 || static_cast<std::size_t>(*index) >= entities.size())
					{
						continue;
					}
					const std::uint64_t nodeId = entities[static_cast<std::size_t>(*index)].nodeId;
					if (nodeId != 0)
					{
						propTable->insert("v_node", static_cast<std::int64_t>(nodeId));
					}
				}
			}
		}

	} // namespace

	toml::table BuildSceneToml(const SceneDescription& scene, bool includeSceneHeader = true)
	{
		toml::table root;
		// Prefabs are fragments, not scenes: they carry no [scene] header (kind /
		// features / version), matching the hand-authored convention. Writing one would
		// stamp a header-less prefab as kind='3d' with 3D features on any re-serialize.
		if (includeSceneHeader)
		{
			toml::table header;
			header.insert("version", kSceneFormatVersion);
			header.insert("name", scene.name);
			header.insert("kind", SceneKindName(scene.kind));
			header.insert("features", SceneFeaturesToToml(scene.features));
			root.insert("scene", std::move(header));
		}
		else
		{
			toml::table header;
			header.insert("version", kPrefabFormatVersion);
			root.insert("prefab", std::move(header));
		}

		if (scene.environment)
		{
			const EnvironmentRecord& env = *scene.environment;
			toml::table e;
			e.insert("ambient", Vec3ToToml(env.ambient));
			e.insert("sun_direction", Vec3ToToml(env.sunDirection));
			e.insert("sun_intensity", env.sunIntensity);
			e.insert("sun_color", Vec3ToToml(env.sunColor));
			e.insert("sky_horizon", Vec3ToToml(env.skyHorizon));
			e.insert("sky_zenith", Vec3ToToml(env.skyZenith));
			e.insert("sky_void", Vec3ToToml(env.skyVoid));
			// Only written when there is cloud. Emitting the defaults into every scene would
			// rewrite every existing file on its next save for no change in meaning - which is
			// exactly what SceneRoundTripTests guards against.
			if (env.cloudCoverage > 0.0f)
			{
				e.insert("cloud_coverage", env.cloudCoverage);
				e.insert("cloud_speed", env.cloudSpeed);
			}
			// Object lights only when they differ from the do-nothing default (a full
			// ambient and no directionals), for the same rewrite-avoidance reason as cloud.
			if (env.objectAmbient != glm::vec3(1.0f) || env.objectLight0Color != glm::vec3(0.0f))
			{
				e.insert("object_ambient", Vec3ToToml(env.objectAmbient));
				e.insert("object_light0_direction", Vec3ToToml(env.objectLight0Direction));
				e.insert("object_light0_color", Vec3ToToml(env.objectLight0Color));
				e.insert("object_light1_direction", Vec3ToToml(env.objectLight1Direction));
				e.insert("object_light1_color", Vec3ToToml(env.objectLight1Color));
			}
			root.insert("environment", std::move(e));
		}

		// file that was never applied; fresh captures serialize per-entity.
		if (!scene.lights.empty())
		{
			toml::array lights;
			for (const LightRecord& light: scene.lights)
			{
				toml::table l;
				l.insert("type", light.isSpot ? "spot" : "point");
				l.insert("position", Vec3ToToml(light.position));
				l.insert("radius", light.radius);
				l.insert("color", Vec3ToToml(light.color));
				l.insert("intensity", light.intensity);
				l.insert("shadow", light.castsShadow);
				if (light.isSpot)
				{
					l.insert("direction", Vec3ToToml(light.direction));
					l.insert("inner_rad", light.innerAngleRad);
					l.insert("outer_rad", light.outerAngleRad);
				}
				lights.push_back(std::move(l));
			}
			root.insert("lights", std::move(lights));
		}

		const auto buildEntityTable = [](const EntityRecord& rec) -> toml::table
		{
			toml::table t;
			t.insert("name", rec.name);
			if (rec.guid != 0)
			{
				t.insert("guid", static_cast<std::int64_t>(rec.guid));
			}
			// Stable scene-node id (top-level scene entities only; prefab added-entities leave nodeId 0).
			if (rec.nodeId != 0)
			{
				t.insert("node", static_cast<std::int64_t>(rec.nodeId));
			}
			if (rec.sourceNodeId != 0)
			{
				t.insert("source_node", static_cast<std::int64_t>(rec.sourceNodeId));
			}
			if (!rec.tags.empty())
			{
				toml::array tags;
				for (const auto& tag: rec.tags)
				{
					tags.push_back(tag);
				}
				t.insert("tags", std::move(tags));
			}
			if (rec.disabled)
			{
				t.insert("disabled", true);
			}
			if (rec.sprite)
			{
				toml::table sprite = WriteReflectedToToml("Sprite Renderer", &*rec.sprite);
				if (rec.sprite->spriteId.IsValid())
				{
					sprite.insert("sprite_id", static_cast<std::int64_t>(rec.sprite->spriteId.value));
				}
				t.insert("sprite", std::move(sprite));
			}
			if (rec.spriteAnimator)
			{
				t.insert("sprite_animator", WriteReflectedToToml("Sprite Animator", &*rec.spriteAnimator));
			}
			if (rec.meshRenderer)
			{
				t.insert("mesh_renderer", true);
				if (!rec.meshRendererVisible)
				{
					t.insert("mesh_renderer_visible", false);
				}
				if (!rec.meshRendererCastShadows)
				{
					t.insert("mesh_renderer_cast_shadows", false);
				}
			}
			t.insert("parent", rec.parentIndex);
			if (rec.hasTransform)
			{
				t.insert("position", Vec3ToToml(rec.position));
				t.insert("euler", Vec3ToToml(rec.eulerDeg));
				t.insert("scale", Vec3ToToml(rec.scale));
			}
			if (rec.mesh)
			{
				toml::table m;
				m.insert("kind", rec.mesh->kind == MeshSourceComponent::Kind::Model ? "model" : "primitive");
				m.insert("path", rec.mesh->path);
				m.insert("index", static_cast<std::int64_t>(rec.mesh->primitiveIndex));
				if (!rec.mesh->primitiveKey.empty()) m.insert("primitive_key", rec.mesh->primitiveKey);
				t.insert("mesh", std::move(m));
			}
			if (rec.material)
			{
				const MaterialAsset& a = rec.material->asset;
				toml::table m;
				// A linked material writes its asset path and NOTHING it has not overridden.
				// Every key omitted here is re-read from the asset on load, which is what
				// lets one edit to the asset reach every entity that references it.
				const bool linked = !rec.material->assetPath.empty();
				const auto wants = [&](const char* key)
				{
					return !linked || std::ranges::find(rec.material->overrides, key) != rec.material->overrides.end();
				};
				if (linked)
				{
					m.insert("asset", rec.material->assetPath);
				}
				if (wants("base_color"))
				{
					m.insert("base_color", Vec4ToToml(a.baseColorFactor));
				}
				if (wants("metallic"))
				{
					m.insert("metallic", a.metallicFactor);
				}
				if (wants("roughness"))
				{
					m.insert("roughness", a.roughnessFactor);
				}
				if (wants("occlusion"))
				{
					m.insert("occlusion", a.occlusionStrength);
				}
				if (wants("alpha_cutoff"))
				{
					m.insert("alpha_cutoff", a.alphaCutoff);
				}
				if (wants("emissive"))
				{
					m.insert("emissive", Vec3ToToml(a.emissiveFactor));
				}
				if (wants("double_sided"))
				{
					m.insert("double_sided", a.doubleSided);
				}
				if (wants("alpha_blend"))
				{
					m.insert("alpha_blend", a.alphaBlend);
				}
				if (wants("alpha_mask"))
				{
					m.insert("alpha_mask", a.alphaMask);
				}
				if (wants("vertex_color"))
				{
					m.insert("vertex_color", a.modulateVertexColor);
				}
				if (wants("receive_shadows"))
				{
					m.insert("receive_shadows", a.receiveShadows);
				}
				// The lighting flags, written only when set so ordinary sun-lit materials' captured
				// tables stay byte-identical (the same rule as uv_scroll below). Dropped, every
				// baked entity's material loads as plain sun-lit PBR: a prefab bake of a level whose
				// models carry PS2 lighting (object_lit props - crates, wumpa, gems - prelit
				// scenery, the sky dome, foliage cards, additive water, god rays) then lights differently
				// from the same level built from JSON at play.
				if (wants("baked_lighting") && a.bakedLighting)
				{
					m.insert("baked_lighting", true);
				}
				if (wants("object_lit") && a.objectLit)
				{
					m.insert("object_lit", true);
				}
				if (wants("foliage") && a.foliage)
				{
					m.insert("foliage", true);
				}
				if (wants("sky") && a.sky)
				{
					m.insert("sky", true);
				}
				if (wants("light_shaft") && a.lightShaft)
				{
					m.insert("light_shaft", true);
				}
				if (wants("gem") && a.gem)
				{
					m.insert("gem", true);
				}
				if (wants("sheen") && a.sheen)
				{
					m.insert("sheen", true);
				}
				if (wants("water") && a.water)
				{
					m.insert("water", true);
				}
				if (wants("character") && a.character)
				{
					m.insert("character", true);
				}
				if (wants("additive_blend") && a.additiveBlend)
				{
					m.insert("additive_blend", true);
				}
				// Written only when it scrolls, so every static material's captured table stays
				// byte-identical (the same rule as the .material asset format's uvscroll key).
				// Dropped, a baked sea/waterfall loads with scroll 0 and never animates.
				if (wants("uv_scroll") && a.uvScroll != glm::vec2(0.0f))
				{
					m.insert("uv_scroll", Vec2ToToml(a.uvScroll));
				}
				if (wants("distance_fade") && a.distanceFade != glm::vec2(0.0f))
				{
					m.insert("distance_fade", Vec2ToToml(a.distanceFade));
				}
				if (wants("anime") && a.anime.has_value())
				{
					const AnimeMaterialSettings& anime = *a.anime;
					toml::table table;
					table.insert("role", ToString(anime.role));
					table.insert("shadow_threshold", anime.shadowThreshold);
					table.insert("shadow_threshold2", anime.shadowThreshold2);
					table.insert("shadow_softness", anime.shadowSoftness);
					table.insert("shadow_color", Vec3ToToml(anime.shadowColor));
					table.insert("outline_color", Vec3ToToml(anime.outlineColor));
					table.insert("outline_width", anime.outlineWidthPixels);
					table.insert("rim_color", Vec3ToToml(anime.rimColor));
					table.insert("rim_intensity", anime.rimIntensity);
					table.insert("rim_power", anime.rimPower);
					table.insert("normal_strength", anime.normalStrength);
					table.insert("face_shadow", anime.faceShadow);
					table.insert("face_shadow_strength", anime.faceShadowStrength);
					m.insert("anime", std::move(table));
				}
				const auto tex = [&m, &wants](const char* key, const std::string& path)
				{
					if (!path.empty() && wants(key))
					{
						m.insert(key, path);
					}
				};
				tex("albedo", rec.material->albedoPath);
				tex("normal", rec.material->normalPath);
				tex("metallic_roughness", rec.material->metallicRoughnessPath);
				tex("occlusion_tex", rec.material->occlusionPath);
				tex("emissive_tex", rec.material->emissivePath);
				t.insert("material", std::move(m));
			}
			if (rec.skinned)
			{
				toml::table s;
				s.insert("clip", static_cast<std::int64_t>(rec.skinned->clipIndex));
				s.insert("time", rec.skinned->animTime);
				s.insert("speed", rec.skinned->playbackSpeed);
				s.insert("looping", rec.skinned->looping);
				t.insert("skinned", std::move(s));
			}
			if (rec.physics)
			{
				toml::table p;
				p.insert("shape", ShapeName(rec.physics->shapeType));
				p.insert("motion", MotionName(rec.physics->motionType));
				p.insert("half_extents", Vec3ToToml(rec.physics->halfExtents));
				p.insert("radius", rec.physics->radius);
				p.insert("half_height", rec.physics->halfHeight);
				p.insert("center", Vec3ToToml(rec.physics->center));
				p.insert("friction", rec.physics->friction);
				p.insert("restitution", rec.physics->restitution);
				p.insert("mass", rec.physics->mass);
				p.insert("linear_damping", rec.physics->linearDamping);
				p.insert("angular_damping", rec.physics->angularDamping);
				p.insert("gravity_factor", rec.physics->gravityFactor);
				p.insert("max_linear_vel", rec.physics->maxLinearVelocity);
				p.insert("max_angular_vel", rec.physics->maxAngularVelocity);
				p.insert("sensor", rec.physics->isSensor);
				p.insert("ccd", rec.physics->continuousCollision);
				p.insert("allow_sleeping", rec.physics->allowSleeping);
				// Only when it differs from the default. A key written unconditionally would
				// rewrite every shipped scene the first time it was re-saved, which is what
				// the round-trip test guards against.
				if (!rec.physics->startActive)
				{
					p.insert("start_active", rec.physics->startActive);
				}
				p.insert("lock_position", Vec3ToToml(glm::vec3(rec.physics->lockPosition.x ? 1.0f : 0.0f, rec.physics->lockPosition.y ? 1.0f : 0.0f, rec.physics->lockPosition.z ? 1.0f : 0.0f)));
				p.insert("lock_rotation", Vec3ToToml(glm::vec3(rec.physics->lockRotation.x ? 1.0f : 0.0f, rec.physics->lockRotation.y ? 1.0f : 0.0f, rec.physics->lockRotation.z ? 1.0f : 0.0f)));
				// Only for convex_hull/mesh shapes - an unconditional write would rewrite
				// every shipped scene's physics table with an empty key the first time it
				// was re-saved, which is what the round-trip test guards against.
				if (!rec.physics->meshSource.empty())
				{
					p.insert("mesh_source", rec.physics->meshSource);
				}
				t.insert("physics", std::move(p));
			}
			if (rec.joint)
			{
				toml::table j;
				j.insert("type", JointTypeName(rec.joint->type));
				j.insert("target", static_cast<std::int64_t>(rec.joint->targetIndex));
				j.insert("anchor", Vec3ToToml(rec.joint->anchor));
				j.insert("axis", Vec3ToToml(rec.joint->axis));
				j.insert("min_limit", rec.joint->minLimit);
				j.insert("max_limit", rec.joint->maxLimit);
				j.insert("distance", rec.joint->distance);
				j.insert("swing_limit", rec.joint->swingLimit);
				j.insert("collide_connected", rec.joint->collideConnected);
				t.insert("joint", std::move(j));
			}
			if (rec.joint2D)
			{
				toml::table j = WriteReflectedToToml("Joint 2D", &*rec.joint2D);
				// Reflection writes 'target' as a raw entity id, which does not
				// survive a cold load; overwrite with the scene-local index.
				j.insert_or_assign("target", static_cast<std::int64_t>(rec.joint2DTargetIndex));
				t.insert("joint_2d", std::move(j));
			}
			if (rec.uiImage)
			{
				toml::table im;
				im.insert("color", Vec4ToToml(rec.uiImage->color));
				im.insert("corner_radius", rec.uiImage->cornerRadius);
				im.insert("pixel_art", rec.uiImage->pixelArt);
				if (!rec.uiImage->texturePath.empty())
				{
					im.insert("texture", rec.uiImage->texturePath);
				}
				t.insert("ui_image", std::move(im));
			}
			if (rec.effect)
			{
				toml::table f;
				f.insert("name", rec.effect->name);
				f.insert("tint", Vec4ToToml(rec.effect->params.tint));
				f.insert("speed", rec.effect->params.speed);
				f.insert("scale", rec.effect->params.scale);
				f.insert("intensity", rec.effect->params.intensity);
				t.insert("effect", std::move(f));
			}
			// Generically-serialized pure-data components (ComponentType::genericSerialize).
			for (const GenericComponent& generic: rec.reflected)
			{
				const reflect::ComponentType* ct = reflect::FindComponentType(generic.type);
				if (ct == nullptr)
				{
					continue;
				}
				toml::table gtbl;
				for (const auto& [fieldName, value]: generic.fields)
				{
					const reflect::FieldDesc* f = ct->FindField(fieldName);
					if (f == nullptr || !f->meta.serialize)
					{
						continue;
					}
					InsertReflectedFieldValue(gtbl, f->meta.serializeName.empty() ? f->name : f->meta.serializeName, *f, value);
				}
				t.insert(GenericComponentKey(*ct), std::move(gtbl));
			}
			if (rec.camera)
			{
				toml::table c = WriteReflectedToToml("Camera", &*rec.camera);
				// gradient_stops is written by WriteReflectedToToml (a reflected List field);
				// only the non-reflected main-camera flag needs an explicit key.
				c.insert("main", rec.mainCamera);
				t.insert("camera", std::move(c));
			}
			if (!rec.scripts.empty())
			{
				toml::array scripts;
				for (const ScriptRecord& script: rec.scripts)
				{
					toml::table s;
					s.insert("type", script.type);
					if (!script.properties.empty())
					{
						s.insert("properties", ScriptPropsToToml(script.properties, script.nodeRefs));
					}
					scripts.push_back(std::move(s));
				}
				t.insert("scripts", std::move(scripts));
			}
			// Script/tool-gun-created constraints (Physics.CreateWeld/CreateRope) -
			// targetIndex is scene-local, same convention as JointRecord::targetIndex.
			// Without this block a welded contraption silently saved unwelded: capture
			// filled EntityRecord::scriptJoints but nothing wrote it to disk.
			if (!rec.scriptJoints.empty())
			{
				toml::array joints;
				for (const ScriptJointRecord& joint: rec.scriptJoints)
				{
					toml::table j;
					j.insert("type", JointTypeName(joint.type));
					j.insert("target", static_cast<std::int64_t>(joint.targetIndex));
					j.insert("anchor", Vec3ToToml(joint.anchor));
					j.insert("axis", Vec3ToToml(joint.axis));
					j.insert("min_limit", joint.minLimit);
					j.insert("max_limit", joint.maxLimit);
					j.insert("distance", joint.distance);
					j.insert("swing_limit", joint.swingLimit);
					j.insert("collide_connected", joint.collideConnected);
					joints.push_back(std::move(j));
				}
				t.insert("script_joints", std::move(joints));
			}
			for (auto& [key, node]: t)
			{
				if (auto* component = node.as_table())
				{
					component->insert_or_assign("schema_version", kComponentFormatVersion);
				}
				else if (key == "scripts")
				{
					if (auto* scripts = node.as_array())
					{
						for (auto& script: *scripts)
						{
							if (auto* scriptComponent = script.as_table())
							{
								scriptComponent->insert_or_assign("schema_version", kComponentFormatVersion);
							}
						}
					}
				}
			}
			return t;
		};

		toml::array entities;
		for (const EntityRecord& rec: scene.entities)
		{
			toml::table t = buildEntityTable(rec);
			AttachScriptPropertyNodeRefs(t, scene.entities);
			// Also reference the parent by its stable node id, so hand-editing entity order or
			// membership in the .toml can't corrupt parenting; the positional `parent` stays as a
			// legacy fallback for scenes saved before node ids existed.
			if (rec.parentIndex >= 0 && static_cast<std::size_t>(rec.parentIndex) < scene.entities.size())
			{
				const std::uint64_t parentNode = scene.entities[static_cast<std::size_t>(rec.parentIndex)].nodeId;
				if (parentNode != 0)
				{
					t.insert("parent_node", static_cast<std::int64_t>(parentNode));
				}
			}
			entities.push_back(std::move(t));
		}
		root.insert("entities", std::move(entities));

		if (!scene.assetManifest.empty())
		{
			toml::array assets;
			for (const AssetManifestEntry& a: scene.assetManifest)
			{
				toml::table at;
				at.insert("id", a.id);
				at.insert("type", a.type);
				at.insert("path", a.path);
				if (a.subIndex >= 0)
				{
					at.insert("sub", a.subIndex);
				}
				if (a.builtin)
				{
					at.insert("builtin", true);
				}
				assets.push_back(std::move(at));
			}
			root.insert("assets", std::move(assets));
		}

		if (!scene.prefabInstances.empty())
		{
			toml::array instances;
			for (const PrefabInstanceRecord& pi: scene.prefabInstances)
			{
				toml::table it;
				it.insert("prefab", pi.prefabPath);
				if (!pi.name.empty())
				{
					it.insert("name", pi.name);
				}
				if (pi.node != 0)
				{
					it.insert("node", static_cast<std::int64_t>(pi.node));
				}
				it.insert("position", Vec3ToToml(pi.position));
				it.insert("euler", Vec3ToToml(pi.eulerDeg));
				it.insert("scale", Vec3ToToml(pi.scale));
				if (!pi.overrides.empty())
				{
					toml::array ovs;
					for (const PrefabEntityOverride& ov: pi.overrides)
					{
						toml::table ot;
						if (!ov.partialToml.empty())
						{
							auto parsed = ParseTomlDocument(ov.partialToml);
							if (parsed)
							{
								ot = std::move(*parsed);
							}
							else
							{
								AE_WARN(LogCategory::App, "Prefab override serialize error: {}", parsed.error().message);
							}
						}
						ot.insert_or_assign("guid", static_cast<std::int64_t>(ov.guid));
						ovs.push_back(std::move(ot));
					}
					it.insert("overrides", std::move(ovs));
				}
				if (!pi.removedGuids.empty())
				{
					toml::array rem;
					for (const std::uint64_t g: pi.removedGuids)
					{
						rem.push_back(static_cast<std::int64_t>(g));
					}
					it.insert("removed", std::move(rem));
				}
				if (!pi.addedEntities.empty())
				{
					toml::array added;
					for (const EntityRecord& r: pi.addedEntities)
					{
						added.push_back(buildEntityTable(r));
					}
					it.insert("added", std::move(added));
				}
				instances.push_back(std::move(it));
			}
			root.insert("prefab_instances", std::move(instances));
		}

		if (!scene.includes.empty())
		{
			toml::array includes;
			for (const std::string& name: scene.includes)
			{
				toml::table inc;
				inc.insert("scene", name);
				includes.push_back(std::move(inc));
			}
			root.insert("includes", std::move(includes));
		}

		if (includeSceneHeader && !scene.streamingRegions.empty())
		{
			toml::array regions;
			for (const streaming::Region& region: scene.streamingRegions)
			{
				toml::table entry;
				entry.insert("id", region.id);
				entry.insert("scene", region.scene);
				entry.insert("bounds_min", Vec3ToToml(region.boundsMin));
				entry.insert("bounds_max", Vec3ToToml(region.boundsMax));
				entry.insert("unload_margin", region.unloadMargin);
				entry.insert("priority", static_cast<std::int64_t>(region.priority));
				entry.insert("always_loaded", region.alwaysLoaded);
				regions.push_back(std::move(entry));
			}
			root.insert("stream_regions", std::move(regions));
		}

		// Normalize every float to its shortest float32 representation so both the TOML
		// text and the cooked binary (both built from this tree) are clean and stable.
		RewriteAssetReferences(root, true);
		RewriteNamedReferences(root, true);
		CleanFloatsInTree(root);
		return root;
	}

	namespace
	{
		std::string StringifyTree(const toml::table& tree)
		{
			std::ostringstream out;
			out << "# AetherCore scene - generated by the debug editor\n" << tree << "\n";
			return out.str();
		}
	} // namespace

	std::string WriteToml(const SceneDescription& scene, bool includeSceneHeader)
	{
		return StringifyTree(BuildSceneToml(scene, includeSceneHeader));
	}

	// Build a SceneDescription from an already-parsed TOML document (shared by the
	// text parser and the binary reader, which decodes the same document tree).
	std::optional<SceneDescription> BuildSceneFromToml(toml::table root)
	{
		if ((root.contains("scene") && (!root["scene"].is_table() || !SupportedVersion(*root["scene"].as_table(), "version", kSceneFormatVersion))) ||
		    (root.contains("prefab") && (!root["prefab"].is_table() || !SupportedVersion(*root["prefab"].as_table(), "version", kPrefabFormatVersion))) ||
		    !ValidateComponentVersions(root))
		{
			AE_WARN(LogCategory::App, "Unsupported or malformed scene, prefab or component schema version");
			return std::nullopt;
		}
		if (!RewriteNamedReferences(root, false) || !RewriteAssetReferences(root, false))
		{
			AE_WARN(LogCategory::App, "Scene references an unresolved asset UID");
			return std::nullopt;
		}
		const int sourceVersion = static_cast<int>(root["scene"]["version"].value_or(std::int64_t{1}));
		ApplySceneMigrations(root, sourceVersion);

		SceneDescription scene;
		scene.name = root["scene"]["name"].value_or(std::string{});
		scene.version = sourceVersion;
		scene.kind = SceneKindFromName(root["scene"]["kind"].value_or(std::string{"3d"}));
		scene.features = SceneFeaturesFromToml(root["scene"]["features"].as_array(), scene.kind);
		// Only nudge for real, named scene files. Prefabs and in-memory snapshots are
		// nameless and get instantiated constantly at runtime, so warning on those
		// just floods the log (and their older format is migrated on load anyway).
		if (scene.version < kSceneFormatVersion && !scene.name.empty())
		{
			AE_WARN(LogCategory::App,
			        "Scene file '{}' is format v{} (current v{}): records added since it was written are absent (v2 added behaviors + lights/environment; v3 made lights entities - legacy [[lights]] migrate on load). Re-save from the editor to "
			        "upgrade (v10 added persistent scene feature flags with kind-aware defaults).",
			        scene.name,
			        scene.version,
			        kSceneFormatVersion);
		}

		if (const auto* e = root["environment"].as_table())
		{
			const toml::node_view<const toml::node> ev{*e};
			EnvironmentRecord env;
			env.ambient = Vec3FromToml(ev["ambient"], env.ambient);
			env.sunDirection = Vec3FromToml(ev["sun_direction"], env.sunDirection);
			env.sunIntensity = static_cast<float>(ev["sun_intensity"].value_or(1.0));
			env.sunColor = Vec3FromToml(ev["sun_color"], env.sunColor);
			env.skyHorizon = Vec3FromToml(ev["sky_horizon"], env.skyHorizon);
			env.skyZenith = Vec3FromToml(ev["sky_zenith"], env.skyZenith);
			env.skyVoid = Vec3FromToml(ev["sky_void"], env.skyVoid);
			env.cloudCoverage = static_cast<float>(ev["cloud_coverage"].value_or(0.0));
			env.cloudSpeed = static_cast<float>(ev["cloud_speed"].value_or(0.02));
			env.objectAmbient = Vec3FromToml(ev["object_ambient"], env.objectAmbient);
			env.objectLight0Direction = Vec3FromToml(ev["object_light0_direction"], env.objectLight0Direction);
			env.objectLight0Color = Vec3FromToml(ev["object_light0_color"], env.objectLight0Color);
			env.objectLight1Direction = Vec3FromToml(ev["object_light1_direction"], env.objectLight1Direction);
			env.objectLight1Color = Vec3FromToml(ev["object_light1_color"], env.objectLight1Color);
			scene.environment = env;
		}

		if (const auto* lights = root["lights"].as_array())
		{
			for (const auto& node: *lights)
			{
				const auto* l = node.as_table();
				if (l == nullptr)
				{
					continue;
				}
				const toml::node_view<const toml::node> lv{*l};
				LightRecord light;
				light.isSpot = lv["type"].value_or(std::string{"point"}) == "spot";
				light.position = Vec3FromToml(lv["position"], light.position);
				light.radius = static_cast<float>(lv["radius"].value_or(1.0));
				light.color = Vec3FromToml(lv["color"], light.color);
				light.intensity = static_cast<float>(lv["intensity"].value_or(1.0));
				light.castsShadow = lv["shadow"].value_or(false);
				light.direction = Vec3FromToml(lv["direction"], light.direction);
				light.innerAngleRad = static_cast<float>(lv["inner_rad"].value_or(0.35));
				light.outerAngleRad = static_cast<float>(lv["outer_rad"].value_or(0.60));
				scene.lights.push_back(light);
			}
		}

		if (const auto* assets = root["assets"].as_array())
		{
			for (const auto& node: *assets)
			{
				const auto* at = node.as_table();
				if (at == nullptr)
				{
					continue;
				}
				AssetManifestEntry entry;
				entry.id = (*at)["id"].value_or(std::string{});
				entry.type = (*at)["type"].value_or(std::string{});
				entry.path = (*at)["path"].value_or(std::string{});
				entry.subIndex = static_cast<int>((*at)["sub"].value_or(std::int64_t{-1}));
				entry.builtin = (*at)["builtin"].value_or(false);
				if (!entry.path.empty())
				{
					scene.assetManifest.push_back(std::move(entry));
				}
			}
		}

		// Deferred resolution info for one Entity/Component-typed script property whose TOML
		// entry carried a `v_node` (stable node id) alongside the legacy positional `v` index.
		// Collected while parsing each entity in isolation - node ids of entities defined later
		// in the file aren't known yet - and resolved once every entity's own node id is known,
		// the same two-pass shape already used for `parent_node` -> `parentIndex` below.
		struct PendingScriptNodeRef
		{
			std::size_t entityIndex;
			std::size_t scriptIndex;
			std::string propertyName;
			std::uint64_t nodeId;
		};

		const auto* entities = root["entities"].as_array();

		// The entity-table parser, reused for scene entities and for the entity
		// records embedded in prefab-instance overrides.
		const auto parseEntityTable = [](const toml::table& tbl, std::size_t entityIndex, std::vector<PendingScriptNodeRef>* pendingScriptNodeRefs) -> EntityRecord
		{
			const toml::node_view<const toml::node> tv{tbl};

			// A `v_node` on a top-level scene entity is resolved to a positional index once the
			// whole entity list is parsed (below). Anywhere else - an instance's added entities -
			// there is no local list to resolve against, so it stays a node ref for apply.
			const auto routeNodeRefs = [&](ScriptRecord& script, const std::vector<std::pair<std::string, std::uint64_t>>& nodeRefs, std::size_t scriptIndex)
			{
				for (const auto& [propertyName, nodeId]: nodeRefs)
				{
					if (pendingScriptNodeRefs != nullptr)
					{
						pendingScriptNodeRefs->push_back(PendingScriptNodeRef{entityIndex, scriptIndex, propertyName, nodeId});
					}
					else if (auto it = script.properties.find(propertyName); it != script.properties.end())
					{
						it->second.i64 = -1;
						script.nodeRefs[propertyName] = nodeId;
					}
				}
			};
			EntityRecord rec;
			rec.name = tv["name"].value_or(std::string{});
			rec.guid = static_cast<std::uint64_t>(tv["guid"].value_or(std::int64_t{0}));
			rec.nodeId = static_cast<std::uint64_t>(tv["node"].value_or(std::int64_t{0}));
			rec.sourceNodeId = static_cast<std::uint64_t>(tv["source_node"].value_or(std::int64_t{0}));
			rec.parentNodeId = static_cast<std::uint64_t>(tv["parent_node"].value_or(std::int64_t{0}));
			if (const auto* tags = tv["tags"].as_array())
			{
				for (const auto& tag: *tags)
				{
					if (auto s = tag.value<std::string>())
					{
						rec.tags.push_back(*s);
					}
				}
			}
			rec.disabled = tv["disabled"].value_or(false);
			const bool legacySprite = tv["sprite"].is_boolean() && tv["sprite"].value_or(false);
			if (legacySprite)
			{
				rec.sprite = SpriteRendererComponent{};
			}
			else if (const auto* sprite = tv["sprite"].as_table())
			{
				SpriteRendererComponent component{};
				ReadReflectedFromToml("Sprite Renderer", *sprite, &component);
				component.spriteId.value = static_cast<std::uint64_t>(toml::node_view<const toml::node>{*sprite}["sprite_id"].value_or(std::int64_t{0}));
				rec.sprite = std::move(component);
			}
			if (const auto* animator = tv["sprite_animator"].as_table())
			{
				SpriteAnimatorComponent component{};
				ReadReflectedFromToml("Sprite Animator", *animator, &component);
				rec.spriteAnimator = std::move(component);
			}
			rec.meshRenderer = tv["mesh_renderer"].value_or(false);
			rec.meshRendererVisible = tv["mesh_renderer_visible"].value_or(true);
			rec.meshRendererCastShadows = tv["mesh_renderer_cast_shadows"].value_or(true);
			rec.parentIndex = static_cast<int>(tv["parent"].value_or(std::int64_t{-1}));
			if (tv["position"] || tv["euler"] || tv["scale"])
			{
				rec.hasTransform = true;
				rec.position = Vec3FromToml(tv["position"], glm::vec3(0.0f));
				rec.eulerDeg = Vec3FromToml(tv["euler"], glm::vec3(0.0f));
				rec.scale = Vec3FromToml(tv["scale"], glm::vec3(1.0f));
			}
			if (const auto* m = tv["mesh"].as_table())
			{
				const toml::node_view<const toml::node> mv{*m};
				MeshSourceComponent ms;
				ms.kind = mv["kind"].value_or(std::string{"primitive"}) == "model" ? MeshSourceComponent::Kind::Model : MeshSourceComponent::Kind::Primitive;
				ms.path = mv["path"].value_or(std::string{});
				ms.primitiveIndex = static_cast<std::uint32_t>(mv["index"].value_or(std::int64_t{0}));
				ms.primitiveKey = mv["primitive_key"].value_or(std::string{});
				rec.mesh = std::move(ms);
			}
			if (const auto* m = tv["material"].as_table())
			{
				const toml::node_view<const toml::node> mv{*m};
				MaterialRecord mat;
				mat.assetPath = mv["asset"].value_or(std::string{});
				// For a linked material, a key BEING PRESENT is what makes it an override -
				// an absent key is not a default, it is "ask the asset". So presence is
				// recorded here and the merge happens in the material serde, which can load
				// the asset.
				const bool linked = !mat.assetPath.empty();
				const auto took = [&](const char* key)
				{
					if (linked && mv[key])
					{
						mat.overrides.emplace_back(key);
					}
					return static_cast<bool>(mv[key]);
				};
				took("base_color");
				mat.asset.baseColorFactor = Vec4FromToml(mv["base_color"], glm::vec4(1.0f));
				took("metallic");
				mat.asset.metallicFactor = static_cast<float>(mv["metallic"].value_or(0.0));
				took("roughness");
				mat.asset.roughnessFactor = static_cast<float>(mv["roughness"].value_or(0.5));
				took("occlusion");
				mat.asset.occlusionStrength = static_cast<float>(mv["occlusion"].value_or(1.0));
				took("alpha_cutoff");
				mat.asset.alphaCutoff = static_cast<float>(mv["alpha_cutoff"].value_or(0.5));
				took("emissive");
				mat.asset.emissiveFactor = Vec3FromToml(mv["emissive"], glm::vec3(0.0f));
				took("double_sided");
				mat.asset.doubleSided = mv["double_sided"].value_or(false);
				took("alpha_blend");
				mat.asset.alphaBlend = mv["alpha_blend"].value_or(false);
				took("alpha_mask");
				mat.asset.alphaMask = mv["alpha_mask"].value_or(false);
				took("vertex_color");
				mat.asset.modulateVertexColor = mv["vertex_color"].value_or(false);
				took("receive_shadows");
				mat.asset.receiveShadows = mv["receive_shadows"].value_or(true);
				took("baked_lighting");
				mat.asset.bakedLighting = mv["baked_lighting"].value_or(false);
				took("object_lit");
				mat.asset.objectLit = mv["object_lit"].value_or(false);
				took("foliage");
				mat.asset.foliage = mv["foliage"].value_or(false);
				took("sky");
				mat.asset.sky = mv["sky"].value_or(false);
				took("light_shaft");
				mat.asset.lightShaft = mv["light_shaft"].value_or(false);
				took("gem");
				mat.asset.gem = mv["gem"].value_or(false);
				took("sheen");
				mat.asset.sheen = mv["sheen"].value_or(false);
				took("water");
				mat.asset.water = mv["water"].value_or(false);
				took("character");
				mat.asset.character = mv["character"].value_or(false);
				took("additive_blend");
				mat.asset.additiveBlend = mv["additive_blend"].value_or(false);
				took("uv_scroll");
				mat.asset.uvScroll = Vec2FromToml(mv["uv_scroll"], glm::vec2(0.0f));
				took("distance_fade");
				mat.asset.distanceFade = Vec2FromToml(mv["distance_fade"], glm::vec2(0.0f));
				if (const auto* anime = mv["anime"].as_table())
				{
					took("anime");
					const toml::node_view<const toml::node> av{*anime};
					mat.asset.anime = AnimeMaterialSettings{
					        .role = AnimeMaterialRoleFromString(av["role"].value_or(std::string{"generic"})),
					        .shadowThreshold = static_cast<float>(av["shadow_threshold"].value_or(0.42)),
					        .shadowThreshold2 = static_cast<float>(av["shadow_threshold2"].value_or(0.18)),
					        .shadowSoftness = static_cast<float>(av["shadow_softness"].value_or(0.04)),
					        .shadowColor = Vec3FromToml(av["shadow_color"], glm::vec3(0.28f, 0.34f, 0.52f)),
					        .outlineColor = Vec3FromToml(av["outline_color"], glm::vec3(0.035f, 0.045f, 0.07f)),
					        .outlineWidthPixels = static_cast<float>(av["outline_width"].value_or(1.25)),
					        .rimColor = Vec3FromToml(av["rim_color"], glm::vec3(0.55f, 0.72f, 1.0f)),
					        .rimIntensity = static_cast<float>(av["rim_intensity"].value_or(0.35)),
					        .rimPower = static_cast<float>(av["rim_power"].value_or(3.0)),
					        .normalStrength = static_cast<float>(av["normal_strength"].value_or(0.6)),
					        .faceShadow = av["face_shadow"].value_or(false),
					        .faceShadowStrength = static_cast<float>(av["face_shadow_strength"].value_or(0.5)),
					};
				}
				took("albedo");
				mat.albedoPath = mv["albedo"].value_or(std::string{});
				took("normal");
				mat.normalPath = mv["normal"].value_or(std::string{});
				took("metallic_roughness");
				mat.metallicRoughnessPath = mv["metallic_roughness"].value_or(std::string{});
				took("occlusion_tex");
				mat.occlusionPath = mv["occlusion_tex"].value_or(std::string{});
				took("emissive_tex");
				mat.emissivePath = mv["emissive_tex"].value_or(std::string{});
				rec.material = std::move(mat);
				if (legacySprite && rec.sprite)
				{
					rec.sprite->texturePath = rec.material->albedoPath;
					rec.sprite->tint = rec.material->asset.baseColorFactor;
				}
			}
			if (const auto* s = tv["skinned"].as_table())
			{
				const toml::node_view<const toml::node> sv{*s};
				rec.skinned = SkinnedRecord{.clipIndex = static_cast<std::uint32_t>(sv["clip"].value_or(std::int64_t{0})),
				        .animTime = static_cast<float>(sv["time"].value_or(0.0)),
				        .playbackSpeed = static_cast<float>(sv["speed"].value_or(1.0)),
				        .looping = sv["looping"].value_or(true)};
			}
			if (const auto* p = tv["physics"].as_table())
			{
				const toml::node_view<const toml::node> pv{*p};
				const glm::vec3 lockPos = Vec3FromToml(pv["lock_position"], glm::vec3(0.0f));
				const glm::vec3 lockRot = Vec3FromToml(pv["lock_rotation"], glm::vec3(0.0f));
				rec.physics = PhysicsRecord{.shapeType = ShapeFromName(pv["shape"].value_or(std::string{"box"})),
				        .halfExtents = Vec3FromToml(pv["half_extents"], glm::vec3(0.5f)),
				        .radius = static_cast<float>(pv["radius"].value_or(0.5)),
				        .halfHeight = static_cast<float>(pv["half_height"].value_or(0.5)),
				        .motionType = MotionFromName(pv["motion"].value_or(std::string{"dynamic"})),
				        .center = Vec3FromToml(pv["center"], glm::vec3(0.0f)),
				        .friction = static_cast<float>(pv["friction"].value_or(0.5)),
				        .restitution = static_cast<float>(pv["restitution"].value_or(0.0)),
				        .mass = static_cast<float>(pv["mass"].value_or(0.0)),
				        .linearDamping = static_cast<float>(pv["linear_damping"].value_or(0.05)),
				        .angularDamping = static_cast<float>(pv["angular_damping"].value_or(0.05)),
				        .gravityFactor = static_cast<float>(pv["gravity_factor"].value_or(1.0)),
				        .maxLinearVelocity = static_cast<float>(pv["max_linear_vel"].value_or(500.0)),
				        .maxAngularVelocity = static_cast<float>(pv["max_angular_vel"].value_or(47.124)),
				        .isSensor = pv["sensor"].value_or(false),
				        .continuousCollision = pv["ccd"].value_or(false),
				        .allowSleeping = pv["allow_sleeping"].value_or(true),
				        .startActive = pv["start_active"].value_or(true),
				        .lockPosition = glm::bvec3(lockPos.x > 0.5f, lockPos.y > 0.5f, lockPos.z > 0.5f),
				        .lockRotation = glm::bvec3(lockRot.x > 0.5f, lockRot.y > 0.5f, lockRot.z > 0.5f),
				        .meshSource = pv["mesh_source"].value_or(std::string{})};
			}
			if (const auto* j = tv["joint"].as_table())
			{
				const toml::node_view<const toml::node> jv{*j};
				rec.joint = JointRecord{
				        .type = JointTypeFromName(jv["type"].value_or(std::string{"fixed"})),
				        .targetIndex = static_cast<int>(jv["target"].value_or(std::int64_t{-1})),
				        .anchor = Vec3FromToml(jv["anchor"], glm::vec3(0.0f)),
				        .axis = Vec3FromToml(jv["axis"], glm::vec3(0.0f, 1.0f, 0.0f)),
				        .minLimit = static_cast<float>(jv["min_limit"].value_or(0.0)),
				        .maxLimit = static_cast<float>(jv["max_limit"].value_or(0.0)),
				        .distance = static_cast<float>(jv["distance"].value_or(-1.0)),
				        .swingLimit = static_cast<float>(jv["swing_limit"].value_or(0.0)),
				        .collideConnected = jv["collide_connected"].value_or(false),
				};
			}
			if (const auto* sj = tv["script_joints"].as_array())
			{
				for (const toml::node& jointNode: *sj)
				{
					const auto* jt = jointNode.as_table();
					if (jt == nullptr)
					{
						continue;
					}
					const toml::node_view<const toml::node> jv{*jt};
					ScriptJointRecord sjr;
					sjr.type = JointTypeFromName(jv["type"].value_or(std::string{"fixed"}));
					sjr.targetIndex = static_cast<int>(jv["target"].value_or(std::int64_t{-1}));
					sjr.anchor = Vec3FromToml(jv["anchor"], glm::vec3(0.0f));
					sjr.axis = Vec3FromToml(jv["axis"], glm::vec3(0.0f, 1.0f, 0.0f));
					sjr.minLimit = static_cast<float>(jv["min_limit"].value_or(0.0));
					sjr.maxLimit = static_cast<float>(jv["max_limit"].value_or(0.0));
					sjr.distance = static_cast<float>(jv["distance"].value_or(-1.0));
					sjr.swingLimit = static_cast<float>(jv["swing_limit"].value_or(0.0));
					sjr.collideConnected = jv["collide_connected"].value_or(false);
					rec.scriptJoints.push_back(std::move(sjr));
				}
			}
			if (const auto* j2d = tv["joint_2d"].as_table())
			{
				Joint2DComponent component{};
				ReadReflectedFromToml("Joint 2D", *j2d, &component);
				// 'target' in the file is a scene-local index (see the writer);
				// clear the raw value reflection deposited and stash the index.
				component.target = {};
				component.jointId = 0;
				rec.joint2DTargetIndex = static_cast<int>(toml::node_view<const toml::node>{*j2d}["target"].value_or(std::int64_t{-1}));
				rec.joint2D = std::move(component);
			}
			if (const auto* im = tv["ui_image"].as_table())
			{
				const toml::node_view<const toml::node> iv{*im};
				UIImageRecord r;
				r.color = Vec4FromToml(iv["color"], r.color);
				r.cornerRadius = static_cast<float>(iv["corner_radius"].value_or(0.0));
				r.pixelArt = iv["pixel_art"].value_or(false);
				r.texturePath = iv["texture"].value_or(std::string{});
				rec.uiImage = r;
			}
			if (const auto* f = tv["effect"].as_table())
			{
				const toml::node_view<const toml::node> fv{*f};
				EffectRecord fx;
				fx.name = fv["name"].value_or(std::string{});
				fx.params.tint = Vec4FromToml(fv["tint"], glm::vec4(1.0f));
				fx.params.speed = static_cast<float>(fv["speed"].value_or(1.0));
				fx.params.scale = static_cast<float>(fv["scale"].value_or(1.0));
				fx.params.intensity = static_cast<float>(fv["intensity"].value_or(1.0));
				rec.effect = std::move(fx);
			}
			// Generically-serialized pure-data components (every ComponentType flagged
			// genericSerialize - the registry IS the list).
			for (const reflect::ComponentType& ct: reflect::ComponentTypes())
			{
				if (!ct.genericSerialize)
				{
					continue;
				}
				const auto* gtbl = tv[GenericComponentKey(ct)].as_table();
				if (gtbl == nullptr)
				{
					continue;
				}
				GenericComponent generic;
				generic.type = ct.name;
				const toml::node_view<const toml::node> gview{*gtbl};
				for (const reflect::FieldDesc& f: ct.fields)
				{
					const auto node = gview[f.meta.serializeName.empty() ? f.name : f.meta.serializeName];
					if (!node)
					{
						continue;
					}
					generic.fields.emplace_back(f.name, ReadReflectedFieldValue(node, f));
				}
				rec.reflected.push_back(std::move(generic));
			}
			if (const auto* c = tv["camera"].as_table())
			{
				CameraComponent cam{};
				ReadReflectedFromToml("Camera", *c, &cam);

				const toml::node_view<const toml::node> cv{*c};
				// Back-compat: pre-background scenes used a `use_sky_gradient` bool.
				if (!cv["background"] && cv["use_sky_gradient"])
				{
					cam.background = cv["use_sky_gradient"].value_or(true) ? CameraBackground::SkyGradient : CameraBackground::SolidColour;
				}
				// gradient_stops is read by ReadReflectedFromToml (a reflected List field);
				// its setter clamps/sorts/defaults, so no bespoke parse is needed here.
				rec.camera = cam;
				rec.mainCamera = cv["main"].value_or(false);
			}
			if (const auto* scripts = tv["scripts"].as_array())
			{
				for (const toml::node& scriptNode: *scripts)
				{
					const auto* scriptTable = scriptNode.as_table();
					if (scriptTable == nullptr)
					{
						continue;
					}
					const toml::node_view<const toml::node> sv{*scriptTable};
					const auto type = sv["type"].value<std::string>();
					if (!type.has_value() || type->empty())
					{
						continue;
					}
					ScriptRecord script;
					script.type = *type;
					if (const auto* props = sv["properties"].as_table())
					{
						std::vector<std::pair<std::string, std::uint64_t>> nodeRefs;
						script.properties = ScriptPropsFromToml(*props, &nodeRefs);
						routeNodeRefs(script, nodeRefs, rec.scripts.size());
					}
					rec.scripts.push_back(std::move(script));
				}
			}
			else if (const auto script = tv["script"].value<std::string>(); script.has_value() && !script->empty())
			{
				ScriptRecord legacy;
				legacy.type = *script;
				if (const auto* props = tv["script_properties"].as_table())
				{
					std::vector<std::pair<std::string, std::uint64_t>> nodeRefs;
					legacy.properties = ScriptPropsFromToml(*props, &nodeRefs);
					routeNodeRefs(legacy, nodeRefs, rec.scripts.size());
				}
				rec.scripts.push_back(std::move(legacy));
			}
			return rec;
		};

		// Entity/Component-typed script properties whose TOML carried a `v_node`; resolved
		// below once every entity's own node id is known (see PendingScriptNodeRef).
		std::vector<PendingScriptNodeRef> pendingScriptNodeRefs;

		if (entities != nullptr)
		{
			for (const auto& node: *entities)
			{
				if (const auto* t = node.as_table())
				{
					scene.entities.push_back(parseEntityTable(*t, scene.entities.size(), &pendingScriptNodeRefs));
				}
			}
		}

		// Resolve stable node-id references to positional indices. When present and resolvable,
		// a `_node`/`v_node` stable id wins over its legacy positional counterpart - so a
		// hand-edited .toml (an entity block inserted, deleted, or reordered) keeps resolving to
		// the same entity even though the positional indices shifted underneath it.
		{
			std::unordered_map<std::uint64_t, int> nodeToIndex;
			for (std::size_t i = 0; i < scene.entities.size(); ++i)
			{
				if (scene.entities[i].nodeId != 0)
				{
					const auto [it, inserted] = nodeToIndex.emplace(scene.entities[i].nodeId, static_cast<int>(i));
					if (!inserted) it->second = -1;
				}
			}
			// `parent_node` wins over the legacy `parent` index.
			for (EntityRecord& rec: scene.entities)
			{
				if (rec.parentNodeId != 0)
				{
					if (const auto it = nodeToIndex.find(rec.parentNodeId); it != nodeToIndex.end())
					{
						rec.parentIndex = it->second;
					}
				}
			}
			// `v_node` wins over the legacy `v` index for Entity/Component-typed script
			// properties. An unresolvable node id means the entity it named is gone - so the
			// stale positional index no longer denotes what it did, and keeping it would be
			// exactly the silent rebinding this pairing exists to prevent (falling back to
			// "whatever now occupies that slot" is not meaningfully different from having no
			// node id at all). Clear the reference instead: an interactable with an unset
			// input is inertly, visibly broken; one silently rewired to a different entity is
			// not. WARN either way, naming the entity/script/property/node id.
			for (const PendingScriptNodeRef& ref: pendingScriptNodeRefs)
			{
				if (ref.entityIndex >= scene.entities.size())
				{
					continue;
				}
				EntityRecord& entity = scene.entities[ref.entityIndex];
				if (ref.scriptIndex >= entity.scripts.size())
				{
					continue;
				}
				ScriptRecord& script = entity.scripts[ref.scriptIndex];
				const auto propIt = script.properties.find(ref.propertyName);
				if (propIt == script.properties.end())
				{
					continue;
				}
				if (const auto it = nodeToIndex.find(ref.nodeId); it != nodeToIndex.end() && it->second >= 0)
				{
					propIt->second.i64 = it->second;
				}
				else
				{
					// Not an entity of this file: it may be a prefab-instance root (or, for a
					// prefab/override fragment, a scene entity), which only exists once the scene
					// is applied. Drop the stale positional index and resolve by node id at apply
					// time; the apply warns and clears it if nothing carries that node id.
					propIt->second.i64 = -1;
					script.nodeRefs[ref.propertyName] = ref.nodeId;
				}
			}
		}

		if (const auto* instances = root["prefab_instances"].as_array())
		{
			for (const auto& node: *instances)
			{
				const auto* it = node.as_table();
				if (it == nullptr)
				{
					continue;
				}
				PrefabInstanceRecord pi;
				pi.prefabPath = (*it)["prefab"].value_or(std::string{});
				if (pi.prefabPath.empty())
				{
					continue;
				}
				pi.name = (*it)["name"].value_or(std::string{});
				pi.node = static_cast<std::uint64_t>((*it)["node"].value_or(std::int64_t{0}));
				pi.position = Vec3FromToml((*it)["position"], glm::vec3(0.0f));
				pi.eulerDeg = Vec3FromToml((*it)["euler"], glm::vec3(0.0f));
				pi.scale = Vec3FromToml((*it)["scale"], glm::vec3(1.0f));
				if (const auto* ovs = (*it)["overrides"].as_array())
				{
					for (const auto& on: *ovs)
					{
						const auto* ot = on.as_table();
						if (ot == nullptr)
						{
							continue;
						}
						PrefabEntityOverride ov;
						ov.guid = static_cast<std::uint64_t>((*ot)["guid"].value_or(std::int64_t{0}));
						toml::table keys = *ot;
						keys.erase("guid");
						ov.partialToml = StringifyTree(keys);
						pi.overrides.push_back(std::move(ov));
					}
				}
				if (const auto* rem = (*it)["removed"].as_array())
				{
					for (const auto& g: *rem)
					{
						pi.removedGuids.push_back(static_cast<std::uint64_t>(g.value_or(std::int64_t{0})));
					}
				}
				if (const auto* added = (*it)["added"].as_array())
				{
					for (const auto& an: *added)
					{
						if (const auto* at = an.as_table())
						{
							pi.addedEntities.push_back(parseEntityTable(*at, 0, nullptr));
						}
					}
				}
				scene.prefabInstances.push_back(std::move(pi));
			}
		}

		if (root.contains("stream_regions"))
		{
			const auto* regions = root["stream_regions"].as_array();
			if (!regions || !root.contains("scene"))
				return std::nullopt;
			std::unordered_set<std::string> ids;
			for (const auto& node: *regions)
			{
				const auto* entry = node.as_table();
				if (!entry)
					return std::nullopt;
				streaming::Region region;
				const auto id = (*entry)["id"].value<std::string>();
				const auto reference = (*entry)["scene"].value<std::string>();
				if (!id || id->empty() || id->size() > 255 || !ids.insert(*id).second ||
				    !reference || reference->empty() || reference->size() > 1024)
					return std::nullopt;
				if (std::any_of(id->begin(), id->end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; }) ||
				    std::all_of(id->begin(), id->end(), [](unsigned char c) { return std::isspace(c) != 0; }))
					return std::nullopt;
				region.id = *id;
				region.scene = *reference;
				if (!region.scene.starts_with("uid://") && !region.scene.starts_with("project://") && !IsValidAssetName(region.scene))
					return std::nullopt;
				if (region.scene.starts_with("uid://") || region.scene.starts_with("project://"))
				{
					const std::string resolved = io::FileSystem::ResolveAssetPath(region.scene);
					if (!resolved.starts_with("project://") || !resolved.ends_with(".scene.toml"))
						return std::nullopt;
					const auto relative = std::filesystem::u8path(resolved.substr(10)).lexically_normal();
					if (relative.empty() || relative.is_absolute() || *relative.begin() == "..")
						return std::nullopt;
				}
				const auto readBounds = [](const toml::array* values, glm::vec3& result)
				{
					if (!values || values->size() != 3)
						return false;
					for (std::size_t i = 0; i < 3; ++i)
					{
						const auto value = (*values)[i].value<double>();
						if (!value || !std::isfinite(*value))
							return false;
						result[static_cast<int>(i)] = static_cast<float>(*value);
						if (!std::isfinite(result[static_cast<int>(i)]))
							return false;
					}
					return true;
				};
				if (!readBounds((*entry)["bounds_min"].as_array(), region.boundsMin) ||
				    !readBounds((*entry)["bounds_max"].as_array(), region.boundsMax))
					return std::nullopt;
				for (int i = 0; i < 3; ++i)
					if (region.boundsMin[i] > region.boundsMax[i])
						return std::nullopt;
				if (entry->contains("unload_margin"))
				{
					const auto margin = (*entry)["unload_margin"].value<double>();
					if (!margin || !std::isfinite(*margin) || *margin < 0.0)
						return std::nullopt;
					region.unloadMargin = static_cast<float>(*margin);
					if (!std::isfinite(region.unloadMargin))
						return std::nullopt;
				}
				if (entry->contains("priority"))
				{
					const auto priority = (*entry)["priority"].value<std::int64_t>();
					if (!priority || *priority < 0 || *priority > 3)
						return std::nullopt;
					region.priority = static_cast<io::IOPriority>(*priority);
				}
				if (entry->contains("always_loaded"))
				{
					const auto alwaysLoaded = (*entry)["always_loaded"].value<bool>();
					if (!alwaysLoaded)
						return std::nullopt;
					region.alwaysLoaded = *alwaysLoaded;
				}
				scene.streamingRegions.push_back(std::move(region));
			}
		}

		if (const auto* includes = root["includes"].as_array())
		{
			for (const auto& node: *includes)
			{
				const auto* inc = node.as_table();
				std::string name = inc != nullptr ? (*inc)["scene"].value_or(std::string{}) : std::string{};
				if (!name.empty())
				{
					scene.includes.push_back(std::move(name));
				}
			}
		}

		return scene;
	}

	std::optional<SceneDescription> ParseToml(std::string_view text)
	{
		auto root = ParseTomlDocument(text);
		if (!root)
		{
			AE_WARN(LogCategory::App, "Scene parse error: {}", root.error().message);
			return std::nullopt;
		}
		return BuildSceneFromToml(std::move(*root));
	}

	bool SceneTextHasNoCameraSource(std::string_view sceneToml)
	{
		const std::optional<SceneDescription> parsed = ParseToml(sceneToml);
		if (!parsed)
		{
			return false; // unparseable - a separate error path handles that
		}
		// A prefab instance may carry the main camera, so treat any instance as a
		// possible camera source and never warn then (avoids false positives).
		if (!parsed->prefabInstances.empty())
		{
			return false;
		}
		for (const EntityRecord& e: parsed->entities)
		{
			if (e.mainCamera)
			{
				return false;
			}
		}
		return true;
	}

	namespace
	{
		// Round-trip a single record through the scene document path to get / rebuild
		// its top-level TOML table, so override diff/merge is generic over every
		// component slot (no per-field code) and always matches on-disk serialization.
		toml::table EntityToTable(const EntityRecord& rec)
		{
			SceneDescription d;
			d.entities.push_back(rec);
			toml::table root = BuildSceneToml(d);
			if (auto* arr = root["entities"].as_array(); arr != nullptr && !arr->empty())
			{
				if (auto* t = (*arr)[0].as_table())
				{
					return *t;
				}
			}
			return {};
		}

		EntityRecord TableToEntity(toml::table entTable)
		{
			toml::table root;
			root.insert("version", static_cast<std::int64_t>(kSceneFormatVersion));
			toml::array arr;
			arr.push_back(std::move(entTable));
			root.insert("entities", std::move(arr));
			if (auto d = BuildSceneFromToml(std::move(root)); d.has_value() && !d->entities.empty())
			{
				return std::move(d->entities[0]);
			}
			return {};
		}

		// Canonical string form of a single node, for value comparison and copying.
		std::string NodeToString(const toml::node& n)
		{
			toml::table tmp;
			n.visit([&](auto&& concrete) { tmp.insert_or_assign("k", concrete); });
			return StringifyTree(tmp);
		}

		// A prefab written before a field existed has no key for it, while the live
		// capture of an untouched instance writes every field. Compare against what that
		// prefab loads as instead: a missing field is the component's reflected default.
		void FillMissingReflectedDefaults(EntityRecord& rec)
		{
			std::optional<World> scratch; // only built when a field is actually missing
			for (GenericComponent& generic: rec.reflected)
			{
				const reflect::ComponentType* ct = reflect::FindComponentType(generic.type);
				if (ct == nullptr || !ct->emplaceDefault)
				{
					continue;
				}
				const void* defaults = nullptr;
				for (const reflect::FieldDesc& f: ct->fields)
				{
					if (!f.meta.serialize || !f.get || std::ranges::any_of(generic.fields, [&](const auto& kv) { return kv.first == f.name; }))
					{
						continue;
					}
					if (defaults == nullptr)
					{
						if (!scratch)
						{
							scratch.emplace();
						}
						defaults = ct->emplaceDefault(*scratch, scratch->Create());
					}
					generic.fields.emplace_back(f.name, f.get(defaults));
				}
			}
		}
	} // namespace

	std::string ComputePrefabOverrideToml(const EntityRecord& live, const EntityRecord& prefab)
	{
		const toml::table lt = EntityToTable(live);
		EntityRecord prefabFilled = prefab;
		FillMissingReflectedDefaults(prefabFilled);
		const toml::table pt = EntityToTable(prefabFilled);
		toml::table pruned;
		for (auto&& [k, v]: lt)
		{
			const std::string key(k.str());
			if (key == "guid" || key == "parent")
			{
				continue; // identity / structural, never an override
			}
			const auto* pv = pt.get(key);
			if (pv == nullptr || NodeToString(v) != NodeToString(*pv))
			{
				v.visit([&](auto&& concrete) { pruned.insert_or_assign(key, concrete); });
			}
		}
		if (pruned.empty())
		{
			return {};
		}
		return StringifyTree(pruned);
	}

	EntityRecord MergePrefabOverride(const EntityRecord& prefab, const std::string& partialToml)
	{
		toml::table merged = EntityToTable(prefab);
		if (!partialToml.empty())
		{
			auto over = ParseTomlDocument(partialToml);
			if (over)
			{
				for (auto&& [k, v]: *over)
				{
					const std::string key(k.str());
					if (key == "guid")
					{
						continue;
					}
					v.visit([&](auto&& concrete) { merged.insert_or_assign(key, concrete); });
				}
			}
			else
			{
				AE_WARN(LogCategory::App, "Prefab override parse error: {}", over.error().message);
			}
		}
		return TableToEntity(std::move(merged));
	}

	// ── Binary format ────────────────────────────────────────────────────────
	// The binary scene/prefab format is the TOML document tree encoded as bytes
	// (like BSON to JSON): the SAME BuildSceneToml/BuildSceneFromToml path, just a
	// compact, tokenizer-free encoding for fast runtime loads. Any component that
	// serializes to TOML serializes to binary for free - no per-component code.
	namespace
	{
		constexpr std::uint32_t kSceneBinaryMagic = 0x42534541u; // "AESB"
		constexpr std::uint32_t kSceneBinaryVersion = 1u;

		enum class TomlTag : std::uint8_t
		{
			Null = 0,
			Table = 1,
			Array = 2,
			String = 3,
			Int = 4,
			Float = 5,
			Bool = 6,
		};

		void WriteTomlTreeNode(BinaryWriter& writer, const toml::node& node)
		{
			switch (node.type())
			{
				case toml::node_type::table:
				{
					const toml::table& table = *node.as_table();
					writer.Write<std::uint8_t>(static_cast<std::uint8_t>(TomlTag::Table));
					writer.Write<std::uint32_t>(static_cast<std::uint32_t>(table.size()));
					for (auto&& [key, child]: table)
					{
						writer.WriteString(key.str());
						WriteTomlTreeNode(writer, child);
					}
					break;
				}
				case toml::node_type::array:
				{
					const toml::array& array = *node.as_array();
					writer.Write<std::uint8_t>(static_cast<std::uint8_t>(TomlTag::Array));
					writer.Write<std::uint32_t>(static_cast<std::uint32_t>(array.size()));
					for (auto&& child: array)
					{
						WriteTomlTreeNode(writer, child);
					}
					break;
				}
				case toml::node_type::string:
					writer.Write<std::uint8_t>(static_cast<std::uint8_t>(TomlTag::String));
					writer.WriteString(node.as_string()->get());
					break;
				case toml::node_type::integer:
					writer.Write<std::uint8_t>(static_cast<std::uint8_t>(TomlTag::Int));
					writer.Write<std::int64_t>(node.as_integer()->get());
					break;
				case toml::node_type::floating_point:
					writer.Write<std::uint8_t>(static_cast<std::uint8_t>(TomlTag::Float));
					writer.Write<double>(node.as_floating_point()->get());
					break;
				case toml::node_type::boolean:
					writer.Write<std::uint8_t>(static_cast<std::uint8_t>(TomlTag::Bool));
					writer.Write<std::uint8_t>(node.as_boolean()->get() ? 1u : 0u);
					break;
				// TOML's date/time types have no scene-format equivalent and nothing authors them, so
				// they collapse to Null - the same as an empty node. Spelled out rather than left to a
				// default so that adding a date-valued field is a deliberate decision here (the .bin is
				// a cache of the .toml, and the runtime prefers it, so anything dropped here is dropped
				// for real) instead of quietly round-tripping to nothing.
				case toml::node_type::none:
				case toml::node_type::date:
				case toml::node_type::time:
				case toml::node_type::date_time:
					writer.Write<std::uint8_t>(static_cast<std::uint8_t>(TomlTag::Null));
					break;
			}
		}

		// Validate the complete encoding without constructing a tree. BinaryReader's
		// scalar reads intentionally default on truncation, so they are safe only
		// after this pass has checked every byte and all recursive container sizes.
		Expected<void> ValidateSceneBinary(const std::byte* data, std::size_t size)
		{
			if (data == nullptr || size < sizeof(std::uint32_t) * 2 + 1)
				return std::unexpected(AetherError::Engine("Scene binary: truncated header"));
			BinaryReader reader(data, size);
			auto failure = [&](const char* reason) -> Expected<void>
			{
				return std::unexpected(AetherError::Engine(std::string("Scene binary at byte ") +
				        std::to_string(size - reader.Remaining()) + ": " + reason));
			};
			if (reader.Read<std::uint32_t>() != kSceneBinaryMagic)
				return failure("invalid magic");
			if (reader.Read<std::uint32_t>() != kSceneBinaryVersion)
				return failure("unsupported binary version");
			if (reader.Read<std::uint8_t>() != static_cast<std::uint8_t>(TomlTag::Table))
				return failure("root must be a table");
			std::size_t nodes = 1;
			auto readString = [&]() -> Expected<void>
			{
				if (!reader.CanRead(sizeof(std::uint32_t))) return failure("truncated string length");
				const auto length = reader.Read<std::uint32_t>();
				if (!reader.CanRead(length)) return failure("string length exceeds remaining input");
				reader.Advance(length);
				return {};
			};
			auto body = [&](auto&& self, TomlTag type, unsigned depth) -> Expected<void>
			{
				if (depth > 64) return failure("tree depth exceeds 64");
				if (!reader.CanRead(sizeof(std::uint32_t))) return failure("truncated container count");
				const auto count = reader.Read<std::uint32_t>();
				const std::size_t minimum = type == TomlTag::Table ? 5 : 1;
				if (count > 1000000 - nodes || count > reader.Remaining() / minimum)
					return failure("container count exceeds input or node limit");
				for (std::uint32_t i = 0; i < count; ++i)
				{
					if (type == TomlTag::Table)
					{
						auto key = readString();
						if (!key) return std::unexpected(std::move(key.error()));
					}
					if (nodes == 1000000) return failure("node count exceeds limit");
					if (!reader.CanRead(1)) return failure("truncated node tag");
					const auto tag = static_cast<TomlTag>(reader.Read<std::uint8_t>());
					++nodes;
					switch (tag)
					{
						case TomlTag::Null: break;
						case TomlTag::Table:
						case TomlTag::Array:
						{
							auto nested = self(self, tag, depth + 1);
							if (!nested) return std::unexpected(std::move(nested.error()));
							break;
						}
						case TomlTag::String:
						{
							auto value = readString();
							if (!value) return std::unexpected(std::move(value.error()));
							break;
						}
						case TomlTag::Int:
						case TomlTag::Float:
							if (!reader.CanRead(sizeof(std::uint64_t))) return failure("truncated numeric value");
							reader.Advance(sizeof(std::uint64_t));
							break;
						case TomlTag::Bool:
							if (!reader.CanRead(1)) return failure("truncated boolean");
							if (reader.Read<std::uint8_t>() > 1) return failure("invalid boolean");
							break;
						default: return failure("unknown node tag");
					}
				}
				return {};
			};
			auto valid = body(body, TomlTag::Table, 0);
			if (!valid) return valid;
			if (reader.Remaining() != 0) return failure("trailing bytes");
			return {};
		}

		std::string ReadBinaryString(BinaryReader& reader)
		{
			const std::uint32_t length = reader.Read<std::uint32_t>();
			std::string value;
			if (length > 0 && reader.CanRead(length))
			{
				value.assign(reinterpret_cast<const char*>(reader.Data()), length);
				reader.Advance(length);
			}
			return value;
		}

		// Plain (non-template) recursion: a generic-lambda template here would
		// instantiate a fresh type at every depth and blow up the compiler.
		toml::table ReadTomlTableBody(BinaryReader& reader, int depth);
		toml::array ReadTomlArrayBody(BinaryReader& reader, int depth);

		toml::table ReadTomlTableBody(BinaryReader& reader, int depth)
		{
			toml::table table;
			if (depth > 512)
			{
				return table;
			}
			const std::uint32_t count = reader.Read<std::uint32_t>();
			for (std::uint32_t i = 0; i < count && reader.Remaining() > 0; ++i)
			{
				const std::string key = ReadBinaryString(reader);
				switch (static_cast<TomlTag>(reader.Read<std::uint8_t>()))
				{
					case TomlTag::Table:
						table.insert(key, ReadTomlTableBody(reader, depth + 1));
						break;
					case TomlTag::Array:
						table.insert(key, ReadTomlArrayBody(reader, depth + 1));
						break;
					case TomlTag::String:
						table.insert(key, ReadBinaryString(reader));
						break;
					case TomlTag::Int:
						table.insert(key, reader.Read<std::int64_t>());
						break;
					case TomlTag::Float:
						table.insert(key, reader.Read<double>());
						break;
					case TomlTag::Bool:
						table.insert(key, static_cast<bool>(reader.Read<std::uint8_t>()));
						break;
					case TomlTag::Null:
					default:
						break;
				}
			}
			return table;
		}

		toml::array ReadTomlArrayBody(BinaryReader& reader, int depth)
		{
			toml::array array;
			if (depth > 512)
			{
				return array;
			}
			const std::uint32_t count = reader.Read<std::uint32_t>();
			for (std::uint32_t i = 0; i < count && reader.Remaining() > 0; ++i)
			{
				switch (static_cast<TomlTag>(reader.Read<std::uint8_t>()))
				{
					case TomlTag::Table:
						array.push_back(ReadTomlTableBody(reader, depth + 1));
						break;
					case TomlTag::Array:
						array.push_back(ReadTomlArrayBody(reader, depth + 1));
						break;
					case TomlTag::String:
						array.push_back(ReadBinaryString(reader));
						break;
					case TomlTag::Int:
						array.push_back(reader.Read<std::int64_t>());
						break;
					case TomlTag::Float:
						array.push_back(reader.Read<double>());
						break;
					case TomlTag::Bool:
						array.push_back(static_cast<bool>(reader.Read<std::uint8_t>()));
						break;
					case TomlTag::Null:
					default:
						break;
				}
			}
			return array;
		}
	} // namespace

	namespace
	{
		std::vector<std::byte> EncodeTreeBinary(const toml::table& tree)
		{
			BinaryWriter writer;
			writer.Write<std::uint32_t>(kSceneBinaryMagic);
			writer.Write<std::uint32_t>(kSceneBinaryVersion);
			WriteTomlTreeNode(writer, tree);
			return writer.Take();
		}
	} // namespace

	std::vector<std::byte> WriteSceneBinary(const SceneDescription& scene, bool includeSceneHeader)
	{
		return EncodeTreeBinary(BuildSceneToml(scene, includeSceneHeader));
	}

	void SerializeScene(const SceneDescription& scene, std::string& outToml, std::vector<std::byte>& outBinary, bool includeSceneHeader)
	{
		// Build the document tree ONCE and drive both encoders from it. Previously
		// SaveSceneFile called WriteToml and WriteSceneBinary separately, each of
		// which ran BuildSceneToml - doubling the serialization cost per save.
		const toml::table tree = BuildSceneToml(scene, includeSceneHeader);
		outToml = StringifyTree(tree);
		outBinary = EncodeTreeBinary(tree);
	}

	Expected<SceneDescription> ReadSceneBinaryChecked(const std::byte* data, std::size_t size)
	{
		auto valid = ValidateSceneBinary(data, size);
		if (!valid) return std::unexpected(std::move(valid.error()));
		BinaryReader reader(data, size);
		reader.Advance(sizeof(std::uint32_t) * 2 + 1);
		auto scene = BuildSceneFromToml(ReadTomlTableBody(reader, 0));
		if (!scene)
			return std::unexpected(AetherError::Engine("Scene binary contains invalid scene data or an unsupported scene version"));
		return std::move(*scene);
	}

	std::optional<SceneDescription> ReadSceneBinary(const std::byte* data, std::size_t size)
	{
		auto scene = ReadSceneBinaryChecked(data, size);
		if (!scene) return std::nullopt;
		return std::move(*scene);
	}

	std::optional<SceneDescription> ReadSceneBinary(const std::vector<std::byte>& bytes)
	{
		return ReadSceneBinary(bytes.data(), bytes.size());
	}
} // namespace aether::app::scene
