// What the interface is made of ("ui_skin"): black iron and brass, a ledger's pages, ink and wax. One
// material for every surface, so a button is a thing in the parish and not a box over it.
//
//   color0.x = which surface (UiKit.Skin and SKINS in generate_scenes.py)   color0.y = seed for the paper
//   color1   = the accent: what the brass is tinted by, a rule's ink, a seal's wax
//
// The element's own colour is the surface's colour, so scripts go on lighting and dimming
// buttons exactly as they do any other. Text on the same element is drawn as text.

[[vk::binding(0, 0)]] Texture2D g_textures[];
[[vk::binding(1, 0)]] SamplerState g_linearSampler;

#include "include/UiVertexOut.slangh"
#include "text_curves.slangh"

struct ShapesPush
{
    float4   screenSize;
    uint64_t commandData;
    uint     pad0;
    uint     pad1;
    float4   params;
    float4   color0;
    float4   color1;
};

[[vk::push_constant]] ShapesPush pc;

static const uint kShapeGlyph = 4;
static const int kIron = 0, kBook = 1, kEntry = 2, kStroke = 3, kTablet = 4, kLintel = 5, kShade = 6, kWax = 7, kSlip = 8;

float hash21(float2 p)
{
    p = frac(p * float2(123.34, 345.45));
    p += dot(p, p + 34.345);
    return frac(p.x * p.y);
}

float vnoise(float2 p)
{
    const float2 i = floor(p);
    const float2 f = frac(p);
    const float2 u = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(hash21(i), hash21(i + float2(1, 0)), u.x),
                lerp(hash21(i + float2(0, 1)), hash21(i + float2(1, 1)), u.x), u.y);
}

float fbm(float2 p)
{
    float s = 0.0, a = 0.5;
    for (int i = 0; i < 4; ++i) { s += a * vnoise(p); p = p * 2.03 + 17.0; a *= 0.5; }
    return s;
}

float Box(float2 p, float2 half)
{
    const float2 q = abs(p) - half;
    return max(q.x, q.y);
}

// ── Ironwork ─────────────────────────────────────────────────────────────────────────
// Flat black plate and two fine lines of brass. The shapes do the talking: a pointed end for
// anything pressed, a notched corner for anything read.

static const float3 kBrass = float3(0.74, 0.60, 0.36);

float Line(float d, float width)
{
    return smoothstep(width * 0.5 + 0.6, width * 0.5 - 0.4, abs(d));
}

float Diamond(float2 p, float r)
{
    return smoothstep(0.7, -0.7, (abs(p.x) + abs(p.y) - r) * 0.7071);
}

float Lozenge(float2 p, float2 half)
{
    const float2 a = abs(p);
    return max(a.y - half.y, (a.x - half.x + a.y * 0.62) * 0.85);
}

float Plate(float2 p, float2 half, float notch)
{
    return max(Box(p, half), notch - length(abs(p) - half));
}

