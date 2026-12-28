[[vk::binding(0, 0)]] Texture2D g_textures[];
[[vk::binding(1, 0)]] SamplerState g_linearSampler;

#include "include/FrameConstants.slangh"
#include "include/RenderContracts.slangh"
#include "include/GpuMaterial.slangh"
#include "include/AnimeMaterial.slangh"
#include "include/LocalShadow.slangh"
#include "include/PBRUtilities.slangh"
#include "include/ShadowSampling.slangh"
#include "include/DirectionalShadowCSM.slangh"
#define AETHER_VS_VERTEX_OPACITY 1
#define AETHER_VS_ANIME_DATA 1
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
    const bool faceMaterial = anime.role == kAnimeRoleFace || anime.role == kAnimeRoleEyes;
    if (material.normalSlot != kNoTexture && !faceMaterial)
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
    if ((material.flags & kFlagNoReceiveShadows) == 0u && !faceMaterial)
    {
        visibility = ComputeDirectionalShadow(fc, input.worldPos, normal, lightDirection, input.svPosition.xy);
    }

    const float softness = clamp(anime.shadowParams.z, 0.004, 0.06);
    const float halfLambert = ndotl * 0.5 + 0.5;
    float lightTerm = halfLambert * visibility;
    if (faceMaterial)
    {
        const float lightSide = dot(lightDirection, input.characterRight);
        const float lightFront = dot(lightDirection, input.characterForward);
        const float faceAngle = atan2(abs(lightSide), lightFront);
        const float boundary = lerp(-1.12, 1.12, saturate(faceAngle / 3.14159265));
        const float faceSide = dot(input.worldPos - input.characterHead, input.characterRight) / 0.105;
        const float orientedSide = faceSide * ((lightSide >= 0.0) ? 1.0 : -1.0);
        const float faceBand = smoothstep(boundary - 0.055, boundary + 0.055, orientedSide);
        lightTerm = lerp(0.56, 1.0, faceBand);
        if (anime.role == kAnimeRoleEyes)
        {
            lightTerm = lerp(lightTerm, 1.0, 0.78);
        }
    }

    const float darkBand = SmoothBand(lightTerm, anime.shadowParams.y, softness);
    const float midBand = SmoothBand(lightTerm, anime.shadowParams.x, softness);
    const float3 coolShadow = baseColor.rgb * float3(0.44, 0.52, 0.78);
    const float3 shadowTint = lerp(coolShadow, baseColor.rgb * anime.shadowColor.rgb, 0.55);
    float3 shaded = lerp(shadowTint, baseColor.rgb * 0.62, darkBand);
    shaded = lerp(shaded, baseColor.rgb, midBand);
    const float toonStrength = frameSettings.scales.y;
    shaded = lerp(baseColor.rgb * (0.48 + lightTerm * 0.52), shaded, toonStrength);
    shaded += baseColor.rgb * fc->ambientColor.rgb * lerp(0.58, 0.2, toonStrength);

    const float rim = pow(1.0 - saturate(dot(normal, viewDirection)), anime.styleParams.z);
    if ((frameSettings.flags & kAnimeFrameRimLighting) != 0u && !faceMaterial)
    {
        shaded += anime.rimColor.rgb * rim * anime.styleParams.y;
    }
    float3 localLighting = float3(0.0);
    AccumulateTiledLocalLights(
        pc.tileHeaders,
        pc.tileLightIndices,
        pc.lightData,
        input.worldPos,
        normal,
        viewDirection,
        float3(0.04),
        baseColor.rgb,
        0.0,
        max(material.roughnessFactor, 0.5),
        fc,
        input.svPosition.xy,
        localLighting,
        (material.flags & kFlagNoReceiveShadows) == 0u && !faceMaterial);
    shaded += localLighting * lerp(1.4, 0.42, toonStrength);

    const float3 halfDirection = normalize(lightDirection + viewDirection);
    const float specular = pow(saturate(dot(normal, halfDirection)), anime.role == kAnimeRoleHair ? 72.0 : 110.0);
    const float hairLike = (1.0 - step(0.42, max(baseColor.r, max(baseColor.g, baseColor.b))))
        * (1.0 - step(0.32, dot(baseColor.rgb, float3(0.299, 0.587, 0.114))));
    if (anime.role == kAnimeRoleHair || hairLike > 0.5)
    {
        shaded += anime.rimColor.rgb * smoothstep(0.48, 0.56, specular) * 0.48;
    }
    shaded += material.emissiveFactor.rgb;
    return float4(shaded, baseColor.a);
}
