#include "scripting/interop/InteropCommon.hpp"

#include <algorithm>
#include <cstring>
#include <cmath>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include <entt/entt.hpp>

#if !defined(AETHERCORE_WEB_RUNTIME)
#	include "assets/AssetManager.hpp"
#	include "platform/PlatformSubsystem.hpp"
#else
#	include <emscripten/html5.h>
#endif
#include "material/TextureHandle.hpp"
#include "material/TextureRegistry.hpp"
#include "scene/World.hpp"
#include "scene/Hierarchy.hpp"
#include "ui/UiComponents.hpp"
#include "ui/CursorService.hpp"
#include "ui/UiDrawBuilder.hpp"
#include "ui/UiEntities.hpp"
#include "ui/UiLayoutSystem.hpp"
#include "ui/UiTextEdit.hpp"
#include "ui/FontRegistry.hpp"
#include "io/FileSystem.hpp"
#include "utils/ServiceContainer.hpp"

// In-game UI control exported to C#. Text is read live each frame, and the layout

using namespace aether::app::scripting;
using namespace aether::app::scripting::interop;

namespace
{
	aether::Entity ResolveCanvas(aether::World& world, std::uint32_t canvasId)
	{
		const aether::Entity c{canvasId};
		if (c.IsValid() && world.Has<aether::ui::UICanvas>(c))
		{
			return c;
		}
		auto view = world.View<aether::ui::UICanvas>();
		if (auto it = view.begin(); it != view.end())
		{
			return aether::World::FromEntt(*it);
		}
		return aether::ui::CreateCanvasEntity(world);
	}

	const aether::ui::UIRect* OwningCanvasRect(const aether::World& world, std::uint32_t id)
	{
		const auto owner = aether::ui::FindOwningCanvas(world, aether::Entity{id});
		return owner.IsValid() ? world.TryGet<aether::ui::UIRect>(owner) : nullptr;
	}

	float CanvasScale(const aether::World& world, std::uint32_t id)
	{
		const auto owner = aether::ui::FindOwningCanvas(world, aether::Entity{id});
		const auto* canvas = owner.IsValid() ? world.TryGet<aether::ui::UICanvas>(owner) : nullptr;
		const auto* rect = owner.IsValid() ? world.TryGet<aether::ui::UIRect>(owner) : nullptr;
		return canvas && rect ? aether::ui::ResolveCanvasScale(*canvas, {rect->resolvedRect.z, rect->resolvedRect.w}) : 1.f;
	}
} // namespace

AE_SCRIPT_API void aether_ui_set_text(std::uint32_t id, const char* text)
{
	SafeExport([&] -> void
	{
	if (auto* t = ActiveWorld().TryGet<aether::ui::UIText>(aether::Entity{id}))
	{
		t->text = text != nullptr ? text : "";
	}
	});
}

AE_SCRIPT_API std::int32_t aether_ui_get_text(std::uint32_t id, char* buf, std::int32_t bufLen)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto* t = ActiveWorld().TryGet<aether::ui::UIText>(aether::Entity{id});
	if (t == nullptr || buf == nullptr || bufLen <= 0)
	{
		return 0;
	}
	const std::int32_t n = std::min<std::int32_t>(bufLen, static_cast<std::int32_t>(t->text.size()));
	std::memcpy(buf, t->text.data(), static_cast<std::size_t>(n));
	return n;
	});
}

AE_SCRIPT_API std::uint32_t aether_ui_create_canvas()
{ return SafeExport([&] -> std::uint32_t { return aether::ui::CreateCanvasEntity(ActiveWorld()).id; }); }

AE_SCRIPT_API std::int32_t aether_ui_set_canvas_sort_bias(std::uint32_t id, std::int32_t sortBias)
{
	return SafeExport([&] -> std::int32_t
	{
		auto* canvas = ActiveWorld().TryGet<aether::ui::UICanvas>(aether::Entity{id});
		if (canvas == nullptr)
		{
			return 0;
		}
		canvas->sortBias = sortBias;
		return 1;
	});
}

AE_SCRIPT_API std::int32_t aether_ui_set_canvas_scaling(std::uint32_t id, std::int32_t mode, Vec2 reference)
{
	return SafeExport([&] -> std::int32_t
	{
		auto* canvas = ActiveWorld().TryGet<aether::ui::UICanvas>(aether::Entity{id});
		if (!canvas || mode < 0 || mode > 1 || !std::isfinite(reference.x) || !std::isfinite(reference.y)
		        || reference.x <= 0.f || reference.y <= 0.f)
		{
			return 0;
		}
		canvas->scaleMode = static_cast<aether::ui::UICanvas::ScaleMode>(mode);
		canvas->referenceResolution = {reference.x, reference.y};
		return 1;
	});
}

AE_SCRIPT_API float aether_ui_get_display_scale()
{
	return SafeExport([&] -> float
	{
#if defined(AETHERCORE_WEB_RUNTIME)
		int width = 0, height = 0;
		double cssWidth = 0, cssHeight = 0;
		if (emscripten_get_canvas_element_size("#canvas", &width, &height) != EMSCRIPTEN_RESULT_SUCCESS
		        || emscripten_get_element_css_size("#canvas", &cssWidth, &cssHeight) != EMSCRIPTEN_RESULT_SUCCESS)
		{
			return 1.f;
		}
		return aether::ui::ResolveDisplayScale({width, height}, {cssWidth, cssHeight});
#else
		const auto* services = g_activeContext ? g_activeContext->services : nullptr;
		if (services != nullptr)
		{
			if (auto* platform = services->TryGet<aether::PlatformSubsystem>())
			{
				if (const auto* window = platform->TryGetWindow())
				{
					return window->GetContentScale();
				}
			}
		}
		return 1.f;
#endif
	});
}

AE_SCRIPT_API float aether_ui_get_canvas_scale(std::uint32_t id)
{
	return SafeExport([&] -> float { return CanvasScale(ActiveWorld(), id); });
}

AE_SCRIPT_API Vec2 aether_ui_get_canvas_size(std::uint32_t id)
{
	return SafeExport([&] -> Vec2
	{
		const auto& world = ActiveWorld();
		const auto* rect = OwningCanvasRect(world, id);
		const float scale = CanvasScale(world, id);
		return rect ? Vec2{rect->resolvedRect.z / scale, rect->resolvedRect.w / scale} : Vec2{};
	});
}

AE_SCRIPT_API Vec2 aether_ui_screen_to_canvas(std::uint32_t id, Vec2 point)
{
	return SafeExport([&] -> Vec2
	{
		const float scale = CanvasScale(ActiveWorld(), id);
		return {point.x / scale, point.y / scale};
	});
}

AE_SCRIPT_API Vec2 aether_ui_canvas_to_screen(std::uint32_t id, Vec2 point)
{
	return SafeExport([&] -> Vec2
	{
		const float scale = CanvasScale(ActiveWorld(), id);
		return {point.x * scale, point.y * scale};
	});
}

