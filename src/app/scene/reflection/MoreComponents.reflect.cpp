#include "scene/reflection/Reflection.hpp"

#include "Icons.hpp"
#include "animation/Timeline.hpp"
#include "net/NetComponents.hpp"
#include "particles/ParticleComponents.hpp"
#include "scene/BehaviorComponents.hpp"
#include "scene/CameraComponents.hpp"
#include "scene/Components.hpp"
#include "scene/LightComponents.hpp"
#include "scene/World.hpp"
#include "ui/UiComponents.hpp"

using namespace aether;

// AE_COMPONENT pastes the type token, so it needs an unqualified name; alias the
// namespaced UI components (and reach their nested enums through the alias).
using UiCanvasComponent = aether::ui::UICanvas;
using UiRectComponent = aether::ui::UIRect;
using UiTextComponent = aether::ui::UIText;
using UiImageComponent = aether::ui::UIImage;
using UiImageStyleComponent = aether::ui::UIImageStyle;
using UiSelectableComponent = aether::ui::UISelectable;
using UiSliderComponent = aether::ui::UISlider;
using UiToggleComponent = aether::ui::UIToggle;
using UiButtonComponent = aether::ui::UIButton;
using UiProgressBarComponent = aether::ui::UIProgressBar;
using UiTextBoxComponent = aether::ui::UITextBox;
using UiMaskComponent = aether::ui::UIMask;
using UiEffectComponent = aether::ui::UIEffect;
using UiMaterialComponent = aether::ui::UIMaterial;
using NetworkIdentityComponent = aether::net::NetworkIdentity;
using NetworkTransformComponent = aether::net::NetworkTransform;
using NetPlayerComponent = aether::net::NetPlayer;

namespace
{
	const reflect::EnumTable& ParticleBlendEnum()
	{
		static const reflect::EnumTable table{{
		        {"alpha", static_cast<int>(SpriteBlendMode::Alpha)},
		        {"additive", static_cast<int>(SpriteBlendMode::Additive)},
		        {"multiply", static_cast<int>(SpriteBlendMode::Multiply)},
		        {"opaque", static_cast<int>(SpriteBlendMode::Opaque)},
		}};
		return table;
	}

	const reflect::EnumTable& ParticleSpaceEnum()
	{
		static const reflect::EnumTable table{{
		        {"plane_2d", static_cast<int>(ParticleSpace::Plane2D)},
		        {"billboard_3d", static_cast<int>(ParticleSpace::Billboard3D)},
		}};
		return table;
	}

	const reflect::EnumTable& ParticleEmitShapeEnum()
	{
		static const reflect::EnumTable table{{
		        {"box", static_cast<int>(ParticleEmitShape::Box)},
		        {"radial", static_cast<int>(ParticleEmitShape::Radial)},
		        {"improved_radial", static_cast<int>(ParticleEmitShape::ImprovedRadial)},
		}};
		return table;
	}

	const reflect::EnumTable& UiScaleModeEnum()
	{
		static const reflect::EnumTable table{{
		        {"constant_pixel", static_cast<int>(UiCanvasComponent::ScaleMode::ConstantPixel)},
		        {"scale_with_reference", static_cast<int>(UiCanvasComponent::ScaleMode::ScaleWithReference)},
		}};
		return table;
	}

	const reflect::EnumTable& UiHAlignEnum()
	{
		static const reflect::EnumTable table{{
		        {"left", static_cast<int>(UiTextComponent::HAlign::Left)},
		        {"center", static_cast<int>(UiTextComponent::HAlign::Center)},
		        {"right", static_cast<int>(UiTextComponent::HAlign::Right)},
		}};
		return table;
	}

	const reflect::EnumTable& UiImageShapeEnum()
	{
		static const reflect::EnumTable table{{
		        {"rect", static_cast<int>(aether::ui::UIImageStyle::Shape::Rect)},
		        {"circle", static_cast<int>(aether::ui::UIImageStyle::Shape::Circle)},
		        {"polygon", static_cast<int>(aether::ui::UIImageStyle::Shape::Polygon)},
		        {"ring", static_cast<int>(aether::ui::UIImageStyle::Shape::Ring)},
		}};
		return table;
	}

	const reflect::EnumTable& UiImageFillEnum()
	{
		static const reflect::EnumTable table{{
		        {"solid", static_cast<int>(aether::ui::UIImageStyle::Fill::Solid)},
		        {"linear", static_cast<int>(aether::ui::UIImageStyle::Fill::Linear)},
		        {"radial", static_cast<int>(aether::ui::UIImageStyle::Fill::Radial)},
		}};
		return table;
	}

	const reflect::EnumTable& UiVAlignEnum()
	{
		static const reflect::EnumTable table{{
		        {"top", static_cast<int>(UiTextComponent::VAlign::Top)},
		        {"middle", static_cast<int>(UiTextComponent::VAlign::Middle)},
		        {"bottom", static_cast<int>(UiTextComponent::VAlign::Bottom)},
		}};
		return table;
	}

	const reflect::EnumTable& UiContentTypeEnum()
	{
		static const reflect::EnumTable table{{
		        {"any", static_cast<int>(aether::ui::TextContentType::Any)},
		        {"integer", static_cast<int>(aether::ui::TextContentType::Integer)},
		        {"decimal", static_cast<int>(aether::ui::TextContentType::Decimal)},
		        {"alphanumeric", static_cast<int>(aether::ui::TextContentType::Alphanumeric)},
		        {"host", static_cast<int>(aether::ui::TextContentType::Host)},
		}};
		return table;
	}

