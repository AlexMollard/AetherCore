// Ink line: the mesh's back faces, pushed out along smoothed normals (DefaultVertex.slangh).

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
#include "include/PBRMath.slangh"
#include "include/OctNormal.slangh"
#include "include/AnimeShading.slangh"
#define AETHER_VS_ANIME 1
#define AETHER_VS_ANIME_OUTLINE 1
#include "include/MeshVertex.slangh"
#include "include/DefaultVertex.slangh"

[[vk::push_constant]] DrawPushConstants pc;

[shader("fragment")]
float4 fragmentMain(VSOutput input, out uint samples : SV_Coverage) : SV_Target0
{
    FrameConstantsData* fc = pc.frame.Ptr();
    samples = 0xFu;
    if (input.materialIndex == kNoTexture)
    {
        discard;
    }
    const GpuMaterial material = ((GpuMaterial*)(fc->materialBufferAddr))[input.materialIndex];
    const GpuAnimeMaterial anime = LoadAnimeMaterial(fc, input.materialIndex);
    const float4 baseColor = SampleAnimeBaseColor(fc, material, input.uv + fract(material.uvScroll * fc->elapsedTime), input.vertexColor);
    if ((material.flags & kFlagAlphaMask) != 0u)
    {
        samples = CutoutSampleMask(baseColor.a);
    }
    const float3 L = normalize(fc->sunDirectionIntensity.xyz);
    const float3 light = AnimeAmbient(fc, float3(0.0, 1.0, 0.0), L) + AnimeSun(fc) * (kAnimeShadeSun * max(AnimeEnvironmentVisibility(fc, input.worldPos, L), kAnimeBounce));
    return float4(ApplyAnimeAtmosphere(fc, baseColor.rgb * anime.outline.rgb * light, input.worldPos, L), 1.0);
}
