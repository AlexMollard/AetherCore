// One rite standing in the parish ("ui_rite", a UIMaterial on its rendered sprite).
//
// The sprite carries the moonlight and the ichor's own light (tools/render_rites.py). The only
// green in it IS ichor, so greenness is the mask this pulses while the rite works, flares when
// it delivers, and sours as dread rises.
//
//   params = (time, rite, growth 0..1, flare 0..1)   growth below 0: draw the reflection
//   color0 = tint for the structure                  color1 = the ichor, soured by dread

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

float4 Art(uint slot, float2 uv, float lod)
{
    const float2 inside = step(0.0, uv) * step(uv, 1.0);
    return g_textures[NonUniformResourceIndex(slot)].SampleLevel(g_linearSampler, saturate(uv), lod) * inside.x * inside.y;
}

float Ichor(float3 c)
{
    return saturate((c.g - max(c.r, c.b * 0.92)) * 3.2);
}

[shader("fragment")]
float4 fragmentMain(VSOutput input) : SV_Target0
{
    UiClipDiscard(input);

    const float time = pc.params.x;
    const float rite = pc.params.y;
    const bool mirrored = pc.params.z < 0.0;
    const float growth = saturate(mirrored ? -pc.params.z - 1.0 : pc.params.z);
    const float flare = saturate(pc.params.w);

    float2 uv = input.local * 0.5 + 0.5;
    const float below = uv.y;
    if (mirrored)
    {
        uv.y = 0.955 - uv.y;
        uv.x += sin(below * 46.0 - time * 2.1 + rite) * 0.016 * (0.25 + below)
              + sin(below * 19.0 - time * 1.2) * 0.012 * below;
    }

    const float4 art = Art(input.textureSlot, uv, 0.0);
    const float breath = 0.90 + 0.10 * sin(time * 1.7 + rite * 1.3);
    const float power = breath * (0.72 + growth * 0.38) + flare * 1.1;

    const float mask = Ichor(art.rgb);
    const float lum = dot(art.rgb, float3(0.25, 0.55, 0.20));
    const float3 soured = pc.color1.rgb * (lum * 1.55) + saturate(lum - 0.62) * 0.75;
    float3 col = lerp(art.rgb * pc.color0.rgb * 1.55, soured * power, mask);
    col += art.rgb * flare * 0.20;

    if (mirrored)
    {
        return float4(col * 0.75, art.a * 0.62 * smoothstep(0.92, 0.0, below)) * input.color.a;
    }

    // Light spilling into the air around the ichor, from a few wide taps.
    float halo = 0.0;
    for (int i = 0; i < 12; ++i)
    {
        const float a = float(i) * 2.39996;
        const float r = 0.030 + 0.012 * float(i);
        const float4 tap = Art(input.textureSlot, uv + float2(cos(a), sin(a)) * r, 0.0);
        halo += Ichor(tap.rgb) * tap.a * saturate(tap.g - 0.45) * (1.0 - float(i) / 14.0);
    }
    halo = halo * 0.16 * power;

    // A pool of dark where it meets the water.
    const float2 foot = (uv - float2(0.5, 0.935)) / float2(0.46, 0.045);
    const float pool = smoothstep(1.0, 0.1, length(foot)) * 0.55;

    const float glow = saturate(halo);
    const float3 rgb = col * art.a + pc.color1.rgb * glow * (1.0 - art.a * 0.55);
    const float alpha = max(art.a, max(pool, glow * 0.75));
    return float4(rgb / max(alpha, 1e-3), alpha);
}