	// Interactive widgets are self-contained: adding one composes the UIRect it lays out in
	// and (when interactive) the UISelectable the nav system drives. Idempotent, so it is safe
	// to run on every add/set/apply.
	void EnsureWidgetCompanions(World& world, Entity e, bool selectable)
	{
		if (!world.Has<aether::ui::UIRect>(e))
		{
			auto& r = world.Emplace<aether::ui::UIRect>(e);
			r.anchorMin = {0.5f, 0.5f};
			r.anchorMax = {0.5f, 0.5f};
			r.offsetMin = {-110.f, -14.f};
			r.offsetMax = {110.f, 14.f};
		}
		if (selectable && !world.Has<aether::ui::UISelectable>(e))
		{
			world.Emplace<aether::ui::UISelectable>(e);
		}
	}
} // namespace

AE_COMPONENT(TileMapComponent, "Tile Map", "Rendering", ICON_FA_TABLE_CELLS)
AE_FIELD_N("tilemap", tilemapPath, String)
AE_FIELD_N("tint", tint, Color4)
AE_FIELD_NT("sorting_layer", sortingLayer, Int, "Coarse draw order against other 2D content - higher draws in front. It is compared before order_in_layer, so a higher sorting_layer wins however low its order.")
AE_FIELD_NT("order_in_layer", orderInLayer, Int, "Fine draw order within the same sorting_layer, higher in front. Ties fall back to entity id - stable, but not something to depend on.")
AE_FIELD_NT("visible_layers", visibleLayerMask, UInt, "A bitmask, one bit per tile layer, not a count: 1 shows only the first layer, 3 the first two, 0xFFFFFFFF everything. Layers past the 32nd cannot be masked and always draw.")
AE_FIELD_N("visible", visible, Bool)
b.RequiresFeature(SceneFeatureFlags::Tilemaps);
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(DayNightComponent, "Day Night", "Rendering", ICON_FA_CLOUD_SUN)
AE_FIELD_NT("animate", animate, Bool, "Advance the clock on its own. Off freezes time_of_day where it is, which is what you want while dressing a scene.")
AE_FIELD_NT("time_of_day", timeOfDayHours, Float, "Hours on a 24-hour clock, wrapped: 6 is dawn, 12 noon, 18 dusk. Only the FIRST enabled Day Night component in the scene drives anything - a second one is ignored.")
AE_FIELD_NT("time_speed", timeSpeedSecondsPerSecond, Float, "In-world seconds per real second, so 60 makes a day last 24 minutes and 3600 makes an hour pass every second. Clamped to 0.01 - 86400.")
b.RequiresFeature(SceneFeatureFlags::Lighting3D);
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(DarknessVolumeComponent, "Darkness Volume", "Rendering", ICON_FA_MOON)
AE_FIELD_NT("fade_depth", fadeDepth, Float, "World units below the box's top face over which what is seen inside it fades to black. The box is the entity's transform (a unit cube: position, scale, yaw).")
b.RequiresFeature(SceneFeatureFlags::Lighting3D);
b.PostSet(
        [](World& w, Entity e)
        {
	        if (!w.Has<TransformComponent>(e))
	        {
		        w.Emplace<TransformComponent>(e);
	        }
        });
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(NameComponent, "Name", "Core", ICON_FA_TAG)
AE_FIELD_N("name", name, String)
AE_HAND_AUTHORED_CATALOG()
AE_COMPONENT_END()