AE_SCRIPT_API std::uint32_t aether_ui_create_image(std::uint32_t canvas)
{
	return SafeExport([&] -> std::uint32_t
	{
	auto& world = ActiveWorld();
	return aether::ui::CreateImageEntity(world, ResolveCanvas(world, canvas)).id;
	});
}

AE_SCRIPT_API std::uint32_t aether_ui_create_text(std::uint32_t canvas)
{
	return SafeExport([&] -> std::uint32_t
	{
	auto& world = ActiveWorld();
	return aether::ui::CreateTextEntity(world, ResolveCanvas(world, canvas)).id;
	});
}

// ── Layout (UIRect) ──────────────────────────────────────────────────────────

AE_SCRIPT_API void aether_ui_set_anchors(std::uint32_t id, Vec2 min, Vec2 max)
{
	SafeExport([&] -> void
	{
	if (auto* r = ActiveWorld().TryGet<aether::ui::UIRect>(aether::Entity{id}))
	{
		r->anchorMin = ToGlm(min);
		r->anchorMax = ToGlm(max);
	}
	});
}

AE_SCRIPT_API void aether_ui_set_offsets(std::uint32_t id, Vec2 min, Vec2 max)
{
	SafeExport([&] -> void
	{
	if (auto* r = ActiveWorld().TryGet<aether::ui::UIRect>(aether::Entity{id}))
	{
		r->offsetMin = ToGlm(min);
		r->offsetMax = ToGlm(max);
	}
	});
}

AE_SCRIPT_API void aether_ui_set_pivot(std::uint32_t id, Vec2 pivot)
{
	SafeExport([&] -> void
	{
	if (auto* r = ActiveWorld().TryGet<aether::ui::UIRect>(aether::Entity{id}))
	{
		r->pivot = ToGlm(pivot);
	}
	});
}

AE_SCRIPT_API void aether_ui_set_rect(std::uint32_t id, float x, float y, float w, float h)
{
	SafeExport([&] -> void
	{
	if (auto* r = ActiveWorld().TryGet<aether::ui::UIRect>(aether::Entity{id}))
	{
		r->offsetMin = {x - r->pivot.x * w, y - r->pivot.y * h};
		r->offsetMax = {x + (1.0f - r->pivot.x) * w, y + (1.0f - r->pivot.y) * h};
	}
	});
}

// alpha 0 removes the shadow. Offset in canvas units, y down.
AE_SCRIPT_API void aether_ui_set_text_shadow(std::uint32_t id, Vec4 color, Vec2 offset)
{
	SafeExport([&] -> void
	{
	if (auto* text = ActiveWorld().TryGet<aether::ui::UIText>(aether::Entity{id}))
	{
		text->shadowColor = ToGlm(color);
		text->shadowOffset = {std::isfinite(offset.x) ? offset.x : 0.f, std::isfinite(offset.y) ? offset.y : 0.f};
	}
	});
}

// Width in canvas units; 0 removes the outline.
AE_SCRIPT_API void aether_ui_set_text_outline(std::uint32_t id, float width, Vec4 color)
{
	SafeExport([&] -> void
	{
	if (auto* text = ActiveWorld().TryGet<aether::ui::UIText>(aether::Entity{id}))
	{
		text->outlineWidth = std::isfinite(width) ? std::max(width, 0.f) : 0.f;
		text->outlineColor = ToGlm(color);
	}
	});
}

// Matches TextColorRun in managed/AetherCore/Ui.cs: UTF-8 byte start and length, then a colour.
struct UiTextColorRunAbi
{
	std::int32_t start;
	std::int32_t length;
	Vec4 color;
};
static_assert(sizeof(UiTextColorRunAbi) == 24);

// Replaces the text's coloured ranges; count 0 clears them. Empty or negative ranges are dropped.
AE_SCRIPT_API void aether_ui_set_text_run_colors(std::uint32_t id, const UiTextColorRunAbi* runs, std::int32_t count)
{
	SafeExport([&] -> void
	{
	auto* text = ActiveWorld().TryGet<aether::ui::UIText>(aether::Entity{id});
	if (text == nullptr || count < 0 || (count > 0 && runs == nullptr))
	{
		return;
	}
	text->runColors.clear();
	for (std::int32_t i = 0; i < count; ++i)
	{
		const UiTextColorRunAbi& run = runs[i];
		if (run.start >= 0 && run.length > 0 && run.start <= std::numeric_limits<std::int32_t>::max() - run.length)
		{
			text->runColors.push_back({static_cast<std::uint32_t>(run.start), static_cast<std::uint32_t>(run.start + run.length), ToGlm(run.color)});
		}
	}
	});
}

AE_SCRIPT_API void aether_ui_set_text_color(std::uint32_t id, Vec4 color)
{
	SafeExport([&] -> void
	{
	if (auto* t = ActiveWorld().TryGet<aether::ui::UIText>(aether::Entity{id}))
	{
		t->color = ToGlm(color);
	}
	});
}

// Typography reaches EVERY element that draws glyphs, not only UIText. A text box and a
// button each carry their own font name and pixel size (they are separate components,
// not a UIText plus a frame), so a script that styled a label and then styled the field
// under it silently got half of what it asked for - and the two could not be kept in
// step from script at all. Written to whichever of the three the entity actually has;
// an entity carrying none is left alone, as every other Ui.* setter leaves it.
AE_SCRIPT_API void aether_ui_set_font_size(std::uint32_t id, float pixelSize)
{
	SafeExport([&] -> void
	{
	auto& world = ActiveWorld();
	const aether::Entity entity{id};
	if (auto* t = world.TryGet<aether::ui::UIText>(entity))
	{
		t->pixelSize = pixelSize;
	}
	if (auto* b = world.TryGet<aether::ui::UITextBox>(entity))
	{
		b->pixelSize = pixelSize;
	}
	if (auto* button = world.TryGet<aether::ui::UIButton>(entity))
	{
		button->pixelSize = pixelSize;
	}
	});
}

// The counterpart, and the reason it exists: a game that wants to offer type size as a
// SETTING has to know what an element was authored at before it can scale it. Without a
// getter the only way is to keep a second copy of every authored size in script, which is
// the same size written twice in two languages - and one of them always drifts. Returns
// zero for an entity that draws no glyphs, which is distinguishable from any real size.
AE_SCRIPT_API float aether_ui_get_font_size(std::uint32_t id)
{
	return SafeExport([&] -> float
	{
	auto& world = ActiveWorld();
	const aether::Entity entity{id};
	if (const auto* t = world.TryGet<aether::ui::UIText>(entity))
	{
		return t->pixelSize;
	}
	if (const auto* b = world.TryGet<aether::ui::UITextBox>(entity))
	{
		return b->pixelSize;
	}
	if (const auto* button = world.TryGet<aether::ui::UIButton>(entity))
	{
		return button->pixelSize;
	}
	return 0.0f;
	});
}

