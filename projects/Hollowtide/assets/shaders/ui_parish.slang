// The parish itself ("ui_parish", a UIMaterial on a full-canvas image).
//
// Above the horizon it shows the painted sky (tools/paint_parish.py) with cloud and mist moving
// over it. Below, a flooded floor of flagstones: the tide is in, so the sky lies in it upside
// down, broken by ripples, with the stones showing through near the viewer.
//
//   params = (time, dread 0..1, shake 0..1, wave A)
//   color0 = the void (the ramp's darkest)   color1 = dread, for the souring
//
// Waves A, B and C live in params.w, color0's ALPHA and color1's ALPHA: only the rgb of either
// colour is ever read as a colour. Each packs an origin, a weight and a progress into one float
// (see Unwave), and a front can stand for up to eight purchases.

[[vk::binding(0, 0)]] Texture2D g_textures[];
[[vk::binding(1, 0)]] SamplerState g_linearSampler;

#include "include/UiVertexOut.slangh"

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
    for (int i = 0; i < 4; ++i) { s += a * vnoise(p); p *= 2.03; a *= 0.5; }
    return s;
}

/// Unpack a wave slot into (origin, progress, weight). This and Layout.PackWave are one format
/// in two places, so a change to either is a change to both.
float3 Unwave(float packed)
{
    const float scaled = saturate(packed) * 256.0;
    const float high = floor(scaled);
    const float weight = floor(fmod(high, 8.0)) + 1.0;
    const float origin = floor(high / 8.0) / 31.0;
    return float3(origin, frac(scaled), weight);
}

// The one ramp, mirrored from scripts/Palette.cs.
float3 Ramp(float t)
{
    const float3 ink   = float3(0.027, 0.031, 0.043);
    const float3 slate = float3(0.082, 0.094, 0.122);
    const float3 stone = float3(0.137, 0.157, 0.200);
    const float3 ash   = float3(0.227, 0.255, 0.314);
    const float3 bone  = float3(0.431, 0.463, 0.525);
    t = saturate(t);
    if (t < 0.25) { return lerp(ink,   slate, t / 0.25); }
    if (t < 0.50) { return lerp(slate, stone, (t - 0.25) / 0.25); }
    if (t < 0.75) { return lerp(stone, ash,   (t - 0.50) / 0.25); }
    return lerp(ash, bone, (t - 0.75) / 0.25);
}

/// One rolling front crossing the water toward the viewer, or nothing if the slot is idle.
float3 WaveLight(float packed, float2 uv, float horizon)
{
    const float3 w = Unwave(packed);
    const float wave = w.y;
    if (wave <= 0.0)
    {
        return float3(0.0);
    }
    const float heft = 1.0 + 0.42 * log2(w.z);
    const float front = horizon + (1.0 - horizon) * wave * wave;
    const float width = (0.010 + wave * 0.045) * (0.85 + 0.15 * w.z);
    const float lane = 0.12 + 0.88 * smoothstep(0.42, 0.0, abs(uv.x - w.x));
    const float bend = (vnoise(float2(uv.x * 26.0, wave * 5.0)) - 0.5) * 0.02 * wave;
    const float band = smoothstep(width, 0.0, abs(uv.y + bend - front)) * step(horizon, uv.y);
    float3 col = float3(0.30, 0.78, 0.62) * band * lane * (1.0 - wave) * 0.60 * heft;
    col += float3(0.10, 0.26, 0.24) * smoothstep(front + 0.16, front, uv.y) * step(horizon, uv.y) * lane * (1.0 - wave) * 0.45;
    return col;
}

float3 Sky(uint slot, float2 uv)
{
    // Shadows opened up: the painting is judged on its own, and here it sits beside lit panels.
    return pow(g_textures[NonUniformResourceIndex(slot)].SampleLevel(g_linearSampler, saturate(uv), 0.0).rgb, 0.74);
}