AE_COMPONENT(OrbitCameraComponent, "Orbit Camera", "Rendering", ICON_FA_VIDEO)
AE_FIELD_N("target", target, Vec3)
AE_FIELD_N("yaw", yaw, Float)
AE_FIELD_N("pitch", pitch, Float)
AE_FIELD_N("distance", distance, Float)
AE_NOT_ADDABLE()
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(ParallaxComponent, "Parallax", "Rendering", ICON_FA_LAYER_GROUP)
AE_FIELD_NT("factor", factor, Vec2, "How much this layer lags the camera, per axis. 0 pins it to the camera so it never appears to move - a far horizon; 1 leaves it fixed in the world and it sweeps past at full speed, like anything on the gameplay plane. Distant layers want small numbers.")
AE_FIELD_NT("scroll_speed", scrollSpeed, Vec2, "Constant drift in units per second, added on top of the camera lag. This is what keeps clouds moving while the camera stands still.")
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(ParticleEmitterComponent, "Particle Emitter", "Rendering", ICON_FA_WAND_MAGIC_SPARKLES)
AE_FIELD_N("texture", texturePath, String)
AE_FIELD_ENUM("space", space, ParticleSpaceEnum())
AE_FIELD_NT("rate", rate, Float, "Continuous particles per second (0 = burst only).")
AE_FIELD_NT("burst_count", burstCount, UInt, "How many particles a single burst releases at once, on top of whatever rate is producing.")
AE_FIELD_NT("emit_on_start", emitOnStart, Bool, "Fire the burst once when the emitter appears.")
AE_FIELD_NT("emitting", emitting, Bool, "Spawn new particles at the rate above. Turning it off lets the ones already alive finish rather than cutting them.")
AE_FIELD_NT("emit_duration", emitDuration, Float, "Seconds the rate stream runs after the first tick; 0 runs until emitting is turned off.")
AE_FIELD_NT("auto_destroy", autoDestroyWhenDone, Bool, "One-shot effect entities retire themselves once the last particle dies.")
AE_FIELD_N("max_particles", maxParticles, UInt)
AE_FIELD_NT("seed", seed, UInt, "A nonzero seed reproduces particle randomness across native and browser runs. Zero keeps legacy per-entity randomness.")
AE_FIELD_N("lifetime_min", lifetimeMin, Float)
AE_FIELD_N("lifetime_max", lifetimeMax, Float)
AE_FIELD_N("speed_min", speedMin, Float)
AE_FIELD_N("speed_max", speedMax, Float)
AE_FIELD_NT("direction_deg", directionDeg, Float, "Which way particles are thrown, in degrees. 90 is straight up.")
AE_FIELD_NT("spread_deg", spreadDeg, Float, "Scatter either side of that direction, so the cone is twice this wide: 30 gives a 60-degree fan, 180 emits in every direction.")
AE_FIELD_N("gravity", gravity, Vec2)
AE_FIELD_NT("start_size", startSize, Float, "Size at birth. Each particle keeps its own jitter, so this is the average rather than an exact width.")
AE_FIELD_NT("end_size", endSize, Float, "Size at death, interpolated from start_size across the particle's life. Smaller than start_size shrinks, larger grows.")
AE_FIELD_N("start_color", startColor, Color4)
AE_FIELD_N("end_color", endColor, Color4)
AE_FIELD_ENUM("blend_mode", blendMode, ParticleBlendEnum())
AE_FIELD_NT("sorting_layer", sortingLayer, Int, "Coarse draw order against other 2D content - higher draws in front. It is compared before order_in_layer, so a higher sorting_layer wins however low its order.")
AE_FIELD_NT("order_in_layer", orderInLayer, Int, "Fine draw order within the same sorting_layer, higher in front. Ties fall back to entity id - stable, but not something to depend on.")
AE_FIELD_NT("collide_world", collideWorld, Bool, "Bounce off physics colliders. Only runs in a live scene, not in the Particles panel preview.")
AE_FIELD_NT("collide_particles", collideParticles, Bool, "Particles bounce off one another.")
AE_FIELD_N("bounce", bounce, Float)
AE_FIELD_NT("collision_damping", collisionDamping, Float, "Tangential speed lost on a world hit - how much a particle is slowed as it scrapes along a surface, separately from how much it bounces.")
AE_FIELD_NT("collision_radius", collisionRadius, Float, "0 = derive from particle size.")
AE_FIELD_N("velocity", velocity3D, Vec3)
AE_FIELD_NT("velocity_jitter", velocityJitter, Vec3, "Each axis gets a random offset of +/- this on top of velocity.")
AE_FIELD_NT("spawn_jitter", spawnJitter, Vec3, "Random offset of the spawn point, +/- per axis.")
AE_FIELD_N("gravity_3d", gravity3D, Vec3)
AE_FIELD_NT("uv_rect", uvRect, Vec4, "(u0, v0, u1, v1) sub-rect of the texture page, v down.")
AE_FIELD_NT("rotation_jitter", rotationJitterDeg, Float, "Random start angle in degrees, +/- this.")
AE_FIELD_ENUM("emit_shape", emitShape, ParticleEmitShapeEnum())
AE_FIELD_NT("radial_speed", radialSpeed, Float, "Radial shapes: outward launch speed. spawn_jitter is then the base (radius, yaw, polar) and velocity_jitter their +/- ranges.")
AE_FIELD_NT("display_space", displaySpace, Bool, "Billboard3D: composite after the tonemap, blending in display (gamma) space like a PS2 GS. Bloom, exposure and depth of field no longer apply.")
AE_FIELD_NT("lit", lit, Bool, "Billboard3D: shade each quad as a sun-lit ball (wrap lighting, sky-tinted shadow side) so smoke reads as a volume.")
b.CustomListField(
        "color_keys",
        {{"t", reflect::FieldType::Float}, {"color", reflect::FieldType::Color3}},
        [](const void* comp) -> reflect::FieldValue
        {
	        reflect::FieldValue v;
	        v.type = reflect::FieldType::List;
	        for (const ParticleColorKey& k: static_cast<const ParticleEmitterComponent*>(comp)->colorKeys)
	        {
		        reflect::FieldValue t;
		        t.type = reflect::FieldType::Float;
		        t.num = k.t;
		        reflect::FieldValue col;
		        col.type = reflect::FieldType::Color3;
		        col.vec = glm::vec4(k.color, 0.0f);
		        v.list.push_back({t, col});
	        }
	        return v;
        },
        [](void* comp, const reflect::FieldValue& in)
        {
	        auto& keys = static_cast<ParticleEmitterComponent*>(comp)->colorKeys;
	        keys.clear();
	        for (const std::vector<reflect::FieldValue>& row: in.list)
	        {
		        ParticleColorKey k{};
		        if (row.size() >= 1)
		        {
			        k.t = static_cast<float>(row[0].num);
		        }
		        if (row.size() >= 2)
		        {
			        k.color = glm::vec3(row[1].vec);
		        }
		        keys.push_back(k);
	        }
        });