AE_SCRIPT_API float aether_ui_measure_text_width(std::uint32_t id, const char* text)
{
	float result = -1.f;
	SafeExport([&] -> void
	{
		if (!g_activeContext || !g_activeContext->world || !g_activeContext->services)
		{
			return;
		}
		auto* fonts = g_activeContext->services->TryGet<aether::ui::FontRegistry>();
		if (!fonts)
		{
			return;
		}
		const auto& world = *g_activeContext->world;
		const aether::Entity entity{id};
		const std::string* fontName = nullptr;
		float size = 0.f;
		float spacing = 0.f;
		float lineHeight = 0.f;
		const std::vector<aether::ui::UITextRunFont>* runFonts = nullptr;
		std::vector<std::uint32_t> images;
		if (const auto* label = world.TryGet<aether::ui::UIText>(entity))
		{
			fontName = &label->fontName; size = label->pixelSize; spacing = label->letterSpacing; runFonts = &label->runFonts; lineHeight = label->lineHeight;
			for (const aether::ui::UITextInlineImage& image: label->inlineImages)
			{
				images.push_back(image.codepoint);
			}
		}
		else if (const auto* box = world.TryGet<aether::ui::UITextBox>(entity))
		{
			fontName = &box->fontName; size = box->pixelSize;
		}
		else if (const auto* button = world.TryGet<aether::ui::UIButton>(entity))
		{
			fontName = &button->fontName; size = button->pixelSize;
		}
		if (!fontName || !std::isfinite(size) || size <= 0.f)
		{
			return;
		}
		const auto load = [&](const std::string& name)
		{
			const auto* loaded = fonts->Get(name);
			return !loaded && aether::io::FileSystem::IsInitialized() ? fonts->Load(name) : loaded;
		};
		const auto* font = load(*fontName);
		if (font)
		{
			// Run byte ranges apply to the measured string, so a line measures as it draws.
			std::vector<aether::ui::TextFontRun> runs;
			if (runFonts)
			{
				for (const aether::ui::UITextRunFont& run: *runFonts)
				{
					runs.push_back({run.begin, run.end, load(run.fontName)});
				}
			}
			const float width = aether::ui::MeasureTextWidth(*font, text ? std::string_view(text) : std::string_view{}, size, spacing, runs, images, lineHeight);
			if (std::isfinite(width) && width >= 0.f)
			{
				result = width;
			}
		}
	});
	return result;
}

AE_SCRIPT_API std::int32_t aether_ui_set_text_line_height(std::uint32_t id, float lineHeight)
{
	return SafeExport([&] -> std::int32_t
	{
		if (!g_activeContext || !g_activeContext->world || !std::isfinite(lineHeight) || lineHeight < 0.f)
		{
			return 0;
		}
		auto* label = ActiveWorld().TryGet<aether::ui::UIText>(aether::Entity{id});
		if (!label)
		{
			return 0;
		}
		label->lineHeight = lineHeight;
		return 1;
	});
}

// Tracking in canvas units after every glyph; negative tightens. Text labels only.
AE_SCRIPT_API std::int32_t aether_ui_set_text_letter_spacing(std::uint32_t id, float spacing)
{
	return SafeExport([&] -> std::int32_t
	{
		if (!g_activeContext || !g_activeContext->world || !std::isfinite(spacing))
		{
			return 0;
		}
		auto* label = ActiveWorld().TryGet<aether::ui::UIText>(aether::Entity{id});
		if (!label)
		{
			return 0;
		}
		label->letterSpacing = spacing;
		return 1;
	});
}

// Matches the run Ui.SetTextRunFonts marshals: UTF-8 byte start and length into the label's
// text, then the run's font name as a byte range of the shared `names` buffer.
struct UiTextFontRunAbi
{
	std::int32_t start;
	std::int32_t length;
	std::int32_t nameStart;
	std::int32_t nameLength;
};
static_assert(sizeof(UiTextFontRunAbi) == 16);

// Replaces the label's font runs; count 0 clears them. Empty ranges, empty names and names
// outside the buffer are dropped. Returns false for a non-text entity or a malformed call.
AE_SCRIPT_API std::int32_t aether_ui_set_text_run_fonts(std::uint32_t id, const UiTextFontRunAbi* runs, std::int32_t count, const char* names, std::int32_t namesLength)
{
	return SafeExport([&] -> std::int32_t
	{
		if (!g_activeContext || !g_activeContext->world || count < 0 || namesLength < 0 || (count > 0 && runs == nullptr) || (namesLength > 0 && names == nullptr))
		{
			return 0;
		}
		auto* text = ActiveWorld().TryGet<aether::ui::UIText>(aether::Entity{id});
		if (!text)
		{
			return 0;
		}
		text->runFonts.clear();
		for (std::int32_t i = 0; i < count; ++i)
		{
			const UiTextFontRunAbi& run = runs[i];
			const bool range = run.start >= 0 && run.length > 0 && run.start <= std::numeric_limits<std::int32_t>::max() - run.length;
			const bool name = run.nameStart >= 0 && run.nameLength > 0 && run.nameStart <= namesLength - run.nameLength
			        && std::string_view(names + run.nameStart, static_cast<std::size_t>(run.nameLength)).find('\0') == std::string_view::npos;
			if (range && name)
			{
				text->runFonts.push_back({static_cast<std::uint32_t>(run.start), static_cast<std::uint32_t>(run.start + run.length), std::string(names + run.nameStart, static_cast<std::size_t>(run.nameLength))});
			}
		}
		return 1;
	});
}

// Matches TextInlineImageAbi in managed/AetherCore/Ui.cs: the codepoint that draws as the image,
// its texture path as a byte range of the shared `paths` buffer, and pixel-art sampling.
struct UiTextInlineImageAbi
{
	std::int32_t codepoint;
	std::int32_t pathStart;
	std::int32_t pathLength;
	std::int32_t pixelArt;
};
static_assert(sizeof(UiTextInlineImageAbi) == 16);

