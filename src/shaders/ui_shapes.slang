// Batched UI shape shader.
// One indirect-instanced draw emits rectangles/circles/lines/textured-rects/SDF-glyphs/SDF shapes
// from a device-addressable command buffer. The shading itself is include/UiShading.slangh,
// shared with the WebGPU build (resources/web/ui_shapes_web.slang); this file only binds it.

#include "include/UIStructs.slangh"
#include "include/UiVertexOut.slangh"
#include "text_curves.slangh"
#include "include/UiShading.slangh"

// Bindless resources (set 0).
[[vk::binding(0, 0)]] Texture2D g_textures[];
[[vk::binding(1, 0)]] SamplerState g_linearSampler;

struct ShapesPush
{
    float4   screenSize; // .xy = viewport dimensions
    DevicePtr<DrawCommandData> commandData;
    uint     _pad0;
    uint     _pad1;
};

[[vk::push_constant]] ShapesPush pc;

float2 UiHostImageUv(VSOutput input)
{
    // Only a pixel-art TexturedRect touches its slot here: other commands may carry an invalid one.
    if (input.type != kShapeTexturedRect || (input.flags & 1u) == 0u)
    {
        return input.texUV;
    }
    // Pixel art: snap to texel centres so icons stay crisp under the shared linear sampler.
    uint width, height;
    g_textures[NonUniformResourceIndex(input.textureSlot)].GetDimensions(width, height);
    const float2 texSize = float2(max(width, 1u), max(height, 1u));
    return (floor(input.texUV * texSize) + 0.5) / texSize;
}

float4 UiHostSampleImage(VSOutput input, float2 uv, float2 uvDx, float2 uvDy)
{
    // Implicit derivatives, as before the shared include: Vulkan allows them here, and keeping
    // the call unchanged keeps textured output identical.
    return g_textures[NonUniformResourceIndex(input.textureSlot)].Sample(g_linearSampler, uv);
}

float UiHostGlyphCoverage(VSOutput input, float2 glyphLocal, float2 pixelSize)
{
    // NonUniformResourceIndex is REQUIRED here, not decorative: one batch draws glyphs
    // from every font on screen, so the slot varies between lanes of the same wave.
    // Indexing the heap without it is undefined, and what it does in practice is let one
    // lane's font win for the whole wave - text in font A rendered against font B's
    // curves, which reads as glyphs that are subtly wrong or missing entirely.
    Texture2D curveTexture = g_textures[NonUniformResourceIndex(input.textureSlot)];
    uint texWidth, texHeight;
    curveTexture.GetDimensions(texWidth, texHeight);
    return GlyphCoverage(
        curveTexture, texWidth, glyphLocal, pixelSize,
        uint(input.glyphBands.x), uint(input.glyphBands.y), uint(input.glyphBands.z));
}

[shader("vertex")]
VSOutput vertexMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    DrawCommandData* commands = pc.commandData.Ptr();
    return UiShapeVertex(commands[instanceId], vertexId, pc.screenSize.xy, false);
}

[shader("fragment")]
float4 fragmentMain(VSOutput input) : SV_Target0
{
    return UiShadeFragment(input);
}