b.MeasureLast([](const void* comp, std::size_t& bytes, std::size_t& rows) {
	bytes = 0;
	rows = static_cast<const ParticleEmitterComponent*>(comp)->colorKeys.size();
	return true;
});
// The scalar tracks share one element shape, so they go through one helper-driven lambda each.
{
	const auto scalarList = [](std::vector<ParticleScalarKey> ParticleEmitterComponent::* field)
	{
		return [field](void* comp, const reflect::FieldValue& in)
		{
			auto& keys = static_cast<ParticleEmitterComponent*>(comp)->*field;
			keys.clear();
			for (const std::vector<reflect::FieldValue>& row: in.list)
			{
				ParticleScalarKey k{};
				if (row.size() >= 1)
				{
					k.t = static_cast<float>(row[0].num);
				}
				if (row.size() >= 2)
				{
					k.value = static_cast<float>(row[1].num);
				}
				keys.push_back(k);
			}
		};
	};
	const auto scalarGet = [](const std::vector<ParticleScalarKey>& keys) -> reflect::FieldValue
	{
		reflect::FieldValue v;
		v.type = reflect::FieldType::List;
		for (const ParticleScalarKey& k: keys)
		{
			reflect::FieldValue t;
			t.type = reflect::FieldType::Float;
			t.num = k.t;
			reflect::FieldValue val;
			val.type = reflect::FieldType::Float;
			val.num = k.value;
			v.list.push_back({t, val});
		}
		return v;
	};
	b.CustomListField("alpha_keys", {{"t", reflect::FieldType::Float}, {"value", reflect::FieldType::Float}},
	        [&](const void* comp) { return scalarGet(static_cast<const ParticleEmitterComponent*>(comp)->alphaKeys); }, scalarList(&ParticleEmitterComponent::alphaKeys));
	b.MeasureLast([](const void* comp, std::size_t& bytes, std::size_t& rows) { bytes = 0; rows = static_cast<const ParticleEmitterComponent*>(comp)->alphaKeys.size(); return true; });
	b.CustomListField("size_keys", {{"t", reflect::FieldType::Float}, {"value", reflect::FieldType::Float}},
	        [&](const void* comp) { return scalarGet(static_cast<const ParticleEmitterComponent*>(comp)->sizeKeys); }, scalarList(&ParticleEmitterComponent::sizeKeys));
	b.MeasureLast([](const void* comp, std::size_t& bytes, std::size_t& rows) { bytes = 0; rows = static_cast<const ParticleEmitterComponent*>(comp)->sizeKeys.size(); return true; });
	b.CustomListField("rotation_keys", {{"t", reflect::FieldType::Float}, {"value", reflect::FieldType::Float}},
	        [&](const void* comp) { return scalarGet(static_cast<const ParticleEmitterComponent*>(comp)->rotationKeys); }, scalarList(&ParticleEmitterComponent::rotationKeys));
	b.MeasureLast([](const void* comp, std::size_t& bytes, std::size_t& rows) { bytes = 0; rows = static_cast<const ParticleEmitterComponent*>(comp)->rotationKeys.size(); return true; });
}
b.SerializeKey("particles"); // legacy on-disk key predates the display-name derivation
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(LookAtComponent, "Look At", "Behaviors", ICON_FA_EYE)
AE_FIELD_NT("target", target, Vec3, "The world-space point to face. It is a position, not a direction or an entity - move it and the entity turns to follow.")
AE_FIELD_NT("keep_upright", keepUpright, Bool, "Roll-free: keep world up as the up axis so the entity only yaws and pitches. Looking within a few degrees of straight up or down falls back to the Z axis, because there is no upright answer there.")
AE_GENERIC_SERIALIZE()
AE_HAND_AUTHORED_CATALOG()
AE_COMPONENT_END()

AE_COMPONENT(RootMotionComponent, "Root Motion", "Behaviors", ICON_FA_PERSON_RUNNING)
AE_FIELD_NT("enabled", enabled, Bool, "Plays walking and running clips in place and hands the ground they cover to scripts as Animation.GetRootMotionDelta. Nothing moves the entity by itself.")
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(AnimationGraphComponent, "Animation Graph", "Animation", ICON_FA_DIAGRAM_PROJECT)
AE_FIELD_NT("graph", graphPath, String, "The .animgraph.toml file with the character's states. Goes on the animated entity or the parent of its meshes, and runs during play.")
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(TimelineComponent, "Timeline", "Animation", ICON_FA_TIMELINE)
AE_FIELD_NT("timeline", path, String, "The .timeline.toml file with the keyframes, made in the Timeline window. They set fields of this entity and its children during play.")
AE_FIELD_NT("play_on_start", playOnStart, Bool, "Starts by itself. Off, it waits for a script.")
AE_FIELD_NT("loop", loop, Bool, "Starts over at the end instead of stopping there.")
AE_FIELD_NT("speed", speed, Float, "1 plays as made, 2 twice as fast, below 0 backwards.")
b.CustomField(
        "playing", reflect::FieldType::Bool, [](const void* c) { return reflect::MakeValue(static_cast<const TimelineComponent*>(c)->playing); },
        [](void* c, const reflect::FieldValue& v)
        {
	        auto& timeline = *static_cast<TimelineComponent*>(c);
	        v.boolean ? PlayTimeline(timeline) : StopTimeline(timeline);
        },
        {.serialize = false, .tooltip = "Set it to start or stop. Starting at the end starts over."});