// Replaces the label's inline image table; count 0 clears it. Entries with a control, space,
// surrogate or out-of-range codepoint, or an empty or out-of-buffer path, are dropped; a later
// entry for the same codepoint wins. The draw builder acquires the textures (both runtimes).
AE_SCRIPT_API std::int32_t aether_ui_set_text_inline_images(std::uint32_t id, const UiTextInlineImageAbi* images, std::int32_t count, const char* paths, std::int32_t pathsLength)
{
	return SafeExport([&] -> std::int32_t
	{
		if (!g_activeContext || !g_activeContext->world || count < 0 || pathsLength < 0 || (count > 0 && images == nullptr) || (pathsLength > 0 && paths == nullptr))
		{
			return 0;
		}
		auto* text = ActiveWorld().TryGet<aether::ui::UIText>(aether::Entity{id});
		if (!text)
		{
			return 0;
		}
		std::vector<aether::ui::UITextInlineImage> table;
		for (std::int32_t i = 0; i < count; ++i)
		{
			const UiTextInlineImageAbi& image = images[i];
			const bool codepoint = image.codepoint > 0x20 && image.codepoint <= 0x10FFFF && (image.codepoint < 0xD800 || image.codepoint > 0xDFFF);
			const bool path = image.pathStart >= 0 && image.pathLength > 0 && image.pathStart <= pathsLength - image.pathLength
			        && std::string_view(paths + image.pathStart, static_cast<std::size_t>(image.pathLength)).find('\0') == std::string_view::npos;
			if (!codepoint || !path)
			{
				continue;
			}
			std::erase_if(table, [&](const aether::ui::UITextInlineImage& held) { return held.codepoint == static_cast<std::uint32_t>(image.codepoint); });
			table.push_back({static_cast<std::uint32_t>(image.codepoint), std::string(paths + image.pathStart, static_cast<std::size_t>(image.pathLength)), image.pixelArt != 0});
		}
		// Labels re-apply their table freely; only a real change re-resolves textures.
		if (table != text->inlineImages)
		{
			text->inlineImages = std::move(table);
			text->inlineImagesDirty = true;
		}
		return 1;
	});
}

// The codepoint of the inline image under a screen point (the space Ui.Contains takes), or 0.
AE_SCRIPT_API std::uint32_t aether_ui_text_inline_image_at(std::uint32_t id, Vec2 pt)
{
	return SafeExport([&] -> std::uint32_t
	{
		if (!g_activeContext || !g_activeContext->world || !g_activeContext->services)
		{
			return 0u;
		}
		auto* fonts = g_activeContext->services->TryGet<aether::ui::FontRegistry>();
		const auto& world = *g_activeContext->world;
		const auto* rect = world.TryGet<aether::ui::UIRect>(aether::Entity{id});
		const auto* text = world.TryGet<aether::ui::UIText>(aether::Entity{id});
		// A hidden label draws no icons, so it reports none.
		if (fonts == nullptr || rect == nullptr || text == nullptr || !aether::ecs::IsActiveInHierarchy(world, aether::Entity{id}))
		{
			return 0u;
		}
		return aether::ui::TextInlineImageAt(*rect, *text, *fonts, {pt.x, pt.y});
	});
}

AE_SCRIPT_API void aether_ui_set_font(std::uint32_t id, const char* name)
{
	SafeExport([&] -> void
	{
	auto& world = ActiveWorld();
	const aether::Entity entity{id};
	const std::string font = name != nullptr ? name : "";
	if (auto* t = world.TryGet<aether::ui::UIText>(entity))
	{
		t->fontName = font;
	}
	if (auto* b = world.TryGet<aether::ui::UITextBox>(entity))
	{
		b->fontName = font;
	}
	if (auto* button = world.TryGet<aether::ui::UIButton>(entity))
	{
		button->fontName = font;
	}
	});
}

AE_SCRIPT_API void aether_ui_set_text_wrap(std::uint32_t id, std::int32_t wrap)
{
	SafeExport([&] -> void
	{
	if (auto* t = ActiveWorld().TryGet<aether::ui::UIText>(aether::Entity{id}))
	{
		t->wrap = wrap != 0;
	}
	});
}

AE_SCRIPT_API void aether_ui_set_text_align(std::uint32_t id, std::int32_t h, std::int32_t v)
{
	SafeExport([&] -> void
	{
	if (auto* t = ActiveWorld().TryGet<aether::ui::UIText>(aether::Entity{id}))
	{
		t->hAlign = static_cast<aether::ui::UIText::HAlign>(std::clamp(h, 0, 2));
		t->vAlign = static_cast<aether::ui::UIText::VAlign>(std::clamp(v, 0, 2));
	}
	});
}

AE_SCRIPT_API void aether_ui_set_image_color(std::uint32_t id, Vec4 color)
{
	SafeExport([&] -> void
	{
	if (auto* img = ActiveWorld().TryGet<aether::ui::UIImage>(aether::Entity{id}))
	{
		img->color = ToGlm(color);
	}
	});
}

AE_SCRIPT_API void aether_ui_set_image_corner_radius(std::uint32_t id, float radius)
{
	SafeExport([&] -> void
	{
	if (auto* img = ActiveWorld().TryGet<aether::ui::UIImage>(aether::Entity{id}))
	{
		img->cornerRadius = radius;
	}
	});
}

// Nearest sampling. Small art blown up under the shared linear sampler turns to mush; the
// draw builder already honours this flag, there was just no way to ask for it from a script.
AE_SCRIPT_API void aether_ui_set_image_pixel_art(std::uint32_t id, std::int32_t enabled)
{
	SafeExport([&] -> void
	{
	auto* img = ActiveWorld().TryGet<aether::ui::UIImage>(aether::Entity{id});
	if (img != nullptr)
	{
		img->pixelArt = enabled != 0;
	}
	});
}

// ── Image styling (UIImageStyle, added on first use) ─────────────────────────
namespace
{
	aether::ui::UIImageStyle* ImageStyle(std::uint32_t id)
	{
		auto& world = ActiveWorld();
		const aether::Entity e{id};
		if (!EntityAlive(id) || world.TryGet<aether::ui::UIImage>(e) == nullptr)
		{
			return nullptr;
		}
		auto* style = world.TryGet<aether::ui::UIImageStyle>(e);
		return style != nullptr ? style : &world.Emplace<aether::ui::UIImageStyle>(e);
	}

	float Finite(float v, float fallback = 0.f)
	{
		return std::isfinite(v) ? v : fallback;
	}
} // namespace

// kind: 0 solid (clears the gradient), 1 linear, 2 radial. stops: 2 or 3 (middle used only for 3).
AE_SCRIPT_API void aether_ui_set_image_gradient(std::uint32_t id, std::int32_t kind, Vec4 start, Vec4 middle, Vec4 end, std::int32_t stops, float middleStop, float angleDegrees)
{
	SafeExport([&] -> void
	{
	auto* style = ImageStyle(id);
	if (style == nullptr)
	{
		return;
	}
	style->fill = static_cast<aether::ui::UIImageStyle::Fill>(std::clamp(kind, 0, 2));
	style->gradientStart = ToGlm(start);
	style->gradientMiddle = ToGlm(middle);
	style->gradientEnd = ToGlm(end);
	style->gradientStops = stops >= 3 ? 3 : 2;
	style->gradientMiddleStop = std::clamp(Finite(middleStop, 0.5f), 0.f, 1.f);
	style->gradientAngle = Finite(angleDegrees, 180.f);
	});
}

AE_SCRIPT_API void aether_ui_set_image_stroke(std::uint32_t id, float width, Vec4 color)
{
	SafeExport([&] -> void
	{
	if (auto* style = ImageStyle(id))
	{
		style->strokeWidth = std::max(Finite(width), 0.f);
		style->strokeColor = ToGlm(color);
	}
	});
}

