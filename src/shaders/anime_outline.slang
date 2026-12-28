[[vk::binding(0, 0)]] Texture2D g_textures[];
[[vk::binding(1, 0)]] SamplerState g_linearSampler;

#include "include/FrameConstants.slangh"
#include "include/RenderContracts.slangh"
#include "include/GpuMaterial.slangh"
#include "include/AnimeMaterial.slangh"
#include "include/MeshVertex.slangh"
#define AETHER_VS_ANIME_OUTLINE 1
#include "include/DefaultVertex.slangh"

[[vk::push_constant]] DrawPushConstants pc;

[shader("fragment")]
float4 fragmentMain(VSOutput input) : SV_Target0
{
    if (pc.moduleData.addr == 0uL || input.materialIndex == kNoTexture)
    {
        discard;
    }
    GpuAnimeModuleData* animeModule = (GpuAnimeModuleData*)pc.moduleData.Ptr();
    if ((animeModule->settings.flags & kAnimeFrameOutlines) == 0u)
    {
        discard;
    }
    return animeModule->materials[input.materialIndex].outlineColor;
}