b.CustomField(
        "time", reflect::FieldType::Float, [](const void* c) { return reflect::MakeValue(static_cast<const TimelineComponent*>(c)->time); },
        [](void* c, const reflect::FieldValue& v) { SeekTimeline(*static_cast<TimelineComponent*>(c), static_cast<float>(v.num)); }, {.serialize = false, .tooltip = "Seconds from the start. Setting it shows that moment, playing or not."});
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(AnimationEventsComponent, "Animation Events", "Behaviors", ICON_FA_BELL)
b.CustomListField(
        "events",
        {{"clip", reflect::FieldType::String}, {"time", reflect::FieldType::Float}, {"name", reflect::FieldType::String}},
        [](const void* comp) -> reflect::FieldValue
        {
	        reflect::FieldValue v;
	        v.type = reflect::FieldType::List;
	        for (const AnimationEvent& event: static_cast<const AnimationEventsComponent*>(comp)->events)
	        {
		        reflect::FieldValue clip, time, name;
		        clip.type = name.type = reflect::FieldType::String;
		        clip.str = event.clip;
		        time.num = event.time;
		        name.str = event.name;
		        v.list.push_back({clip, time, name});
	        }
	        return v;
        },
        [](void* comp, const reflect::FieldValue& v)
        {
	        auto& events = static_cast<AnimationEventsComponent*>(comp)->events;
	        events.clear();
	        for (const auto& row: v.list)
	        {
		        if (row.size() >= 3)
		        {
			        events.push_back({.clip = row[0].str, .time = std::max(0.0f, static_cast<float>(row[1].num)), .name = row[2].str});
		        }
	        }
        },
        reflect::FieldMeta{.tooltip = "Each time the named clip passes this many seconds, scripts get the event's name from Animation.TryPopEvent."});
b.MeasureLast([](const void* comp, std::size_t& bytes, std::size_t& rows) {
	const auto& events = static_cast<const AnimationEventsComponent*>(comp)->events;
	bytes = 0;
	for (const AnimationEvent& event: events) { bytes += event.clip.size() + event.name.size(); }
	rows = events.size();
	return true;
});
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

// UI components: authored data (the runtime resolved-rect is not reflected). Addable via
// the MCP / editor so UI can be built through the authoring flow, and
// serialized/inspected/MCP-reachable via reflection. Canvas/Rect/Text ride the generic
// serde table; UI Image keeps its bespoke serde (texture handle <-> path) and reflects the
// path through a CustomField. Enums persist as names.
AE_COMPONENT(UiCanvasComponent, "UI Canvas", "UI", ICON_FA_WINDOW_MAXIMIZE)
AE_FIELD_ENUM("scale_mode", scaleMode, UiScaleModeEnum())
AE_FIELD_N("reference", referenceResolution, Vec2)
AE_FIELD_N("sort_bias", sortBias, Int)
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(UiRectComponent, "UI Rect", "UI", ICON_FA_VECTOR_SQUARE)
AE_FIELD_NT("anchor_min", anchorMin, Vec2, "Where this rect's top-left corner sits in its parent, as a fraction: 0,0 is the parent's TOP-left and 1,1 its bottom-right. Y counts downward, which is the opposite of the world axis and the usual first surprise here.")
AE_FIELD_NT("anchor_max", anchorMax, Vec2, "The same fraction for the bottom-right corner. Setting it equal to anchor_min pins a fixed-size rect to one spot; spreading them apart (0,0 to 1,1) makes the rect stretch with its parent.")
AE_FIELD_NT("offset_min", offsetMin, Vec2, "Pixels added to the top-left anchor. With both anchors on the same spot this is position; with them spread apart it is a margin from the parent's edge.")
AE_FIELD_NT("offset_max", offsetMax, Vec2, "Pixels added to the bottom-right anchor. Positive values push it further right and down, so a margin inside the parent needs a negative one.")
AE_FIELD_NT("pivot", pivot, Vec2, "Which point of the rect a size change grows from - 0.5,0.5 grows evenly, 0,0 grows right and down. It is baked into the offsets as you resize; the layout itself only reads the anchors and offsets.")
AE_FIELD_NT("rotation", rotation, Float, "Degrees, clockwise, about the pivot. Children turn with it, and pointer clicks follow the turned shape.")
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(UiTextComponent, "UI Text", "UI", ICON_FA_FONT)
AE_FIELD_N("text", text, String)
AE_FIELD_N("font", fontName, String)
AE_FIELD_N("pixel_size", pixelSize, Float)
AE_FIELD_NT("line_height", lineHeight, Float, "Line advance in canvas units; zero uses the font's default leading.")
AE_FIELD_N("color", color, Color4)
AE_FIELD_ENUM("h_align", hAlign, UiHAlignEnum())
AE_FIELD_ENUM("v_align", vAlign, UiVAlignEnum())
AE_FIELD_N("wrap", wrap, Bool)
AE_FIELD_NT("shadow_color", shadowColor, Color4, "Drop shadow colour; alpha 0 draws none.")
AE_FIELD_NT("shadow_offset", shadowOffset, Vec2, "Drop shadow offset in canvas units (y down).")
AE_FIELD_NT("outline_width", outlineWidth, Float, "Outline width in canvas units; 0 draws none.")
AE_FIELD_N("outline_color", outlineColor, Color4)
b.CustomListField(
        "run_colors",
        {{"begin", reflect::FieldType::UInt}, {"end", reflect::FieldType::UInt}, {"color", reflect::FieldType::Color4}},
        [](const void* comp) -> reflect::FieldValue
        {
	        reflect::FieldValue v;
	        v.type = reflect::FieldType::List;
	        for (const aether::ui::UITextRunColor& run: static_cast<const UiTextComponent*>(comp)->runColors)
	        {
		        reflect::FieldValue begin, end, color;
		        begin.type = end.type = reflect::FieldType::UInt;
		        begin.num = run.begin;
		        end.num = run.end;
		        color.type = reflect::FieldType::Color4;
		        color.vec = run.color;
		        v.list.push_back({begin, end, color});
	        }
	        return v;
        },
        [](void* comp, const reflect::FieldValue& v)
        {
	        auto& runs = static_cast<UiTextComponent*>(comp)->runColors;
	        runs.clear();
	        for (const auto& row: v.list)
	        {
		        if (row.size() >= 3 && row[0].num >= 0.0 && row[1].num > row[0].num && row[1].num <= 4294967295.0)
		        {
			        runs.push_back({static_cast<std::uint32_t>(row[0].num), static_cast<std::uint32_t>(row[1].num), row[2].vec});
		        }
	        }
        },
        reflect::FieldMeta{.tooltip = "Per-range colours over the text colour: UTF-8 byte offsets, end exclusive; later rows win."});
