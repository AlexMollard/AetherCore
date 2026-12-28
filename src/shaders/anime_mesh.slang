[[vk::binding(0, 0)]] Texture2D g_textures[];
[[vk::binding(1, 0)]] SamplerState g_linearSampler;

#include "include/FrameConstants.slangh"
#include "include/RenderContracts.slangh"
#include "include/GpuMaterial.slangh"
#include "include/AnimeMaterial.slangh"
#include "include/ShadowSampling.slangh"
#include "include/DirectionalShadowCSM.slangh"
#define AETHER_VS_VERTEX_OPACITY 1
#include "include/MeshVertex.slangh"
#include "include/DefaultVertex.slangh"

[[vk::push_constant]] DrawPushConstants pc;

float SmoothBand(float value, float threshold, float softness)
{
    return smoothstep(threshold - softness, threshold + softness, value);
}

[shader("fragment")]
float4 fragmentMain(VSOutput input, bool isFrontFace : SV_IsFrontFace) : SV_Target0
{
    FrameConstantsData* fc = pc.frame.Ptr();
    GpuMaterial* materials = (GpuMaterial*)(fc->materialBufferAddr);
    GpuAnimeModuleData* animeModule = (GpuAnimeModuleData*)pc.moduleData.Ptr();
    if (input.materialIndex == kNoTexture || pc.moduleData.addr == 0uL)
    {
        discard;
    }

    const GpuMaterial material = materials[input.materialIndex];
    const GpuAnimeMaterial anime = animeModule->materials[input.materialIndex];
    const GpuAnimeFrameSettings frameSettings = animeModule->settings;
    float2 uv = input.uv + fract(material.uvScroll * fc->elapsedTime);
    float4 baseColor = material.baseColorFactor;
    if (material.albedoSlot != kNoTexture)
    {
        baseColor *= g_textures[material.albedoSlot].Sample(g_linearSampler, uv);
    }
    if ((material.flags & kFlagModulateVertexColor) != 0u)
    {
        baseColor.rgb *= input.vertexColor;
        baseColor.a *= input.vertexOpacity;
    }
    if ((material.flags & kFlagAlphaMask) != 0u && baseColor.a < material.alphaCutoff)
    {
        discard;
    }

    float3 normal = input.worldNormal * (isFrontFace ? 1.0 : -1.0);
    if (dot(normal, normal) < 1e-8)
    {
        normal = float3(0.0, 1.0, 0.0);
    }
    normal = normalize(normal);
    if (material.normalSlot != kNoTexture)
    {
        float3 tangent = normalize(input.worldTangent - normal * dot(input.worldTangent, normal));
        float3 bitangent = cross(normal, tangent) * input.tangentSign;
        float3 tangentNormal = g_textures[material.normalSlot].Sample(g_linearSampler, uv).xyz * 2.0 - 1.0;
        float3 mappedNormal = normalize(mul(tangentNormal, float3x3(tangent, bitangent, normal)));
        normal = normalize(lerp(normal, mappedNormal, anime.styleParams.w));
    }

    const float3 lightDirection = normalize(fc->sunDirectionIntensity.xyz);
    const float3 viewDirection = normalize(fc->cameraWorldPos.xyz - input.worldPos);
    const float ndotl = saturate(dot(normal, lightDirection));
    float visibility = 1.0;
    if ((material.flags & kFlagNoReceiveShadows) == 0u)
    {
        visibility = ComputeDirectionalShadow(fc, input.worldPos, normal, lightDirection, input.svPosition.xy);
    }

    const float softness = max(anime.shadowParams.z, 0.001);
    const float darkBand = SmoothBand(ndotl * visibility, anime.shadowParams.y, softness);
    const float midBand = SmoothBand(ndotl * visibility, anime.shadowParams.x, softness);
    float3 shaded = lerp(anime.shadowColor.rgb, baseColor.rgb * 0.65, darkBand);
    shaded = lerp(shaded, baseColor.rgb, midBand);
    shaded = lerp(baseColor.rgb * (0.25 + ndotl * visibility * 0.75), shaded, frameSettings.scales.y);

    if (anime.role == kAnimeRoleFace && (anime.flags & kAnimeFlagFaceShadow) != 0u)
    {
        const float faceFill = saturate(dot(normal, viewDirection));
        shaded = lerp(baseColor.rgb * 0.62, shaded, faceFill * anime.shadowParams.w * frameSettings.scales.z + (1.0 - anime.shadowParams.w * frameSettings.scales.z));
    }

    const float rim = pow(1.0 - saturate(dot(normal, viewDirection)), anime.styleParams.z);
    if ((frameSettings.flags & kAnimeFrameRimLighting) != 0u)
    {
        shaded += anime.rimColor.rgb * rim * anime.styleParams.y;
    }
    shaded += material.emissiveFactor.rgb;
    return float4(shaded, baseColor.a);
}
