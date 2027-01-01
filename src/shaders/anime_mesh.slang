// Toon surface for characters: two flat bands with a tinted edge, lit by the same sun, sky and
// lamps as the PBR world around it.

[[vk::binding(0, 0)]] Texture2D g_textures[];
[[vk::binding(1, 0)]] SamplerState g_linearSampler;

#include "include/FrameConstants.slangh"
#include "include/RenderContracts.slangh"
#include "include/GpuMaterial.slangh"
#include "include/AnimeMaterial.slangh"
#include "include/Sky.slangh"
#include "include/HeightFog.slangh"
#include "include/DarknessVolume.slangh"
#include "include/ShadowSampling.slangh"
#include "include/DirectionalShadowCSM.slangh"
#include "include/LocalShadow.slangh"
#include "include/PBRUtilities.slangh"
#include "include/AnimeShading.slangh"
#include "include/SceneViewMode.slangh"
#define AETHER_VS_ANIME 1
#define AETHER_VS_VERTEX_OPACITY 1
#define AETHER_VS_SHADE_ANCHOR 1
#include "include/MeshVertex.slangh"
#include "include/DefaultVertex.slangh"

[[vk::push_constant]] DrawPushConstants pc;

float EyeDepth(FrameConstantsData* fc, float3 worldPos)
{
    return -mul(fc->view, float4(worldPos, 1.0)).z;
}

// Eye-space depth of the opaque scene where `worldPos` lands on screen; false off screen.
bool SceneEyeDepth(FrameConstantsData* fc, float3 worldPos, out float eyeDepth)
{
    eyeDepth = 0.0;
    const ResourceEntry entry = LoadResourceEntry(fc->resourceTableAddr, kFrameResourceId_SceneDepth);
    const float4 clip = mul(fc->viewProj, float4(worldPos, 1.0));
    if (entry.type != kResourceTypeBindlessTexture || uint(entry.address) == 0xFFFFFFFFu || clip.w <= 0.0)
    {
        return false;
    }
    const float2 uv = clip.xy / clip.w * 0.5 + 0.5;
    if (any(uv <= 0.0) || any(uv >= 1.0))
    {
        return false;
    }
    const float depth = g_textures[uint(entry.address)].Load(int3(int2(uv * float2(entry.width, entry.height)), 0)).r;
    const float4 scene = mul(fc->invViewProj, float4(clip.xy / clip.w, depth, 1.0));
    eyeDepth = EyeDepth(fc, scene.xyz / scene.w);
    return true;
}

// Fringe shadow on the face: one step toward the light through the depth buffer. A shadow map
// texel is wider than a lock of hair; this is as sharp as the hair itself.
float FringeVisibility(FrameConstantsData* fc, float3 worldPos, float3 sunDir)
{
    const float3 probe = worldPos + normalize(sunDir + float3(0.0, 0.6, 0.0)) * 0.03;
    float sceneDepth;
    if (!SceneEyeDepth(fc, probe, sceneDepth))
    {
        return 1.0;
    }
    const float gap = EyeDepth(fc, probe) - sceneDepth;
    return (gap > 0.004 && gap < 0.16) ? 0.0 : 1.0;
}

// Constant-width silhouette light: lit where the scene falls away just past the surface's edge.
float RimAmount(FrameConstantsData* fc, float3 worldPos, float3 normal, float width)
{
    const float3 viewNormal = mul(fc->view, float4(normal, 0.0)).xyz;
    const float2 edge = viewNormal.xy / max(length(viewNormal.xy), 1e-4);
    const float3 probe = worldPos + (fc->view[0].xyz * edge.x + fc->view[1].xyz * edge.y) * width;
    float sceneDepth;
    if (!SceneEyeDepth(fc, probe, sceneDepth))
    {
        return 0.0;
    }
    return smoothstep(0.04, 0.12, sceneDepth - EyeDepth(fc, worldPos));
}

// Normal-map frame from screen derivatives: imported characters often carry no tangents.
float3 ApplyNormalMap(float3 normal, float3 worldPos, float2 uv, uint slot, float strength)
{
    const float3 dpdx = ddx(worldPos);
    const float3 dpdy = ddy(worldPos);
    const float2 duvdx = ddx(uv);
    const float2 duvdy = ddy(uv);
    const float3 perpX = cross(dpdy, normal);
    const float3 perpY = cross(normal, dpdx);
    const float3 tangent = perpX * duvdx.x + perpY * duvdy.x;
    const float3 bitangent = perpX * duvdx.y + perpY * duvdy.y;
    const float scale = rsqrt(max(max(dot(tangent, tangent), dot(bitangent, bitangent)), 1e-20));
    float3 mapped = g_textures[slot].Sample(g_linearSampler, uv).xyz * 2.0 - 1.0;
    mapped.xy *= strength;
    return normalize(tangent * (scale * mapped.x) + bitangent * (scale * mapped.y) + normal * max(mapped.z, 0.05));
}