b.MeasureLast([](const void* comp, std::size_t& bytes, std::size_t& rows) { bytes = 0; rows = static_cast<const UiTextComponent*>(comp)->runColors.size(); return true; });
AE_FIELD_NT("letter_spacing", letterSpacing, Float, "Tracking in canvas units after every glyph, as CSS letter-spacing; negative tightens.")
b.CustomListField(
        "run_fonts",
        {{"begin", reflect::FieldType::UInt}, {"end", reflect::FieldType::UInt}, {"font", reflect::FieldType::String}},
        [](const void* comp) -> reflect::FieldValue
        {
	        reflect::FieldValue v;
	        v.type = reflect::FieldType::List;
	        for (const aether::ui::UITextRunFont& run: static_cast<const UiTextComponent*>(comp)->runFonts)
	        {
		        reflect::FieldValue begin, end, font;
		        begin.type = end.type = reflect::FieldType::UInt;
		        begin.num = run.begin;
		        end.num = run.end;
		        font.type = reflect::FieldType::String;
		        font.str = run.fontName;
		        v.list.push_back({begin, end, font});
	        }
	        return v;
        },
        [](void* comp, const reflect::FieldValue& v)
        {
	        auto& runs = static_cast<UiTextComponent*>(comp)->runFonts;
	        runs.clear();
	        for (const auto& row: v.list)
	        {
		        if (row.size() >= 3 && row[0].num >= 0.0 && row[1].num > row[0].num && row[1].num <= 4294967295.0 && !row[2].str.empty())
		        {
			        runs.push_back({static_cast<std::uint32_t>(row[0].num), static_cast<std::uint32_t>(row[1].num), row[2].str});
		        }
	        }
        },
        reflect::FieldMeta{.tooltip = "Per-range fonts over the text's font: UTF-8 byte offsets, end exclusive; later rows win. Changes layout."});
b.MeasureLast([](const void* comp, std::size_t& bytes, std::size_t& rows)
{
	bytes = 0;
	for (const aether::ui::UITextRunFont& run: static_cast<const UiTextComponent*>(comp)->runFonts) bytes += run.fontName.size();
	rows = static_cast<const UiTextComponent*>(comp)->runFonts.size();
	return true;
});
b.CustomListField(
        "inline_images",
        {{"codepoint", reflect::FieldType::UInt}, {"texture", reflect::FieldType::String}, {"pixel_art", reflect::FieldType::Bool}},
        [](const void* comp) -> reflect::FieldValue
        {
	        reflect::FieldValue v;
	        v.type = reflect::FieldType::List;
	        for (const aether::ui::UITextInlineImage& image: static_cast<const UiTextComponent*>(comp)->inlineImages)
	        {
		        reflect::FieldValue codepoint, texture, pixelArt;
		        codepoint.type = reflect::FieldType::UInt;
		        codepoint.num = image.codepoint;
		        texture.type = reflect::FieldType::String;
		        texture.str = image.texturePath;
		        pixelArt.type = reflect::FieldType::Bool;
		        pixelArt.boolean = image.pixelArt;
		        v.list.push_back({codepoint, texture, pixelArt});
	        }
	        return v;
        },
        [](void* comp, const reflect::FieldValue& v)
        {
	        auto* text = static_cast<UiTextComponent*>(comp);
	        text->inlineImages.clear();
	        for (const auto& row: v.list)
	        {
		        if (row.size() >= 3 && row[0].num > 32.0 && row[0].num <= 1114111.0 && (row[0].num < 55296.0 || row[0].num > 57343.0) && !row[1].str.empty())
		        {
			        text->inlineImages.push_back({static_cast<std::uint32_t>(row[0].num), row[1].str, row[2].boolean});
		        }
	        }
	        text->inlineImagesDirty = true;
        },
        reflect::FieldMeta{.tooltip = "Codepoints in the text drawn as inline images (a glyph-box square) instead of glyphs. Use private-use codepoints."});
b.MeasureLast([](const void* comp, std::size_t& bytes, std::size_t& rows)
{
	bytes = 0;
	for (const aether::ui::UITextInlineImage& image: static_cast<const UiTextComponent*>(comp)->inlineImages) bytes += image.texturePath.size();
	rows = static_cast<const UiTextComponent*>(comp)->inlineImages.size();
	return true;
});
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(UiImageComponent, "UI Image", "UI", ICON_FA_IMAGE)
AE_FIELD_N("color", color, Color4)
AE_FIELD_N("corner_radius", cornerRadius, Float)
AE_FIELD_CUSTOM(
        "texture", String,
        [](const void* c) -> ::aether::reflect::FieldValue
        { return ::aether::reflect::MakeValue(static_cast<const UiImageComponent*>(c)->texturePath); },
        [](void* c, const ::aether::reflect::FieldValue& v)
        {
	        auto* img = static_cast<UiImageComponent*>(c);
	        img->texturePath = v.str;
	        img->textureDirty = true;
        })
