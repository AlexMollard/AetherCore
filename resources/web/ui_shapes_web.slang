// Batched UI shape shader.
// One indirect-instanced draw emits rectangles/circles/lines/textured-rects/SDF-glyphs/SDF shapes
// from a device-addressable command buffer. The shading itself is include/UiShading.slangh,
// shared with the Vulkan build (src/shaders/ui_shapes.slang); this file only binds it.

// Byte-for-byte with DrawCommandData in src/shaders/include/UIStructs.slangh (112 bytes).
struct DrawCommandData { float4 data0; float4 data1; float4 color; float4 clipRect; uint type; int layer; uint textureSlot; uint flags; uint4 data2; uint4 data3; };
#include "../../src/shaders/include/UiVertexOut.slangh"
#include "../../src/shaders/text_curves.slangh"
#include "../../src/shaders/include/UiShading.slangh"

[[vk::binding(0, 0)]] ConstantBuffer<float4> g_screenSize;
[[vk::binding(1, 0)]] StructuredBuffer<DrawCommandData> g_commands;
[[vk::binding(2, 0)]] Texture2D g_colorTexture;
[[vk::binding(3, 0)]] SamplerState g_linearSampler;
[[vk::binding(4, 0)]] Texture2D g_curveTexture;
struct UiParameters { float4 rect; float4 params; float4 color0; float4 color1; };
[[vk::binding(5, 0)]] ConstantBuffer<UiParameters> g_uiParameters;

float2 UiHostImageUv(VSOutput input)
{
    // One image is bound per draw, so the size query is safe for every command.
    uint imageWidth, imageHeight;
    g_colorTexture.GetDimensions(imageWidth, imageHeight);
    const float2 texSize = float2(max(imageWidth, 1u), max(imageHeight, 1u));
    const float2 snappedUv = (floor(input.texUV * texSize) + 0.5) / texSize;
    return (input.flags & 1u) != 0u ? snappedUv : input.texUV;
}

float4 UiHostSampleImage(VSOutput input, float2 uv, float2 uvDx, float2 uvDy)
{
    return g_colorTexture.SampleGrad(g_linearSampler, uv, uvDx, uvDy);
}

float UiHostGlyphCoverage(VSOutput input, float2 glyphLocal, float2 pixelSize)
{
    // One curve texture is bound per draw.
    uint texWidth, texHeight;
    g_curveTexture.GetDimensions(texWidth, texHeight);
    return GlyphCoverage(
        g_curveTexture, texWidth, glyphLocal, pixelSize,
        uint(input.glyphBands.x), uint(input.glyphBands.y), uint(input.glyphBands.z));
}

[shader("vertex")]
VSOutput vertexMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    return UiShapeVertex(g_commands[instanceId], vertexId, g_screenSize.xy, true);
}

[shader("fragment")]
float4 fragmentMain(VSOutput input) : SV_Target0
{
    return UiShadeFragment(input);
}