float4 Iron(float2 p, float2 half, int kind, float4 tint)
{
    const float up = p.y / half.y;
    float3 col = tint.rgb * (1.0 - up * 0.32) * (0.97 + 0.06 * vnoise(p * 0.9));
    // Brass is brighter on whatever is brighter: hover and focus light the frame with the plate.
    const float lit = 0.55 + saturate(dot(tint.rgb, float3(0.33, 0.34, 0.33)) * 2.6);
    const float3 brass = lerp(kBrass, pc.color1.rgb, pc.color1.a) * lit;

    if (kind == kLintel)
    {
        const float foot = half.y - p.y;
        col = lerp(col, brass, Line(foot - 9.0, 1.6) * 0.95 + Line(foot - 4.0, 1.0) * 0.45);
        const float2 boss = float2(abs(p.x) - half.x + 24.0, foot - 9.0);
        col = lerp(col, tint.rgb * 0.5, Diamond(boss, 11.0));
        col = lerp(col, brass, Diamond(boss, 7.0));
        return float4(col, tint.a * smoothstep(0.0, 1.0, foot - 2.0));
    }

    const float2 body = half - 1.5;
    const bool tablet = kind == kTablet;
    const float d = tablet ? Plate(p, body, 16.0) : Lozenge(p, body);
    col = lerp(col, brass, Line(d + 1.8, 1.6) * 0.95 + Line(d + 6.5, 1.0) * 0.38);
    const float2 stud = tablet ? abs(p) - body + 6.5 : float2(abs(p.x) - body.x + body.y * 0.62 + 8.0, p.y);
    if (!tablet)
    {
        col = lerp(col, brass, Diamond(stud, 4.5));
    }
    float alpha = tint.a * smoothstep(0.6, -0.6, d);
    if (tablet)
    {
        // A stud floating in each notch.
        const float dot_ = Diamond(stud, 4.5);
        col = lerp(col, brass, dot_);
        alpha = max(alpha, dot_ * tint.a);
    }
    return float4(col, alpha);
}

// ── The ledger ───────────────────────────────────────────────────────────────────────

float3 Paper(float2 p, float3 tint, float seed)
{
    const float cloud = fbm(p * 0.006 + seed) - 0.5;
    const float fibre = vnoise(p * float2(0.08, 1.1) + seed) - 0.5;
    return tint * (1.03 + cloud * 0.20 + fibre * 0.030);
}

/// The printed border every page carries: a rule, a hairline inside it, and a diamond at each corner.
float Border(float2 p, float2 half, float inset)
{
    const float d = Box(p, half - inset);
    const float2 corner = abs(p) - half + inset;
    const float near = Diamond(corner, 13.0);
    float ink = max(Line(d, 1.5) * 0.85, Line(d + 5.0, 1.0) * 0.55) * (1.0 - near);
    return max(ink, Diamond(corner, 7.0) * 0.9);
}

float4 Book(float2 p, float2 half, float4 tint)
{
    // Boards first, then the page lying on them.
    const float hide = fbm(p * 0.09) * 0.7 + vnoise(p * 0.6) * 0.3;
    float3 col = float3(0.125, 0.050, 0.042) * (0.70 + hide * 0.60);
    const float2 leaf = half - float2(12.0, 10.0);
    const float in_ = -Box(p, leaf);
    if (in_ > 0.0)
    {
        col = Paper(p, tint.rgb, 1.0);
        if (in_ < 4.0) { col *= 0.62 + 0.30 * step(0.5, frac(in_ / 2.0)); }
        col *= 1.0 - 0.34 * smoothstep(70.0, 0.0, in_);
        col = lerp(col, pc.color1.rgb, Border(p, leaf, 14.0) * pc.color1.a);
    }
    else
    {
        col *= 0.55 + 0.45 * saturate(-in_ / 5.0);
        col = lerp(col, kBrass * 0.55, Line(in_ + 6.0, 1.0) * 0.7);
    }
    return float4(col, tint.a);
}

float4 Slip(float2 p, float2 half, float seed, float4 tint)
{
    const float2 leaf = half - 2.0;
    const float d = Box(p, leaf);
    float3 col = Paper(p, tint.rgb, seed) * (1.0 - 0.30 * smoothstep(-50.0, 0.0, d));
    col = lerp(col, float3(0.055, 0.032, 0.024), Border(p, leaf, 9.0));
    return float4(col, tint.a * smoothstep(0.6, -0.6, d));
}

// ── Ink ──────────────────────────────────────────────────────────────────────────────

float4 Over(float4 top, float4 under)
{
    const float a = top.a + under.a * (1.0 - top.a);
    return float4((top.rgb * top.a + under.rgb * under.a * (1.0 - top.a)) / max(a, 1e-4), a);
}