b.MeasureLast([](const void* comp, std::size_t& bytes, std::size_t& rows) {
	const auto& path = static_cast<const UiImageComponent*>(comp)->texturePath;
	if (path.size() == std::numeric_limits<std::size_t>::max()) return false;
	bytes = path.size() + 1;
	rows = 0;
	return true;
});
AE_FIELD_N("pixel_art", pixelArt, Bool)
AE_COMPONENT_END()

AE_COMPONENT(UiImageStyleComponent, "UI Image Style", "UI", ICON_FA_PALETTE)
AE_FIELD_ENUM("shape", shape, UiImageShapeEnum())
AE_FIELD_NT("corner_radii", cornerRadii, Vec4, "Per-corner radii (top-left, top-right, bottom-right, bottom-left); a negative corner uses the image's corner radius.")
AE_FIELD_N("sides", sides, Float)
AE_FIELD_NT("shape_rotation", shapeRotation, Float, "Polygon rotation in degrees, clockwise.")
AE_FIELD_N("ring_thickness", ringThickness, Float)
AE_FIELD_NT("arc_start", arcStart, Float, "Ring start in degrees, clockwise from 12 o'clock.")
AE_FIELD_NT("arc_sweep", arcSweep, Float, "Ring sweep in degrees; 360 is a full ring.")
AE_FIELD_ENUM("fill", fill, UiImageFillEnum())
AE_FIELD_N("gradient_start", gradientStart, Color4)
AE_FIELD_N("gradient_middle", gradientMiddle, Color4)
AE_FIELD_N("gradient_end", gradientEnd, Color4)
AE_FIELD_N("gradient_stops", gradientStops, Int)
AE_FIELD_N("gradient_middle_stop", gradientMiddleStop, Float)
AE_FIELD_NT("gradient_angle", gradientAngle, Float, "CSS degrees: 0 runs towards the top, 90 to the right, 180 down.")
AE_FIELD_N("stroke_width", strokeWidth, Float)
AE_FIELD_N("stroke_color", strokeColor, Color4)
AE_FIELD_N("shadow_color", shadowColor, Color4)
AE_FIELD_N("shadow_offset", shadowOffset, Vec2)
AE_FIELD_N("shadow_blur", shadowBlur, Float)
AE_FIELD_N("shadow_spread", shadowSpread, Float)
AE_FIELD_N("inner_shadow_color", innerShadowColor, Color4)
AE_FIELD_N("inner_shadow_offset", innerShadowOffset, Vec2)
AE_FIELD_N("inner_shadow_blur", innerShadowBlur, Float)
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(UiSelectableComponent, "UI Selectable", "UI", ICON_FA_HAND_POINTER)
AE_FIELD_NT("group", group, String, "Scopes arrow-key navigation: a selectable with a group only moves focus to others sharing it, which keeps two clusters of controls on one screen from stealing focus from each other. Leave it empty to reach everything. Tab still cycles the whole screen, so it is the way out of a group.")
AE_FIELD_NT("interactable", interactable, Bool, "Off takes this out of keyboard and gamepad navigation entirely, which is how a locked or unavailable entry is skipped rather than focused and refused.")
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(UiSliderComponent, "UI Slider", "UI", ICON_FA_SLIDERS)
AE_FIELD_N("min", minValue, Float)
AE_FIELD_N("max", maxValue, Float)
AE_FIELD_N("step", step, Float)
AE_FIELD_N("value", value, Float)
AE_FIELD_N("track_color", trackColor, Color4)
AE_FIELD_N("fill_color", fillColor, Color4)
AE_FIELD_N("handle_color", handleColor, Color4)
AE_FIELD_N("handle_radius", handleRadius, Float)
AE_FIELD_N("corner_radius", cornerRadius, Float)
b.PostSet([](World& w, Entity e) { EnsureWidgetCompanions(w, e, true); });
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(UiToggleComponent, "UI Toggle", "UI", ICON_FA_TOGGLE_ON)
AE_FIELD_N("on", on, Bool)
AE_FIELD_N("track_color", trackColor, Color4)
AE_FIELD_N("on_color", onColor, Color4)
AE_FIELD_N("knob_color", knobColor, Color4)
AE_FIELD_N("knob_radius", knobRadius, Float)
AE_FIELD_N("corner_radius", cornerRadius, Float)
b.PostSet([](World& w, Entity e) { EnsureWidgetCompanions(w, e, true); });
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(UiButtonComponent, "UI Button", "UI", ICON_FA_SQUARE)
AE_FIELD_N("label", label, String)
AE_FIELD_N("font", fontName, String)
AE_FIELD_N("pixel_size", pixelSize, Float)
AE_FIELD_ENUM("h_align", hAlign, UiHAlignEnum())
AE_FIELD_ENUM("v_align", vAlign, UiVAlignEnum())
AE_FIELD_N("bg_color", bgColor, Color4)
AE_FIELD_N("text_color", textColor, Color4)
AE_FIELD_N("bg_color_focused", bgColorFocused, Color4)
AE_FIELD_N("text_color_focused", textColorFocused, Color4)
AE_FIELD_N("corner_radius", cornerRadius, Float)
b.PostSet([](World& w, Entity e) { EnsureWidgetCompanions(w, e, true); });
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(UiProgressBarComponent, "UI Progress Bar", "UI", ICON_FA_BARS_PROGRESS)
AE_FIELD_N("value", value, Float)
AE_FIELD_N("track_color", trackColor, Color4)
AE_FIELD_N("fill_color", fillColor, Color4)
AE_FIELD_N("corner_radius", cornerRadius, Float)
b.PostSet([](World& w, Entity e) { EnsureWidgetCompanions(w, e, false); });
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(UiTextBoxComponent, "UI Text Box", "UI", ICON_FA_KEYBOARD)
AE_FIELD_N("text", text, String)
AE_FIELD_N("placeholder", placeholder, String)
AE_FIELD_N("font", fontName, String)
AE_FIELD_ENUM("content_type", contentType, UiContentTypeEnum())
AE_FIELD_N("allowed_chars", allowedChars, String)
AE_FIELD_N("max_length", maxLength, Int)
AE_FIELD_N("password", password, Bool)
AE_FIELD_N("pixel_size", pixelSize, Float)
AE_FIELD_N("corner_radius", cornerRadius, Float)
AE_FIELD_N("padding", padding, Float)
AE_FIELD_N("bg_color", bgColor, Color4)
AE_FIELD_N("bg_color_focused", bgColorFocused, Color4)
AE_FIELD_N("text_color", textColor, Color4)
AE_FIELD_N("placeholder_color", placeholderColor, Color4)
AE_FIELD_N("caret_color", caretColor, Color4)
AE_FIELD_N("selection_color", selectionColor, Color4)
b.PostSet([](World& w, Entity e) { EnsureWidgetCompanions(w, e, true); });
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(UiMaskComponent, "UI Mask", "UI", ICON_FA_CROP)
AE_FIELD_N("enabled", enabled, Bool)
AE_FIELD_N("padding", padding, Float)
AE_FIELD_NT("corner_radius", cornerRadius, Float, "Rounds the clip; half the size or more makes a circle. Only the innermost mask's radius applies; outer masks then clip by rectangle.")
b.PostSet([](World& w, Entity e) { EnsureWidgetCompanions(w, e, false); });
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(UiEffectComponent, "UI Effect", "UI", ICON_FA_WAND_MAGIC_SPARKLES)
AE_FIELD_N("shader", shader, String)
AE_FIELD_N("color0", color0, Color4)
AE_FIELD_N("color1", color1, Color4)
AE_FIELD_N("background", background, Bool)
AE_FIELD_N("sort_order", sortOrder, Int)
b.PostSet(
        [](World& w, Entity e)
        {
	        // Effects are full-screen quads; ensure a stretched UIRect so a bare add just works.
	        if (!w.Has<aether::ui::UIRect>(e))
	        {
		        auto& r = w.Emplace<aether::ui::UIRect>(e);
		        r.anchorMin = {0.f, 0.f};
		        r.anchorMax = {1.f, 1.f};
		        r.offsetMin = {0.f, 0.f};
		        r.offsetMax = {0.f, 0.f};
	        }
        });
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