[shader("fragment")]
float4 fragmentMain(VSOutput input) : SV_Target0
{
    UiClipDiscard(input);

    const float time = pc.params.x;
    const float dread = saturate(pc.params.y);
    const float shake = saturate(pc.params.z);
    const float aspect = input.localScale.x / max(input.localScale.y, 1.0);

    float2 uv = input.local * 0.5 + 0.5;
    uv.x += sin(time * 41.0) * 0.004 * shake;
    uv.y += cos(time * 37.0) * 0.004 * shake;

    const float horizon = 0.62;
    const float x = uv.x * aspect;
    float3 col;

    if (uv.y < horizon)
    {
        const float h = uv.y / horizon;
        col = Sky(input.textureSlot, float2(uv.x, h));

        // Cloud crossing overhead, and mist lying among the graves.
        const float cloud = smoothstep(0.42, 0.80, fbm(float2(x * 1.3 + time * 0.014, h * 4.5)));
        col *= 1.0 - cloud * 0.26 * smoothstep(1.0, 0.35, h);
        const float mist = fbm(float2(x * 2.4 - time * 0.035, h * 7.0 + time * 0.012));
        const float low = smoothstep(0.70, 1.0, h);
        col = lerp(col, float3(0.17, 0.33, 0.39), low * smoothstep(0.25, 0.85, mist) * 0.62);
    }
    else
    {
        const float d = max(uv.y - horizon, 0.0006);
        const float dist = 0.55 / d;
        const float2 plane = float2((uv.x - 0.5) * aspect * dist, dist);

        // Two trains of ripples. Their slope bends the reflection, more so close to.
        const float2 q = plane * float2(1.6, 0.9);
        const float r0 = vnoise(q * 2.1 + float2(time * 0.22, -time * 0.50));
        const float r1 = vnoise(q * 5.3 + float2(-time * 0.35, -time * 0.80));
        const float ripple = (r0 - 0.5) + (r1 - 0.5) * 0.5;
        const float2 bent = float2(uv.x + ripple * (0.006 + d * 0.045), 1.0 - (d * 1.42 + ripple * d * 0.32) / horizon);
        float3 mirror = Sky(input.textureSlot, bent) * 0.62;
        mirror += Sky(input.textureSlot, bent + float2(0.002, -0.012)) * 0.18;
        mirror += Sky(input.textureSlot, bent + float2(-0.002, 0.012)) * 0.18;

        // The flagstones under the water, laid in broken courses.
        const float2 stoneUv = plane * 3.4 + ripple * 0.10;
        const float course = floor(stoneUv.y);
        const float shift = fmod(abs(course), 2.0) < 1.0 ? 0.0 : 0.5;
        const float2 cell = float2(floor(stoneUv.x + shift), course);
        const float2 g = float2(frac(stoneUv.x + shift), frac(stoneUv.y));
        const float2 w = fwidth(stoneUv) * 1.2 + 0.018;
        const float2 edge = min(g, 1.0 - g);
        const float joint = min(smoothstep(0.0, w.x, edge.x), smoothstep(0.0, w.y, edge.y));
        const float wear = hash21(cell * 3.1) * 0.6 + fbm(stoneUv * 3.0) * 0.55;
        const float3 stone = float3(0.055, 0.085, 0.105) * (0.45 + wear) * (0.35 + 0.65 * joint);

        const float near = smoothstep(0.02, 0.34, d);
        col = mirror * lerp(0.92, 0.50, near) + stone * near;

        // Glints along the crests, strongest under the moon.
        const float crest = smoothstep(0.26, 0.42, ripple);
        const float path = exp(-abs(uv.x - 0.578) * 6.0);
        col += float3(0.42, 0.62, 0.66) * crest * path * (0.35 + 0.5 * near) * 0.55;

        const float haze = fbm(float2(uv.x * 5.0 - time * 0.03, uv.y * 14.0)) * saturate(1.0 - d * 8.0);
        col = lerp(col, float3(0.15, 0.29, 0.35), haze * 0.75);
    }

    col += WaveLight(pc.params.w, uv, horizon);
    col += WaveLight(pc.color0.a, uv, horizon);
    col += WaveLight(pc.color1.a, uv, horizon);

    // Dread turns the night to rust: the whole scene warms, and the edges close in.
    const float2 c = uv - 0.5;
    const float far = saturate(dot(c, c) * 2.6);
    const float light = dot(col, float3(0.30, 0.50, 0.20));
    const float3 rust = float3(1.55, 0.66, 0.46) * light * 1.25 + pc.color1.rgb * 0.05;
    col = lerp(col, rust, dread * dread * (0.55 + far * 0.45));

    // Lifted, so the night is blue and not black, and only the corners fall away.
    col *= (1.30 - 0.25 * dread) * (1.0 - saturate(dot(c, c) * 0.45));
    col += (hash21(input.position.xy) - 0.5) * 0.010;
    return float4(max(col, pc.color0.rgb * 0.5), 1.0);
}
