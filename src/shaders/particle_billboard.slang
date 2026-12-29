#include "include/DevicePointer.slangh"
#include "include/FrameConstants.slangh"
#include "include/ParticleBillboard.slangh"

[[vk::binding(0, 0)]] Texture2D g_textures[];
[[vk::binding(1, 0)]] SamplerState g_linearSampler;

struct BillboardPush
{
    DevicePtr<FrameConstantsData> frameConstants;
    DevicePtr<GpuBillboardParticle> instances;
    uint instanceOffset;
    uint padding;
};

[[vk::push_constant]] BillboardPush pc;

struct VSOutput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float4 color : TEXCOORD1;
    nointerpolation uint textureIndex : TEXCOORD2;
    nointerpolation uint displaySpace : TEXCOORD3;
    float3 viewPos : TEXCOORD4;            // view-space position of this point on the quad
    float2 ball : TEXCOORD5;               // unrotated quad position, -1..1 (lit shading)
    nointerpolation float size : TEXCOORD6;
    nointerpolation uint lit : TEXCOORD7;
};

[shader("vertex")]
VSOutput vertexMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    const float2 corners[6] = {
        float2(0.0, 0.0), float2(1.0, 0.0), float2(1.0, 1.0),
        float2(0.0, 0.0), float2(1.0, 1.0), float2(0.0, 1.0),
    };
    const GpuBillboardParticle p = pc.instances.Ptr()[pc.instanceOffset + instanceId];
    FrameConstantsData* frame = pc.frameConstants.Ptr();
    const float2 corner = corners[vertexId % 6u];

    // Centre in view space, expand on the view plane there, then project. Working in view
    // space makes the billboarding exact without depending on the view matrix's storage
    // layout: +x is screen right and +y is screen up by definition.
    const float3 centreView = mul(frame->view, float4(p.positionSize.xyz, 1.0)).xyz;
    float2 local = (corner - 0.5) * p.positionSize.w;
    const float radians = p.rotationDegrees * 3.14159265 / 180.0;
    const float s = sin(radians);
    const float c = cos(radians);
    local = float2(local.x * c - local.y * s, local.x * s + local.y * c);
    const float4 clip = mul(frame->proj, float4(centreView + float3(local, 0.0), 1.0));

    VSOutput output;
    output.position = clip;
    // uvRect is in image space (origin top-left, v down); quad corners are view space
    // (+y up). Flip v so the top of the image lands on the top of the quad.
    output.uv = lerp(p.uvRect.xy, p.uvRect.zw, float2(corner.x, 1.0 - corner.y));
    output.color = p.color;
    output.textureIndex = p.textureIndex;
    output.displaySpace = (p.blendMode & kBillboardDisplaySpace) != 0u ? 1u : 0u;
    output.viewPos = centreView + float3(local, 0.0);
    output.ball = (corner - 0.5) * 2.0;
    output.size = p.positionSize.w;
    output.lit = (p.blendMode & kBillboardLit) != 0u ? 1u : 0u;
    return output;
}

// Soft particles: fade a quad out over the last stretch in front of the opaque scene, so a
// puff sitting on the ground (or a wall) blends into it instead of showing a hard cut line.
// The fade distance follows the particle size (small sparks stay crisp), capped small so HUD
// sparkles, twinkles and trails that never touch geometry are unchanged.
static const float kSoftFraction = 0.25;
static const float kSoftMax = 0.6;

float SoftFade(float4 svPosition, float3 viewPos, float size)
{
    FrameConstantsData* frame = pc.frameConstants.Ptr();
    const ResourceEntry depthEntry = LoadResourceEntry(frame->resourceTableAddr, kFrameResourceId_SceneDepth);
    if (depthEntry.type != kResourceTypeBindlessTexture || depthEntry.address == 0xFFFFFFFFu || depthEntry.width == 0u || depthEntry.height == 0u)
    {
        return 1.0;
    }
    const int2 texel = clamp(int2(svPosition.xy), int2(0, 0), int2(depthEntry.width - 1u, depthEntry.height - 1u));
    const float sceneDepth = g_textures[uint(depthEntry.address)].Load(int3(texel, 0)).r;
    const float2 ndc = (float2(texel) + 0.5) / float2(depthEntry.width, depthEntry.height) * 2.0 - 1.0;
    float4 sceneWorld = mul(frame->invViewProj, float4(ndc, sceneDepth, 1.0));
    sceneWorld.xyz /= max(sceneWorld.w, 1e-6);
    const float range = clamp(size * kSoftFraction, 0.02, kSoftMax);
    return saturate((distance(frame->cameraWorldPos.xyz, sceneWorld.xyz) - length(viewPos)) / range);
}

// Sun-lit ball: the quad is shaded as a sphere lit by the scene's sun with wrap lighting, a
// sky-tinted shadow side and a warm rim where the sun is behind it. The lights only tint (a
// quarter of their hue): the sun colour here is a saturated sunset orange that would dye every
// puff, and the smoke must keep its keyed colour (the nitro's stays green).
#include "include/ParticleLightingMath.slangh"
float3 LitBall(float2 ball)
{
	FrameConstantsData* frame = pc.frameConstants.Ptr();
	const float3 sunView = normalize(mul(frame->view, float4(normalize(frame->sunDirectionIntensity.xyz), 0.0)).xyz);
	return SharedParticleLitBall(ball, sunView, frame->sunColor.rgb, frame->skyZenithColor.rgb);
}

[shader("fragment")]
float4 fragmentMain(VSOutput input) : SV_Target0
{
    // The disc's particle pages (128 px) are chunky pixel art drawn point-sampled on the
    // PS2: snap to texel centres so the shared linear sampler cannot blur them. Larger,
    // purpose-made effect atlases filter smoothly.
    uint width, height;
    g_textures[input.textureIndex].GetDimensions(width, height);
    const float2 texSize = float2(max(width, 1u), max(height, 1u));
    const float2 uv = width <= 128u ? (floor(input.uv * texSize) + 0.5) / texSize : input.uv;
    float4 texel = g_textures[input.textureIndex].Sample(g_linearSampler, uv);
    // Both blends weight the source by its alpha (additive is Cs*As + Cd), so an empty texel adds
    // nothing: skip the depth read and the blend for the bare corners of every quad.
    if (texel.a * input.color.a < 1.0 / 255.0)
    {
        discard;
    }
    texel.a *= SoftFade(input.position, input.viewPos, input.size);
    if (input.lit != 0u)
    {
        texel.rgb *= LitBall(input.ball);
    }
    if (input.displaySpace == 0u)
    {
        // A small particle drifting into the lens fades out, or a petal fills the screen as a jagged blob.
        const float nearFade = min(input.size * 8.0, 0.8);
        texel.a *= smoothstep(nearFade * 0.4, nearFade, length(input.viewPos));
        return texel * input.color; // linear, into the scene HDR colour
    }
    // Display space (drawn after the tonemap into the gamma-encoded LDR target): modulate
    // texel by colour in gamma space and clamp, as the PS2 GS does, so colours above 1
    // brighten dim page art and the blend below also happens in gamma space. 2.2 matches
    // the tonemap's own encode.
    const float3 gammaTexel = pow(max(texel.rgb, 0.0), 1.0 / 2.2);
    return float4(saturate(gammaTexel * input.color.rgb), texel.a * input.color.a);
}