// inset != 0 sets the inner shadow (spread is ignored there); otherwise the outer shadow or glow.
AE_SCRIPT_API void aether_ui_set_image_shadow(std::uint32_t id, Vec4 color, Vec2 offset, float blur, float spread, std::int32_t inset)
{
	SafeExport([&] -> void
	{
	auto* style = ImageStyle(id);
	if (style == nullptr)
	{
		return;
	}
	const glm::vec2 o{Finite(offset.x), Finite(offset.y)};
	if (inset != 0)
	{
		style->innerShadowColor = ToGlm(color);
		style->innerShadowOffset = o;
		style->innerShadowBlur = std::max(Finite(blur), 0.f);
	}
	else
	{
		style->shadowColor = ToGlm(color);
		style->shadowOffset = o;
		style->shadowBlur = std::max(Finite(blur), 0.f);
		style->shadowSpread = std::max(Finite(spread), 0.f);
	}
	});
}

// shape: 0 rect (params = per-corner radii tl,tr,br,bl; negative = the image's corner radius),
// 1 circle, 2 polygon (sides, rotation deg), 3 ring (thickness, start deg from 12 o'clock, sweep deg).
AE_SCRIPT_API void aether_ui_set_image_shape(std::uint32_t id, std::int32_t shape, Vec4 params)
{
	SafeExport([&] -> void
	{
	auto* style = ImageStyle(id);
	if (style == nullptr)
	{
		return;
	}
	style->shape = static_cast<aether::ui::UIImageStyle::Shape>(std::clamp(shape, 0, 3));
	const glm::vec4 p{Finite(params.x), Finite(params.y), Finite(params.z), Finite(params.w)};
	switch (style->shape)
	{
	case aether::ui::UIImageStyle::Shape::Rect:
		style->cornerRadii = p;
		break;
	case aether::ui::UIImageStyle::Shape::Circle:
		break;
	case aether::ui::UIImageStyle::Shape::Polygon:
		style->sides = std::clamp(p.x, 3.f, 64.f);
		style->shapeRotation = p.y;
		break;
	case aether::ui::UIImageStyle::Shape::Ring:
		style->ringThickness = std::max(p.x, 0.f);
		style->arcStart = p.y;
		style->arcSweep = p.z;
		break;
	}
	});
}

// Degrees, clockwise, about the element's pivot; children turn with it.
AE_SCRIPT_API void aether_ui_set_rotation(std::uint32_t id, float degrees)
{
	SafeExport([&] -> void
	{
	if (auto* rect = ActiveWorld().TryGet<aether::ui::UIRect>(aether::Entity{id}))
	{
		rect->rotation = Finite(degrees);
	}
	});
}

// Rounds this element's clip, turning it on (as SetClip does) when it is off.
AE_SCRIPT_API void aether_ui_set_clip_radius(std::uint32_t id, float radius)
{
	SafeExport([&] -> void
	{
	auto& world = ActiveWorld();
	const aether::Entity e{id};
	if (!EntityAlive(id) || world.TryGet<aether::ui::UIRect>(e) == nullptr)
	{
		return;
	}
	auto* mask = world.TryGet<aether::ui::UIMask>(e);
	if (mask == nullptr)
	{
		mask = &world.Emplace<aether::ui::UIMask>(e);
	}
	mask->cornerRadius = std::max(Finite(radius), 0.f);
	});
}
// back to a solid colour fill. The image holds the registry ref for its lifetime.
AE_SCRIPT_API void aether_ui_set_image_texture(std::uint32_t id, const char* path)
{
	SafeExport([&] -> void
	{
	auto* img = ActiveWorld().TryGet<aether::ui::UIImage>(aether::Entity{id});
#if defined(AETHERCORE_WEB_RUNTIME)
	if (img != nullptr)
	{
		// The browser owns its texture registry in WebScene, resolved by BuildDrawCommands.
		img->texturePath = path != nullptr ? path : "";
		img->textureDirty = true;
	}
#else
	auto& ctx = ActiveContext();
	if (img == nullptr || ctx.assets == nullptr)
	{
		return;
	}
	// The image owns one registry ref; hand the old one back before replacing or clearing it,
	// or every swap (HUD digits, movie frames) leaks a texture for the rest of the session.
	auto& textures = ctx.assets->GetTextureRegistry();
	if (img->texture.IsValid())
	{
		textures.Release(img->texture);
	}
	if (path == nullptr || path[0] == '\0')
	{
		img->texture = aether::TextureHandle{};
		img->texturePath.clear();
		img->textureDirty = false;
		return;
	}
	img->texturePath = path;
	img->texture = textures.Acquire(path);
	img->textureDirty = false;
#endif
	});
}

// Shows a camera's render texture (aether_camera_set_render_texture) in the image; 0 goes back
// to the image's own texture or fill. Shared by both runtimes: each renderer publishes its slot
// on the camera, and the draw builder resolves it every frame.
AE_SCRIPT_API void aether_ui_set_image_camera(std::uint32_t id, std::uint32_t camera)
{
	SafeExport([&] -> void
	{
	auto* img = ActiveWorld().TryGet<aether::ui::UIImage>(aether::Entity{id});
	if (img == nullptr || (camera != 0 && !EntityAlive(camera)))
	{
		return;
	}
	img->camera = aether::Entity{camera};
	});
}

// ── UI selection / focus (driven by UiNavigationSystem) ─────────────────────────
AE_SCRIPT_API std::int32_t aether_ui_is_focused(std::uint32_t id)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto* s = ActiveWorld().TryGet<aether::ui::UISelectable>(aether::Entity{id});
	return (s != nullptr && s->focused) ? 1 : 0;
	});
}

AE_SCRIPT_API std::int32_t aether_ui_was_activated(std::uint32_t id)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto* s = ActiveWorld().TryGet<aether::ui::UISelectable>(aether::Entity{id});
	return (s != nullptr && s->activated) ? 1 : 0;
	});
}

// Which element holds the keyboard right now, or 0 for nobody.
//
// Answered from the UI's own committed state, which UiNavigationSystem writes BEFORE the
// first script of the frame runs - so every script that asks gets the same answer in the
// same frame, whatever order they happen to update in. That is the whole point of it
// existing: a game whose character controller has to stand still while a menu or a chat
// field is up would otherwise have one script publish a flag for another to read, and
// which of the two ran first would decide whether the character walked.
AE_SCRIPT_API std::uint32_t aether_ui_focused_entity()
{
	return SafeExport([&] -> std::uint32_t
	{
	std::uint32_t focused = 0;
	ActiveWorld().View<aether::ui::UISelectable>().each(
	        [&](entt::entity ent, aether::ui::UISelectable& s)
	        {
		        if (s.focused)
		        {
			        focused = aether::World::FromEntt(ent).id;
		        }
	        });
	return focused;
	});
}