// A custom fragment shader on the element's own draw commands (its glyphs/image/rect), masked to
// their shapes - unlike UI Effect which is a separate quad. Add it to a text/image/rect element.
AE_COMPONENT(UiMaterialComponent, "UI Material", "UI", ICON_FA_WAND_MAGIC_SPARKLES)
AE_FIELD_N("shader", shader, String)
AE_FIELD_N("color0", color0, Color4)
AE_FIELD_N("color1", color1, Color4)
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

// Deliberately reflects NO fields: netId/owner/spawnPrefab/scenePlaced are all runtime
// state a session assigns, and persisting them would fight the deterministic
// scene-placed id derivation (NetSpawn.cpp). AE_GENERIC_SERIALIZE is still required -
// without it all three serializer paths skip the type entirely and the component's
// PRESENCE does not survive a save/load, so AssignScenePlacedNetIds would find nothing
// outside tests that emplace it programmatically. A zero-field generic component
// round-trips as an empty table, which is exactly the "this entity is replicated" mark
// this component is.
AE_COMPONENT(NetworkIdentityComponent, "Network Identity", "Networking", ICON_FA_TOWER_BROADCAST)
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(NetworkTransformComponent, "Network Transform", "Networking", ICON_FA_ARROWS_LEFT_RIGHT)
AE_FIELD_NT("interpolation_delay", interpolationDelaySeconds, Float, "How far in the past a REMOTE entity is rendered, in seconds, so there is a packet either side of the render time to interpolate between. Raising it smooths motion over a worse connection at the cost of lag. It does nothing to a locally-owned entity: the owner is authoritative and takes no correction.")
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

AE_COMPONENT(NetPlayerComponent, "Net Player", "Networking", ICON_FA_USER)
AE_FIELD_REP("display_name", displayName, String)
AE_FIELD_REP("ping_ms", pingMs, UInt)
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()

// Viewport click-through, now persisted. The hierarchy's pointer toggle has always set this
// tag and ScenePicker has always honoured it, but the tag itself was not reflected - so the
// toggle was lost on every save/load, and code that spawns a click-through object (the
// Twinsanity converter's camera-following sky dome, which otherwise swallows every viewport pick)
// could not add it. Serializable so the flag survives like any other authored state.
AE_COMPONENT(NotPickableTag, "Not Pickable", "Core", ICON_FA_EYE_SLASH)
AE_GENERIC_SERIALIZE()
AE_COMPONENT_END()