float4 Entry(float2 p, float2 half, float4 tint)
{
    const float wash = smoothstep(0.0, -5.0, Box(p, half - 3.0));
    const float rule = Line(half.y - p.y - 2.5, 1.1) * smoothstep(half.x, half.x - 40.0, abs(p.x));
    return Over(float4(pc.color1.rgb, rule * 0.50), float4(tint.rgb, tint.a * wash));
}

/// The word that is chosen, reversed out of a pointed bar; otherwise only the word, or its outline.
float4 Stroke(float2 p, float2 half, float4 tint)
{
    const float d = Lozenge(p, half - 2.0);
    const float bar = smoothstep(0.6, -0.6, d);
    const float3 col = lerp(tint.rgb, tint.rgb * 0.4 + kBrass * 0.6, Line(d + 4.5, 1.0) * 0.8);
    return Over(float4(col, tint.a * bar), float4(pc.color1.rgb, Line(d + 1.0, 1.2) * pc.color1.a));
}

// ── Sealing wax, pressed with the parish mark ─────────────────────────────────────────

float WaxHeight(float2 q)
{
    const float r = length(q);
    const float a = atan2(q.y, q.x);
    float h = smoothstep(0.98, 0.72, r + 0.05 * sin(a * 3.0 + 1.0) + 0.03 * sin(a * 7.0));
    h -= 0.45 * smoothstep(0.70, 0.62, r);
    h += 0.35 * smoothstep(0.05, 0.02, abs(r - 0.42));
    h += 0.35 * smoothstep(0.05, 0.02, min(abs(q.x), abs(q.y + 0.10))) * step(r, 0.42);
    return h;
}

float4 Wax(float2 p, float2 half, float4 tint)
{
    const float2 q = p / min(half.x, half.y);
    const float h = WaxHeight(q);
    const float2 slope = float2(WaxHeight(q + float2(0.03, 0)) - h, WaxHeight(q + float2(0, 0.03)) - h);
    const float light = dot(slope, float2(0.45, 0.9));
    const float r = length(q);
    const float a = atan2(q.y, q.x);
    const float cover = smoothstep(0.97, 0.91, r + 0.05 * sin(a * 3.0 + 1.0) + 0.03 * sin(a * 7.0));
    const float3 col = pc.color1.rgb * (0.95 + light * 2.4) + pow(saturate(light * 2.2), 3.0) * 0.35;
    return float4(saturate(col), cover * tint.a);
}

[shader("fragment")]
float4 fragmentMain(VSOutput input) : SV_Target0
{
    UiClipDiscard(input);

    if (input.type == kShapeGlyph)
    {
        Texture2D curves = g_textures[NonUniformResourceIndex(input.textureSlot)];
        uint w, h;
        curves.GetDimensions(w, h);
        const float cover = GlyphCoverage(curves, w, float2(input.local.x * 0.5 + 0.5, 0.5 - input.local.y * 0.5),
            1.0 / max(input.localScale, float2(1e-4, 1e-4)),
            uint(input.glyphBands.x), uint(input.glyphBands.y), uint(input.glyphBands.z));
        return float4(input.color.rgb, input.color.a * cover);
    }

    // Everything is measured in canvas units, so a line is as heavy at 4K as it is at 1080.
    const float unit = max(pc.screenSize.y / 1080.0, 0.25);
    const float2 half = input.localScale * 0.5 / unit;
    const float2 p = input.local * half;
    const int kind = int(pc.color0.x + 0.5);
    const float seed = pc.color0.y;
    const float4 tint = input.color;

    switch (kind)
    {
        case kBook:   return Book(p, half, tint);
        case kEntry:  return Entry(p, half, tint);
        case kStroke: return Stroke(p, half, tint);
        case kShade:  return float4(tint.rgb, tint.a * smoothstep(1.0, 0.15, length(input.local)));
        case kWax:    return Wax(p, half, tint);
        case kSlip:   return Slip(p, half, seed, tint);
        default:      return Iron(p, half, kind, tint);
    }
}