// Join (or leave) the navigation system at runtime.
//
// Focus, spatial navigation, click-and-key activation and controller support all key off
// UISelectable, which until now only the scene could author - so a menu built at runtime, or
// one assembled from plain images because it wanted its own look, could not be navigated at
// all and had to hand-roll an index and its own idea of "confirm". This is the one call that
// was missing to make that a solved problem everywhere rather than per game.
//
// Idempotent in both directions. An element with no UIRect simply never appears in the
// navigation view, so this is safe to call before layout has run.
AE_SCRIPT_API void aether_ui_set_selectable(std::uint32_t id, std::int32_t selectable)
{
	SafeExport([&] -> void
	{
	auto& world = ActiveWorld();
	const aether::Entity e{id};
	// EntityAlive first: the Emplace branch below must not attach to a dead id even
	// if one ever slipped past the UIRect precondition.
	if (!EntityAlive(id))
	{
		return;
	}
	// A UIRect is what makes something a laid-out UI element, and the navigation view is keyed
	// on having one - so requiring it here is both the meaningful precondition and the guard
	// against being handed an entity that is not UI at all.
	if (world.TryGet<aether::ui::UIRect>(e) == nullptr)
	{
		return;
	}
	const bool has = world.TryGet<aether::ui::UISelectable>(e) != nullptr;
	if (selectable != 0 && !has)
	{
		world.Emplace<aether::ui::UISelectable>(e);
	}
	else if (selectable == 0 && has)
	{
		world.Remove<aether::ui::UISelectable>(e);
	}
	});
}

// UIMask exists and is fully consumed by UiDrawBuilder (clips this element's draws and
// its whole subtree to its UIRect, nested masks intersect) but had no script entry
// point at all - a scrollable list can already be built entirely from EXISTING pieces
// (this call for the clip, Ui.SetOffsets on a "content" child driven by Input.
// ScrollDelta for the scroll itself), this was the one missing piece making that
// unreachable. Idempotent in both directions, same convention as SetSelectable.
AE_SCRIPT_API void aether_ui_set_clip(std::uint32_t id, std::int32_t enabled, float padding)
{
	SafeExport([&] -> void
	{
	auto& world = ActiveWorld();
	const aether::Entity e{id};
	if (!EntityAlive(id))
	{
		return;
	}
	// UiDrawBuilder reads the clip rect off THIS entity's own UIRect (maskRect above) -
	// a mask with no UIRect would clip against nothing, so require the same
	// precondition SetSelectable does.
	if (world.TryGet<aether::ui::UIRect>(e) == nullptr)
	{
		return;
	}
	auto* mask = world.TryGet<aether::ui::UIMask>(e);
	if (enabled != 0)
	{
		if (mask == nullptr)
		{
			mask = &world.Emplace<aether::ui::UIMask>(e);
		}
		mask->padding = padding;
	}
	else if (mask != nullptr)
	{
		world.Remove<aether::ui::UIMask>(e);
	}
	});
}

AE_SCRIPT_API void aether_ui_set_focus(std::uint32_t id)
{
	SafeExport([&] -> void
	{
	auto& world = ActiveWorld();
	const aether::Entity target{id};
	if (world.TryGet<aether::ui::UISelectable>(target) == nullptr)
	{
		return;
	}
	world.View<aether::ui::UISelectable>().each([&](entt::entity ent, aether::ui::UISelectable& s) { s.focused = (aether::World::FromEntt(ent) == target); });
	});
}

// Focus is exclusive, and "nobody" is one of its legal values: UiNavigationSystem never
// picks an element on its own, so this survives instead of being re-stamped next frame.
AE_SCRIPT_API void aether_ui_clear_focus()
{ SafeExport([&] -> void { ActiveWorld().View<aether::ui::UISelectable>().each([](entt::entity, aether::ui::UISelectable& s) { s.focused = false; }); }); }

AE_SCRIPT_API void aether_ui_set_interactable(std::uint32_t id, std::int32_t value)
{
	SafeExport([&] -> void
	{
	auto* s = ActiveWorld().TryGet<aether::ui::UISelectable>(aether::Entity{id});
	if (s != nullptr)
	{
		s->interactable = (value != 0);
	}
	});
}

// ── Widgets ─────────────────────────────────────────────────────────────────────
AE_SCRIPT_API float aether_ui_get_slider_value(std::uint32_t id)
{
	return SafeExport([&] -> float
	{
	const auto* s = ActiveWorld().TryGet<aether::ui::UISlider>(aether::Entity{id});
	return s != nullptr ? s->value : 0.f;
	});
}

AE_SCRIPT_API void aether_ui_set_slider_value(std::uint32_t id, float value)
{
	SafeExport([&] -> void
	{
	if (auto* s = ActiveWorld().TryGet<aether::ui::UISlider>(aether::Entity{id}))
	{
		s->value = std::clamp(value, s->minValue, s->maxValue);
	}
	});
}

AE_SCRIPT_API std::int32_t aether_ui_get_toggle(std::uint32_t id)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto* t = ActiveWorld().TryGet<aether::ui::UIToggle>(aether::Entity{id});
	return (t != nullptr && t->on) ? 1 : 0;
	});
}

AE_SCRIPT_API void aether_ui_set_toggle(std::uint32_t id, std::int32_t on)
{
	SafeExport([&] -> void
	{
	if (auto* t = ActiveWorld().TryGet<aether::ui::UIToggle>(aether::Entity{id}))
	{
		t->on = (on != 0);
		t->knobT = t->on ? 1.f : 0.f; // programmatic set snaps; only user flips animate
	}
	});
}

AE_SCRIPT_API float aether_ui_get_progress(std::uint32_t id)
{
	return SafeExport([&] -> float
	{
	const auto* p = ActiveWorld().TryGet<aether::ui::UIProgressBar>(aether::Entity{id});
	return p != nullptr ? p->value : 0.f;
	});
}

AE_SCRIPT_API void aether_ui_set_progress(std::uint32_t id, float value)
{
	SafeExport([&] -> void
	{
	if (auto* p = ActiveWorld().TryGet<aether::ui::UIProgressBar>(aether::Entity{id}))
	{
		p->value = std::clamp(value, 0.f, 1.f);
	}
	});
}

// Create functions for the three widgets above. The value/range accessors already
// existed - CreateSlider/CreateToggle/CreateProgressBar were the missing piece with no
// way to spawn one at runtime at all, mirroring CreateButton/CreateTextBox exactly.
AE_SCRIPT_API std::uint32_t aether_ui_create_slider(std::uint32_t canvasId)
{
	return SafeExport([&] -> std::uint32_t
	{
	auto& world = ActiveWorld();
	return aether::ui::CreateSliderEntity(world, ResolveCanvas(world, canvasId)).id;
	});
}

AE_SCRIPT_API void aether_ui_set_slider_range(std::uint32_t id, float minValue, float maxValue, float step)
{
	SafeExport([&] -> void
	{
	if (auto* s = ActiveWorld().TryGet<aether::ui::UISlider>(aether::Entity{id}))
	{
		s->minValue = minValue;
		s->maxValue = maxValue;
		s->step = step;
		s->value = std::clamp(s->value, s->minValue, s->maxValue);
	}
	});
}