[shader("fragment")]
float4 fragmentMain(VSOutput input, bool isFrontFace : SV_IsFrontFace, out uint samples : SV_Coverage) : SV_Target0
{
    FrameConstantsData* fc = pc.frame.Ptr();
    samples = 0xFu;
    if (input.materialIndex == kNoTexture)
    {
        discard;
    }
    const GpuMaterial material = ((GpuMaterial*)(fc->materialBufferAddr))[input.materialIndex];
    const GpuAnimeMaterial anime = LoadAnimeMaterial(fc, input.materialIndex);
    const float2 uv = input.uv + fract(material.uvScroll * fc->elapsedTime);
    float4 baseColor = SampleAnimeBaseColor(fc, material, uv, input.vertexColor);
    if ((material.flags & kFlagAlphaMask) != 0u)
    {
        samples = CutoutSampleMask(baseColor.a);
    }
    if ((material.flags & kFlagModulateVertexColor) != 0u)
    {
        baseColor.a *= input.vertexOpacity;
    }

    const bool face = anime.role == kAnimeRoleFace;
    const bool eyes = anime.role == kAnimeRoleEyes;
    const float3 L = normalize(fc->sunDirectionIntensity.xyz);
    const float3 V = normalize(fc->cameraWorldPos.xyz - input.worldPos);
    const float3 geometric = normalize(input.worldNormal * (isFrontFace ? 1.0 : -1.0) + float3(0.0, 1e-6, 0.0));
    float3 N = geometric;
    if (material.normalSlot != kNoTexture && anime.normalStrength > 0.0 && !face && !eyes)
    {
        N = ApplyNormalMap(geometric, input.worldPos, uv, material.normalSlot, anime.normalStrength);
    }

    const float3 sun = AnimeSun(fc);
    const float3 ambient = AnimeAmbient(fc, geometric, L);
    const bool receives = (material.flags & kFlagNoReceiveShadows) == 0u;
    // The street shades a face as a whole: the edge of a wire's or a roof's shadow crossing it reads as a smear.
    const float openSky = receives ? AnimeEnvironmentVisibility(fc, face || eyes ? input.shadeAnchor : input.worldPos, L) : 1.0;

    float lit;
    if (eyes)
    {
        // Eyes keep their painted contrast: a flat share of the sun, never a terminator.
        lit = 0.8;
    }
    else if (face)
    {
        // The baker gives faces smooth proxy normals, and the light is flattened toward the
        // horizon, so the shade crosses the face as one clean shape instead of pooling in the
        // eye sockets and under the nose.
        const float3 flatLight = normalize(float3(L.x, L.y * 0.35, L.z) + float3(0.0, 1e-4, 0.0));
        lit = AnimeLitBand(anime, dot(N, flatLight), receives ? FringeVisibility(fc, input.worldPos, L) : 1.0);
    }
    else
    {
        float self = 1.0;
        if (receives)
        {
            const float shadow = SmoothDirectionalShadow(fc, input.worldPos + geometric * 0.012 + L * 0.01, 1.0);
            self = smoothstep(0.3, 0.7, shadow);
        }
        lit = AnimeLitBand(anime, dot(N, L), self);
    }

    float3 color = AnimeDiffuse(anime, baseColor.rgb, lit, openSky, sun, ambient);

    const float3 direct = sun * openSky;
    if (any(anime.highlight.rgb > 0.0) && !eyes)
    {
        const float size = saturate(anime.highlight.w);
        float glint;
        if (anime.role == kAnimeRoleHair)
        {
            // Angel ring: strands run down the head, so their highlight is a band across it.
            const float3 up = float3(0.0, 1.0, 0.0);
            const float3 strand = normalize(up - N * dot(up, N) + float3(1e-4, 0.0, 0.0));
            const float along = dot(strand, normalize(V + L * 0.35 + up * 0.55));
            const float streak = dot(baseColor.rgb, float3(0.333));
            const float halfWidth = 0.02 + size * 0.14 + (streak - 0.5) * 0.06;
            glint = (1.0 - smoothstep(halfWidth, halfWidth + 0.05, abs(along - 0.42))) * smoothstep(0.25, 0.75, dot(N, V)) * (0.3 + 0.7 * lit);
            if (material.emissiveSlot != kNoTexture)
            {
                // The artist painted where the highlight goes; it only brightens with the view.
                glint = g_textures[material.emissiveSlot].Sample(g_linearSampler, uv).r * smoothstep(0.1, 0.7, dot(N, V)) * (0.3 + 0.7 * lit);
            }
        }
        else
        {
            const float spec = pow(saturate(dot(N, normalize(V + L))), lerp(220.0, 14.0, size));
            glint = smoothstep(0.45, 0.6, spec) * lit;
        }
        color += anime.highlight.rgb * (direct + ambient * 0.35) * glint;
    }

    if (any(anime.rim.rgb > 0.0) && !eyes)
    {
        const float side = smoothstep(-0.35, 0.45, dot(N, L));
        const float grazing = smoothstep(0.35, 0.75, 1.0 - saturate(dot(N, V)));
        const float rim = RimAmount(fc, input.worldPos, geometric, anime.rim.w) * grazing;
        color += lerp(baseColor.rgb, float3(1.0), 0.35) * anime.rim.rgb * (direct * side + ambient * 0.25) * rim;
    }

    float3 local = float3(0.0);
    AccumulateTiledLocalLights(pc.tileHeaders, pc.tileLightIndices, pc.lightData, input.worldPos, geometric, V, float3(0.0), float3(1.0), 0.0, 1.0,
        fc, input.svPosition.xy, local, receives && !face && !eyes);
    color += baseColor.rgb * AnimeLampLight(local, direct, ambient);

    float3 emissive = material.emissiveFactor.rgb;
    if (material.emissiveSlot != kNoTexture)
    {
        emissive *= g_textures[material.emissiveSlot].Sample(g_linearSampler, uv).rgb;
    }
    color = ApplyAnimeAtmosphere(fc, color + emissive, input.worldPos, L);
    if (fc->viewMode != kSceneViewModeLit)
    {
        color = SceneViewModeColor(fc->viewMode, baseColor.rgb, N, 1.0, lit * openSky, input.worldPos, fc->cameraWorldPos.xyz);
    }
    return float4(color, (material.flags & kFlagAlphaBlend) != 0u ? saturate(baseColor.a) : 1.0);
}