AE_SCRIPT_API std::uint32_t aether_ui_create_toggle(std::uint32_t canvasId)
{
	return SafeExport([&] -> std::uint32_t
	{
	auto& world = ActiveWorld();
	return aether::ui::CreateToggleEntity(world, ResolveCanvas(world, canvasId)).id;
	});
}

AE_SCRIPT_API std::uint32_t aether_ui_create_progress_bar(std::uint32_t canvasId)
{
	return SafeExport([&] -> std::uint32_t
	{
	auto& world = ActiveWorld();
	return aether::ui::CreateProgressBarEntity(world, ResolveCanvas(world, canvasId)).id;
	});
}

AE_SCRIPT_API std::int32_t aether_ui_get_button_label(std::uint32_t id, char* buf, std::int32_t bufLen)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto* b = ActiveWorld().TryGet<aether::ui::UIButton>(aether::Entity{id});
	if (b == nullptr || buf == nullptr || bufLen <= 0)
	{
		return 0;
	}
	const std::int32_t n = std::min<std::int32_t>(bufLen, static_cast<std::int32_t>(b->label.size()));
	std::memcpy(buf, b->label.data(), static_cast<std::size_t>(n));
	return n;
	});
}

AE_SCRIPT_API void aether_ui_set_button_label(std::uint32_t id, const char* text)
{
	SafeExport([&] -> void
	{
	if (auto* b = ActiveWorld().TryGet<aether::ui::UIButton>(aether::Entity{id}))
	{
		b->label = text != nullptr ? text : "";
	}
	});
}

// ── Button ───────────────────────────────────────────────────────────────────
AE_SCRIPT_API std::uint32_t aether_ui_create_button(std::uint32_t canvasId)
{
	return SafeExport([&] -> std::uint32_t
	{
	auto& world = ActiveWorld();
	return aether::ui::CreateButtonEntity(world, ResolveCanvas(world, canvasId)).id;
	});
}

// ── Text box ────────────────────────────────────────────────────────────────
AE_SCRIPT_API std::uint32_t aether_ui_create_text_box(std::uint32_t canvasId)
{
	return SafeExport([&] -> std::uint32_t
	{
	auto& world = ActiveWorld();
	return aether::ui::CreateTextBoxEntity(world, ResolveCanvas(world, canvasId)).id;
	});
}

AE_SCRIPT_API std::int32_t aether_ui_get_text_box_text(std::uint32_t id, char* buf, std::int32_t bufLen)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto* b = ActiveWorld().TryGet<aether::ui::UITextBox>(aether::Entity{id});
	if (b == nullptr || buf == nullptr || bufLen <= 0)
	{
		return 0;
	}
	const std::int32_t n = std::min<std::int32_t>(bufLen, static_cast<std::int32_t>(b->text.size()));
	std::memcpy(buf, b->text.data(), static_cast<std::size_t>(n));
	return n;
	});
}

AE_SCRIPT_API void aether_ui_set_text_box_text(std::uint32_t id, const char* text)
{
	SafeExport([&] -> void
	{
	if (auto* b = ActiveWorld().TryGet<aether::ui::UITextBox>(aether::Entity{id}))
	{
		b->text = text != nullptr ? text : "";
		// A programmatic set puts the caret at the end and drops any selection, so the next
		// keystroke appends instead of replacing text the player never chose.
		b->caret = static_cast<int>(b->text.size());
		b->selectionAnchor = b->caret;
		b->scrollX = 0.f;
	}
	});
}

AE_SCRIPT_API void aether_ui_set_text_box_placeholder(std::uint32_t id, const char* text)
{
	SafeExport([&] -> void
	{
	if (auto* b = ActiveWorld().TryGet<aether::ui::UITextBox>(aether::Entity{id}))
	{
		b->placeholder = text != nullptr ? text : "";
	}
	});
}

AE_SCRIPT_API void aether_ui_set_text_box_content_type(std::uint32_t id, std::int32_t contentType)
{
	SafeExport([&] -> void
	{
	if (auto* b = ActiveWorld().TryGet<aether::ui::UITextBox>(aether::Entity{id}))
	{
		b->contentType = static_cast<aether::ui::TextContentType>(contentType);
	}
	});
}

AE_SCRIPT_API void aether_ui_set_text_box_max_length(std::uint32_t id, std::int32_t maxLength)
{
	SafeExport([&] -> void
	{
	if (auto* b = ActiveWorld().TryGet<aether::ui::UITextBox>(aether::Entity{id}))
	{
		// Negative is meaningless and 0 already means unlimited, so both collapse to
		// unlimited rather than to a field that refuses every keystroke.
		b->maxLength = maxLength > 0 ? maxLength : 0;
	}
	});
}

AE_SCRIPT_API std::int32_t aether_ui_was_submitted(std::uint32_t id)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto* b = ActiveWorld().TryGet<aether::ui::UITextBox>(aether::Entity{id});
	return (b != nullptr && b->submitted) ? 1 : 0;
	});
}

AE_SCRIPT_API std::int32_t aether_ui_was_cancelled(std::uint32_t id)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto* b = ActiveWorld().TryGet<aether::ui::UITextBox>(aether::Entity{id});
	return (b != nullptr && b->cancelled) ? 1 : 0;
	});
}

AE_SCRIPT_API std::int32_t aether_ui_is_editing(std::uint32_t id)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto* b = ActiveWorld().TryGet<aether::ui::UITextBox>(aether::Entity{id});
	return (b != nullptr && b->editing) ? 1 : 0;
	});
}

AE_SCRIPT_API void aether_ui_begin_edit(std::uint32_t id)
{
	SafeExport([&] -> void
	{
	auto& world = ActiveWorld();
	const aether::Entity e{id};
	// `activated` cannot be used here: this export runs from a C# Update(), which fires after
	// UiNavigationSystem, UiWidgetSystem and UiTextBoxSystem have already run this frame. By the
	// time UiTextBoxSystem next runs, UiNavigationSystem will have already re-stamped `activated`
	// from live input for every UISelectable, clobbering whatever this call set. `pendingEdit` is
	// a one-shot channel UiTextBoxSystem consumes itself, so the entry logic (snapshot, select
	// all, capture) still lives in exactly one place - the system - rather than being duplicated
	// here.
	// Focus is exclusive, so it is cleared everywhere else rather than just set here - the same
	// thing aether_ui_set_focus does. Leaving a second element focused makes the next
	// UiNavigationSystem tick pick `prevFocused` by last-write-wins over an unspecified view
	// order: if the other one wins, the box enters editing and loses it one frame later.
	if (world.TryGet<aether::ui::UISelectable>(e) != nullptr)
	{
		world.View<aether::ui::UISelectable>().each([&](entt::entity ent, aether::ui::UISelectable& s) { s.focused = (aether::World::FromEntt(ent) == e); });
	}
	if (auto* box = world.TryGet<aether::ui::UITextBox>(e))
	{
		box->pendingEdit = true;
	}
	});
}

// True if a UISlider, UIToggle or UITextBox on this entity changed by user input this frame.
AE_SCRIPT_API std::int32_t aether_ui_was_changed(std::uint32_t id)
{
	return SafeExport([&] -> std::int32_t
	{
	auto& world = ActiveWorld();
	const aether::Entity e{id};
	if (const auto* s = world.TryGet<aether::ui::UISlider>(e); s != nullptr && s->changed)
	{
		return 1;
	}
	if (const auto* t = world.TryGet<aether::ui::UIToggle>(e); t != nullptr && t->changed)
	{
		return 1;
	}
	if (const auto* b = world.TryGet<aether::ui::UITextBox>(e); b != nullptr && b->changed)
	{
		return 1;
	}
	return 0;
	});
}

// ── Custom-shader effects (UIEffect, drawn by their own pipeline) ─────────────────
AE_SCRIPT_API std::uint32_t aether_ui_create_effect(std::uint32_t canvas, const char* shader)
{
	return SafeExport([&] -> std::uint32_t
	{
	auto& world = ActiveWorld();
	return aether::ui::CreateEffectEntity(world, ResolveCanvas(world, canvas), shader != nullptr ? shader : "").id;
	});
}

AE_SCRIPT_API void aether_ui_set_effect_params(std::uint32_t id, Vec4 params)
{
	SafeExport([&] -> void
	{
	if (auto* fx = ActiveWorld().TryGet<aether::ui::UIEffect>(aether::Entity{id}))
	{
		fx->params = ToGlm(params);
	}
	});
}

AE_SCRIPT_API void aether_ui_set_effect_colors(std::uint32_t id, Vec4 color0, Vec4 color1)
{
	SafeExport([&] -> void
	{
	if (auto* fx = ActiveWorld().TryGet<aether::ui::UIEffect>(aether::Entity{id}))
	{
		fx->color0 = ToGlm(color0);
		fx->color1 = ToGlm(color1);
	}
	});
}

AE_SCRIPT_API void aether_ui_set_effect_sort_order(std::uint32_t id, int sortOrder)
{
	SafeExport([&] -> void
	{
	if (auto* fx = ActiveWorld().TryGet<aether::ui::UIEffect>(aether::Entity{id}))
	{
		fx->sortOrder = sortOrder;
	}
	});
}

// UIMaterial: a custom fragment shader on the element's own draw (glyph/quad-masked). set_material
// get-or-adds so a script can apply a shader to any UI element at runtime.
AE_SCRIPT_API void aether_ui_set_material(std::uint32_t id, const char* shader)
{
	SafeExport([&] -> void
	{
	auto& world = ActiveWorld();
	const aether::Entity e{id};
	// Get-or-add: the add half must not emplace onto a fabricated or destroyed id.
	if (!EntityAlive(id))
	{
		return;
	}
	auto& mat = world.Has<aether::ui::UIMaterial>(e) ? world.Get<aether::ui::UIMaterial>(e) : world.Emplace<aether::ui::UIMaterial>(e);
	mat.shader = shader != nullptr ? shader : "";
	});
}

AE_SCRIPT_API void aether_ui_set_material_params(std::uint32_t id, Vec4 params)
{
	SafeExport([&] -> void
	{
	if (auto* mat = ActiveWorld().TryGet<aether::ui::UIMaterial>(aether::Entity{id}))
	{
		mat->params = ToGlm(params);
	}
	});
}

AE_SCRIPT_API void aether_ui_set_material_colors(std::uint32_t id, Vec4 color0, Vec4 color1)
{
	SafeExport([&] -> void
	{
	if (auto* mat = ActiveWorld().TryGet<aether::ui::UIMaterial>(aether::Entity{id}))
	{
		mat->color0 = ToGlm(color0);
		mat->color1 = ToGlm(color1);
	}
	});
}

// frame's layout pass. Useful for placing things relative to an element.
AE_SCRIPT_API Vec4 aether_ui_get_rect(std::uint32_t id)
{
	return SafeExport([&] -> Vec4
	{
	const auto* r = ActiveWorld().TryGet<aether::ui::UIRect>(aether::Entity{id});
	if (r == nullptr)
	{
		return Vec4{};
	}
	return {r->resolvedRect.x, r->resolvedRect.y, r->resolvedRect.z, r->resolvedRect.w};
	});
}

// layout resolves each frame, so this reflects the current on-screen position.
AE_SCRIPT_API std::int32_t aether_ui_contains_point(std::uint32_t id, Vec2 pt)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto* r = ActiveWorld().TryGet<aether::ui::UIRect>(aether::Entity{id});
	if (r == nullptr)
	{
		return 0;
	}
	return aether::ui::UiHitTest(*r, {pt.x, pt.y}) ? 1 : 0; // as drawn: rotation and clip included
	});
}

// ── Mouse pointer ─────────────────────────────────────────────────────────────
// The engine draws the pointer (see ui::CursorService) and the project configures it in
// ProjectSettings.toml. These are only for games that need MORE than one pointer - a pen while
// drawing, an arrow in menus - or that want it out of the way while they draw their own marker.

namespace
{
	aether::ui::CursorService* Cursor()
	{
		auto* services = ActiveContext().services;
		return services != nullptr ? services->TryGet<aether::ui::CursorService>() : nullptr;
	}
} // namespace

AE_SCRIPT_API void aether_cursor_set_visible(std::int32_t visible)
{
	SafeExport([&] -> void
	{
	if (auto* cursor = Cursor())
	{
		cursor->SetVisible(visible != 0);
	}
	});
}

AE_SCRIPT_API std::int32_t aether_cursor_get_visible()
{
	return SafeExport([&] -> std::int32_t
	{
	auto* cursor = Cursor();
	return cursor != nullptr && cursor->IsVisible() ? 1 : 0;
	});
}

AE_SCRIPT_API std::int32_t aether_cursor_enabled()
{
	return SafeExport([&] -> std::int32_t
	{
	auto* cursor = Cursor();
	return cursor != nullptr && cursor->IsEnabled() ? 1 : 0;
	});
}

AE_SCRIPT_API void aether_cursor_set_look(const char* texture, float hotspotX, float hotspotY, float size, std::int32_t pixelArt)
{
	SafeExport([&] -> void
	{
	if (auto* cursor = Cursor())
	{
		cursor->SetLook({
		        .texture = texture != nullptr ? texture : "",
		        .hotspot = {hotspotX, hotspotY},
		        .size = size,
		        .pixelArt = pixelArt != 0,
		});
	}
	});
}

AE_SCRIPT_API void aether_cursor_reset()
{
	SafeExport([&] -> void
	{
	if (auto* cursor = Cursor())
	{
		cursor->Reset();
	}
	});
}
