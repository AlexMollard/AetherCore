#include "../../src/shaders/include/PBRMath.slangh"
#include "../../src/shaders/include/SunlightMath.slangh"
#include "../../src/shaders/include/OctNormal.slangh"
#include "../../src/shaders/include/MaterialLookMath.slangh"
#include "../../src/shaders/include/SceneVolumeMath.slangh"
#include "../../src/shaders/include/FoliageWindMath.slangh"
#include "../../src/shaders/include/GrassBladeMath.slangh"
#include "../../src/shaders/include/DistanceFade.slangh"
#include "../../src/shaders/include/CloudMaterialMath.slangh"
#include "../../src/shaders/include/LightShaftMath.slangh"
#include "../../src/shaders/include/AmbientOcclusionMath.slangh"
#include "../../src/shaders/include/EnvBrdf.slangh"
#include "../../src/shaders/include/Sky.slangh"
#include "../../src/shaders/include/HeightFog.slangh"
#include "../../src/shaders/include/ShadowSampling.slangh"
#include "../../src/shaders/include/WaterMath.slangh"
#include "../../src/shaders/include/ContactShadowMath.slangh"
#include "../../src/shaders/include/ProceduralMaterialMath.slangh"
#include "../../src/shaders/include/AnimeMaterial.slangh"
struct FrameData
{
	float4 clip0, clip1, clip2, clip3;
	float4 time;
	float4 camera;
	float4 sunDirectionIntensity, sunColor, ambient;
	float4 horizon, zenith, ground, skyParams, shadingParams;
	uint4 counts;
	float4 viewDepth;
	float4 cascadeSplits;
	float4 fogParams, objectAmbient, objectLight0Direction, objectLight0Color, objectLight1Direction, objectLight1Color;
	float4 invClip0, invClip1, invClip2, invClip3;
	uint4 volumeCounts;
	float4 blobs[64];
	float4 darkness[32];
	float4 visibilityCamera;
	float4 grassBenders[8];
	float4 grassBenderParams[8];
};
struct LightData { float4 positionRadius, colorIntensity, directionType, coneShadow; };
struct ShadowData { float4 c0, c1, c2, c3, params, lightPosRange, region; };
struct MeshData
{
	float4 world0, world1, world2, world3;
	float4 normal0, normal1, normal2;
	float4 color;
	float4 emissiveRoughness;
	float4 factors;
	float4 uvScroll;
	uint4 metadata;
	float4 distanceFade;
	float4 grassParams; // WebMeshRenderer WebMeshInstance: GrassTileMaterialParams
	GpuAnimeMaterial anime;
};
struct EffectData { float4 tint, params; };
struct SkinData { float4 c0, c1, c2, c3; };
[[vk::binding(0, 0)]] ConstantBuffer<FrameData> frame;
[[vk::binding(1, 0)]] StructuredBuffer<MeshData> meshes;
[[vk::binding(2, 0)]] StructuredBuffer<SkinData> skin;
[[vk::binding(3, 0)]] StructuredBuffer<LightData> lights;
[[vk::binding(4, 0)]] StructuredBuffer<ShadowData> shadows;
[[vk::binding(5, 0)]] Texture2DArray<float> shadowDepth;
[[vk::binding(6, 0)]] StructuredBuffer<EffectData> effects;
[[vk::binding(7, 0)]] StructuredBuffer<uint> lightTiles;
// WebMeshRenderer grass pool: one MeshGen::kGrassTileBytes slot (header, then blade records) per tile
[[vk::binding(8, 0)]] StructuredBuffer<uint> grassTiles;
static const uint kGrassTileWords = 2064;
[[vk::binding(0, 1)]] Texture2D<float4> albedo;
[[vk::binding(1, 1)]] Texture2D<float4> emissive;
[[vk::binding(2, 1)]] SamplerState materialSampler;
[[vk::binding(3, 1)]] Texture2D<float4> normalMap;
[[vk::binding(4, 1)]] Texture2D<float4> metallicRoughness;
[[vk::binding(5, 1)]] Texture2D<float4> occlusion;
[[vk::binding(0, 2)]] Texture2D<float4> sceneDepth;
[[vk::binding(1, 2)]] Texture2D<float4> normalRoughness;
[[vk::binding(2, 2)]] Texture2D<float4> sceneAlbedo;
[[vk::binding(3, 2)]] Texture2D<float4> ambientOcclusion;
[[vk::binding(4, 2)]] SamplerState sceneSampler;
struct VertexOutput
{
	float4 position : SV_Position;
	float4 color : COLOR0;
	float2 uv : TEXCOORD0;
	nointerpolation uint instance : TEXCOORD1;
	float3 world : TEXCOORD2;
	float3 normal : TEXCOORD3;
	float4 tangent : TEXCOORD4;
	float3 rawvertexColor : TEXCOORD5;
	float2 rawUv : TEXCOORD6;
	float3 prepassNormal : TEXCOORD7;
	float2 sheet : TEXCOORD8;
};
VertexOutput FinishVertex(MeshData mesh, uint instance, float4 world, float3 color, float colorAlpha, float2 uv, float2 uv2, float3 localNormal, float4 localTangent)
{
	if ((mesh.metadata.w & 512) != 0) { world.xyz += frame.camera.xyz - mesh.world3.xyz; }
	VertexOutput output;
	output.position = float4(dot(frame.clip0, world), dot(frame.clip1, world), dot(frame.clip2, world), dot(frame.clip3, world));
	output.position.y = -output.position.y;
	if ((mesh.metadata.w & 512) != 0) { output.position.z = output.position.w; }
	float3 vertexColor = (mesh.metadata.w & 8) != 0 ? color : float3(1);
	if (frame.time.y != 0 && (any(vertexColor < float3(0)) || any(vertexColor > float3(1)) || dot(vertexColor, vertexColor) < 0.0025)) { vertexColor = float3(1); }
	const float vertexOpacity = (mesh.metadata.w & 8) != 0 ? colorAlpha : 1.0;
	output.color = mesh.color * float4(vertexColor, vertexOpacity);
	output.uv = uv + frac(mesh.uvScroll.xy * frame.time.x);
	if ((mesh.metadata.w & 512) != 0 && mesh.factors.x > 0 && (uint(mesh.factors.w) & 1) != 0)
	{
		output.uv += frac(float2(0.0015, 0) * (frame.time.x * saturate(frame.shadingParams.w)));
	}
	output.rawvertexColor = color;
	output.rawUv = uv;
	output.sheet = uv2;
	output.prepassNormal = mesh.world0.xyz * localNormal.x + mesh.world1.xyz * localNormal.y + mesh.world2.xyz * localNormal.z;
	output.instance = instance;
	output.world = world.xyz;
	output.normal = mesh.normal0.xyz * localNormal.x + mesh.normal1.xyz * localNormal.y + mesh.normal2.xyz * localNormal.z;
	output.tangent = float4(mesh.world0.xyz * localTangent.x + mesh.world1.xyz * localTangent.y + mesh.world2.xyz * localTangent.z, localTangent.w * ((mesh.metadata.w & 0x80000000) != 0 ? -1 : 1));
	return output;
}
void SkinVertex(MeshData mesh, float3 position, uint4 joints, float4 weights, float3 normal, float3 tangent, out float4 local, out float3 localNormal, out float3 localTangent)
{
	local = float4(position, 1);
	localNormal = normal;
	localTangent = tangent;
	if (mesh.metadata.z != 0)
	{
		local = float4(0);
		localNormal = localTangent = float3(0);
		for (uint i = 0; i < 4; ++i)
		{
			if (weights[i] > 0 && joints[i] < mesh.metadata.z)
			{
				SkinData bone = skin[mesh.metadata.y + joints[i]];
				local += (bone.c0 * position.x + bone.c1 * position.y + bone.c2 * position.z + bone.c3) * weights[i];
				localNormal += (bone.c0.xyz * normal.x + bone.c1.xyz * normal.y + bone.c2.xyz * normal.z) * weights[i];
				localTangent += (bone.c0.xyz * tangent.x + bone.c1.xyz * tangent.y + bone.c2.xyz * tangent.z) * weights[i];
			}
		}
	}
}
[shader("vertex")]
VertexOutput vertexMain(float3 position : POSITION, float3 color : COLOR0, float2 uv : TEXCOORD0, uint4 joints : BLENDINDICES, float4 weights : BLENDWEIGHT, float3 normal : NORMAL, float4 tangent : TANGENT, float2 uv2 : TEXCOORD7, float colorAlpha : TEXCOORD8, uint instance : SV_InstanceID)
{
	MeshData mesh = meshes[instance];
	float4 local;
	float3 localNormal, localTangent;
	SkinVertex(mesh, position, joints, weights, normal, tangent.xyz, local, localNormal, localTangent);
	float4 world = mesh.world0 * local.x + mesh.world1 * local.y + mesh.world2 * local.z + mesh.world3 * local.w;
	world.xyz += SharedFoliageWindOffset(saturate(frame.shadingParams.w), mesh.metadata.w, frame.time.x, world.xyz, uv2.x);
	return FinishVertex(mesh, instance, world, color, colorAlpha, uv, uv2, localNormal, float4(localTangent, tangent.w));
}
// Ink line: the mesh's back faces pushed out along smoothed normals, as in DefaultVertex.slangh.
[shader("vertex")]
VertexOutput outlineVertexMain(float3 position : POSITION, float3 color : COLOR0, float2 uv : TEXCOORD0, uint4 joints : BLENDINDICES, float4 weights : BLENDWEIGHT, float3 normal : NORMAL, float4 tangent : TANGENT, float2 uv2 : TEXCOORD7, float colorAlpha : TEXCOORD8, uint instance : SV_InstanceID)
{
	MeshData mesh = meshes[instance];
	float4 local;
	float3 localNormal, localTangent;
	SkinVertex(mesh, position, joints, weights, uv2.x >= 2 ? DecodeOctNormal(uv2 - 2) : normal, tangent.xyz, local, localNormal, localTangent);
	float4 world = mesh.world0 * local.x + mesh.world1 * local.y + mesh.world2 * local.z + mesh.world3 * local.w;
	const float metresPerPixel = 2 * dot(frame.clip3, world) / (1080 * length(frame.clip1.xyz));
	const float width = min(mesh.anime.outline.w * metresPerPixel, 0.004);
	const float3 outward = mesh.normal0.xyz * localNormal.x + mesh.normal1.xyz * localNormal.y + mesh.normal2.xyz * localNormal.z;
	world.xyz += outward * (width / max(length(outward), 1e-6));
	world.xyz += normalize(world.xyz - frame.camera.xyz) * width;
	return FinishVertex(mesh, instance, world, color, colorAlpha, uv, uv2, localNormal, float4(localTangent, tangent.w));
}
// Ring tiles have no vertex buffer: vertex 5b + c is corner c of blade b in the tile at pool slot metadata.y.
[shader("vertex")]
VertexOutput grassVertexMain(uint vertexId : SV_VertexID, uint instance : SV_InstanceID)
{
	MeshData mesh = meshes[instance];
	const uint base = mesh.metadata.y * kGrassTileWords;
	GrassTileHeader header;
	header.baseColor = asfloat(uint3(grassTiles[base], grassTiles[base + 1], grassTiles[base + 2]));
	header.dryTint = asfloat(grassTiles[base + 3]);
	header.tipColor = asfloat(uint3(grassTiles[base + 4], grassTiles[base + 5], grassTiles[base + 6]));
	header.heightMax = asfloat(grassTiles[base + 7]);
	header.yMin = asfloat(grassTiles[base + 8]);
	header.yStep = asfloat(grassTiles[base + 9]);
	header.positionStep = asfloat(grassTiles[base + 10]);
	header.bladeCount = grassTiles[base + 11];
	header.fadeStart = asfloat(grassTiles[base + 12]);
	header.fadeEnd = asfloat(grassTiles[base + 13]);
	header.ring = grassTiles[base + 14];
	header.reserved = 0;
	const uint blade = vertexId / 5u;
	GrassBladeCorner corner = (GrassBladeCorner)0;
	corner.side = float3(1, 0, 0);
	if (blade < header.bladeCount)
	{
		const uint2 record = uint2(grassTiles[base + 16 + blade * 2], grassTiles[base + 17 + blade * 2]);
		const float3 root = GrassBladeRoot(header, record);
		const float3 rootWorld = (mesh.world0 * root.x + mesh.world1 * root.y + mesh.world2 * root.z + mesh.world3).xyz;
		corner = GrassBladeBuild(header, record, vertexId - blade * 5u, distance(rootWorld, frame.visibilityCamera.xyz), mesh.grassParams);
	}
	float4 world = mesh.world0 * corner.position.x + mesh.world1 * corner.position.y + mesh.world2 * corner.position.z + mesh.world3;
	world.xyz += SharedGrassDisplacement(frame.time.x, saturate(frame.shadingParams.w), world.xyz, corner.uv2.x, corner.uv2.y * length(mesh.world1.xyz), mesh.distanceFade.z, frame.grassBenders, frame.grassBenderParams);
	return FinishVertex(mesh, instance, world, corner.color, 1, corner.uv, corner.uv2, float3(0, 1, 0), float4(corner.side, 1));
}
float4 ProjectWorld(float3 world)
{
	float4 p = float4(world, 1);
	return float4(dot(frame.clip0, p), dot(frame.clip1, p), dot(frame.clip2, p), dot(frame.clip3, p));
}
float3 UnprojectWorld(float3 ndc)
{
	float4 p = float4(ndc, 1);
	float4 world = float4(dot(frame.invClip0, p), dot(frame.invClip1, p), dot(frame.invClip2, p), dot(frame.invClip3, p));
	return world.xyz / max(world.w, 1e-6);
}
float LightShaftCoverage(VertexOutput input)
{
	uint width, height;
	sceneDepth.GetDimensions(width, height);
	float soft = 1;
	float4 clip = ProjectWorld(input.world);
	if (clip.w > 0)
	{
		float3 ndc = clip.xyz / clip.w;
		int2 texel = int2(saturate(ndc.xy * 0.5 + 0.5) * float2(width - 1, height - 1));
		float depth = sceneDepth.Load(int3(texel, 0)).r;
		soft = saturate((distance(frame.camera.xyz, UnprojectWorld(float3(ndc.xy, depth))) - distance(frame.camera.xyz, input.world)) / 1.5);
	}
	return SharedLightShaftFade(frame.camera.xyz, frame.time.x, soft, input.rawUv, input.sheet, input.world, input.normal);
}
float3 EncodeSrgb(float3 value)
{
	value = max(value, float3(0));
	return select(value <= float3(0.0031308), value * 12.92, 1.055 * pow(value, float3(1.0 / 2.4)) - 0.055);
}
float3 SafeNormal(float3 value, float3 fallback)
{
	return dot(value, value) > 1e-12 ? normalize(value) : fallback;
}
float3 Brdf(float3 N, float3 V, float3 L, float3 base, float metallic, float roughness, float specularWeight, bool foliage = false)
{
	float3 H = SafeNormal(V + L, N);
	float nl = SunlightNdotL(dot(N, L), foliage), nv = max(saturate(dot(N, V)), 1e-4);
	float3 F = F_Schlick(saturate(dot(V, H)), lerp(float3(0.04), base, metallic));
	float3 specular = D_GGX(saturate(dot(N, H)), roughness) * G_SmithSchlick(nv, nl, roughness) * F / max(4 * nl * nv, 1e-4);
	return ((1 - F) * (1 - metallic) * base / kPI + specular * specularWeight) * nl;
}
float LoadShadow(uint layer, float2 uv)
{
	uint width, height, layers;
	shadowDepth.GetDimensions(width, height, layers);
	float4 region = shadows[layer].region;
	int2 texel = clamp(int2(floor(region.xy + uv * region.zw)), int2(region.xy), int2(region.xy + region.zw - 1));
	return shadowDepth.Load(int4(texel, 0, 0));
}
float ShadowVisibility(uint layer, float3 world, float3 N, float3 L, float2 pixel)
{
	ShadowData data = shadows[layer];
	float nl = saturate(dot(N, L));
	if (nl <= 0) { return 1; }
	if (data.params.w != 0)
	{
		float range = max(data.lightPosRange.w, 1e-3);
		float dist = distance(world, data.lightPosRange.xyz);
		float texelWorld = max(dist * data.params.y, 1e-5);
		float3 samplePos = world + N * (1.5 * texelWorld * sqrt(saturate(1 - nl * nl)));
		float4 clip = data.c0 * samplePos.x + data.c1 * samplePos.y + data.c2 * samplePos.z + data.c3;
		float3 projected = clip.xyz / clip.w;
		if (clip.w <= 0 || any(abs(projected.xy) > float2(1)) || projected.z < 0 || projected.z > 1) { return 1; }
		float2 localUv = projected.xy * 0.5 + 0.5;
		float receiver = saturate((dist - texelWorld) / range);
		if (receiver <= 0) { return 1; }
		float sourceRadius = max(data.params.z, 1e-4) / range;
		float search = sourceRadius / max(receiver, 1e-3);
		float phi = InterleavedGradientNoise(pixel) * kTwoPi;
		float blocker = 0, count = 0;
		for (uint i = 0; i < 6; ++i)
		{
			float d = LoadShadow(layer, saturate(localUv + VogelDiskSample(i, 6, phi) * search));
			if (d < receiver) { blocker += d; count += 1; }
		}
		if (count <= 0) { return 1; }
		float avg = blocker / count;
		float radius = (receiver - avg) / max(avg, 1e-4) * sourceRadius / max(receiver, 1e-3);
		float texel = 1.0 / min(data.region.z, data.region.w);
		radius = clamp(radius, texel, max(search, texel));
		float visibility = 0;
		for (uint i = 0; i < 8; ++i) { visibility += receiver <= LoadShadow(layer, saturate(localUv + VogelDiskSample(i, 8, phi) * radius)) ? 1 : 0; }
		return visibility / 8;
	}
	world += N * (data.params.y * sqrt(saturate(1 - nl * nl)));
	float4 p = data.c0 * world.x + data.c1 * world.y + data.c2 * world.z + data.c3;
	float3 ndc = p.xyz / p.w;
	float2 uv = ndc.xy * 0.5 + 0.5;
	if (p.w <= 0 || any(uv <= float2(0)) || any(uv >= float2(1)) || ndc.z <= 0 || ndc.z >= 1) { return 1; }
	uint width, height, layers;
	shadowDepth.GetDimensions(width, height, layers);
	float maxTexel = 1.0 / min(data.region.z, data.region.w);
	float sinTheta = sqrt(saturate(1 - nl * nl));
	float slope = min(sinTheta / max(nl, 1e-3), 4);
	float slope0 = data.params.x * 0.70710678 * 0.71 * slope;
	float slopeBase = data.params.x * 0.70710678 * slope * 0.71;
	float slopePerUv = data.params.x * 0.70710678 * slope / maxTexel;
	float searchRadius = min(data.params.z, 6 * maxTexel);
	float phi = InterleavedGradientNoise(pixel) * kTwoPi;
	float blockerSum = 0, blockerCount = 0;
	for (uint i = 0; i < 6; ++i)
	{
		float2 offset = VogelDiskSample(i, 6, phi) * searchRadius;
		float d = LoadShadow(layer, uv + offset);
		float bias = data.params.x + slope0 + slopeBase + slopePerUv * length(offset);
		if (d < ndc.z - bias)
		{
			blockerSum += d;
			blockerCount += 1;
		}
	}
	if (blockerCount <= 0) { return 1; }
	float radius = clamp((ndc.z - blockerSum / blockerCount) * data.params.z, maxTexel, max(searchRadius, maxTexel));
	float visible = 0;
	for (uint i = 0; i < 8; ++i)
	{
		float2 offset = VogelDiskSample(i, 8, phi) * radius;
		float bias = data.params.x + slope0 + slopeBase + slopePerUv * length(offset);
		visible += ndc.z - bias <= LoadShadow(layer, uv + offset) ? 1 : 0;
	}
	return visible / 8;
}
uint PointFace(float3 delta)
{
	float3 d = abs(delta);
	if (d.x >= d.y && d.x >= d.z) { return delta.x >= 0 ? 0 : 1; }
	if (d.y >= d.z) { return delta.y >= 0 ? 2 : 3; }
	return delta.z >= 0 ? 4 : 5;
}
[shader("fragment")]
float shadowMain(VertexOutput input) : SV_Target
{
	MeshData mesh = meshes[input.instance];
	float2 biasScale = float2(exp2(frame.time.z));
	float alpha = input.color.a * albedo.SampleGrad(materialSampler, input.uv, ddx(input.uv) * biasScale, ddy(input.uv) * biasScale).a;
	if ((mesh.metadata.w & 4) != 0 && alpha < mesh.factors.z) { discard; }
	if (DistanceFadeDiscard(mesh.distanceFade.xy, input.world, frame.visibilityCamera.xyz, input.position.xy)) { discard; }
	return frame.camera.w > 0 ? saturate(distance(input.world, frame.camera.xyz) / frame.camera.w) : input.position.z;
}
float4 ShadeProcedural(VertexOutput input, EffectData data)
{
	EffectParams fx;
	fx.tint = data.tint; fx.speed = data.params.x; fx.scale = data.params.y; fx.intensity = data.params.z; fx._pad = 0;
	if (data.params.w == 1) { return SharedPlasmaShade(input.normal, input.tangent.xyz, input.tangent.w, input.sheet, input.world, frame.camera.xyz, frame.time.x, fx); }
	return SharedMoltenShade(input.normal, input.tangent.xyz, input.tangent.w, input.sheet, input.world, frame.camera.xyz, frame.time.x, fx);
}
struct AuxiliaryOutput
{
	float depth : SV_Target0;
	float4 surface : SV_Target1;
	float4 baseColor : SV_Target2;
};
#ifdef AE_WEB_CUSTOM_MATERIAL
#include "aether-web-material.slangh"
#endif
float SunShadowVisibility(float3 world, float3 N, float3 L, float2 pixel)
{
	float depth = dot(frame.viewDepth, float4(world, 1));
	uint layer = depth <= frame.cascadeSplits.x ? 0 : (depth <= frame.cascadeSplits.y ? 1 : 2);
	float visibility = ShadowVisibility(layer, world, N, L, pixel);
	if (layer < 2)
	{
		float splitFar = frame.cascadeSplits[layer], splitNear = layer == 0 ? 0 : frame.cascadeSplits[layer - 1];
		float t = smoothstep(splitFar - max((splitFar - splitNear) * 0.15, 2), splitFar, depth);
		if (t > 0) { visibility = lerp(visibility, ShadowVisibility(layer + 1, world, N, L, pixel), t); }
	}
	visibility = lerp(visibility, 1, smoothstep(frame.cascadeSplits.z * 0.85, frame.cascadeSplits.z, depth));
	return visibility;
}
// Eye-space depth of the opaque scene where a point lands on screen; false off screen.
bool SceneEyeDepth(float3 world, out float eyeDepth)
{
	eyeDepth = 0;
	const float4 clip = ProjectWorld(world);
	const float2 ndc = clip.xy / max(clip.w, 1e-6);
	if (clip.w <= 0 || any(abs(ndc) >= 1)) { return false; }
	uint width, height;
	sceneDepth.GetDimensions(width, height);
	const float depth = sceneDepth.Load(int3(int2((ndc * 0.5 + 0.5) * float2(width, height)), 0)).r;
	eyeDepth = dot(frame.viewDepth, float4(UnprojectWorld(float3(ndc, depth)), 1));
	return true;
}
// Silhouette light: lit where the scene falls away just past the surface's edge.
float AnimeRimAmount(float3 world, float3 normal, float width)
{
	const float3 right = normalize(frame.clip0.xyz), up = normalize(frame.clip1.xyz);
	const float2 edge = float2(dot(right, normal), dot(up, normal));
	float depth;
	if (!SceneEyeDepth(world + (right * edge.x + up * edge.y) * (width / max(length(edge), 1e-4)), depth)) { return 0; }
	return smoothstep(0.04, 0.12, depth - dot(frame.viewDepth, float4(world, 1)));
}
float3 AnimeSun() { return frame.sunColor.rgb * (frame.sunDirectionIntensity.w / kPI); }
float3 AnimeAmbient(float3 N, float3 L)
{
	const float3 probe = normalize(lerp(N, float3(0, 1, 0), 0.65));
	return frame.ambient.rgb + SkyGradient(probe, L, frame.sunColor.rgb, frame.sunDirectionIntensity.w, frame.horizon.rgb, frame.zenith.rgb, frame.ground.rgb, frame.skyParams, frame.shadingParams.y, 1);
}
// Whether the scene, not the character, blocks the sun.
float AnimeOpenSky(float3 world, float3 L, float2 pixel)
{
	return frame.counts.y != 0 ? SunShadowVisibility(world + L * 0.45, L, L, pixel) : 1;
}
// Highlights and silhouette light, matching anime_mesh.slang.
float3 AnimeAccents(MeshData mesh, float3 world, float3 albedo, float3 paintedGlint, float3 N, float3 Ngeom, float3 V, float3 L, float lit, float3 direct, float3 ambient)
{
	const GpuAnimeMaterial anime = mesh.anime;
	float3 color = float3(0);
	if (any(anime.highlight.rgb > 0))
	{
		const float size = saturate(anime.highlight.w);
		float glint = smoothstep(0.45, 0.6, pow(saturate(dot(N, SafeNormal(V + L, N))), lerp(220.0, 14.0, size))) * lit;
		if (anime.role == kAnimeRoleHair)
		{
			const float3 up = float3(0, 1, 0);
			const float3 strand = normalize(up - N * dot(up, N) + float3(1e-4, 0, 0));
			const float halfWidth = 0.02 + size * 0.14 + (dot(albedo, float3(0.333)) - 0.5) * 0.06;
			glint = (1 - smoothstep(halfWidth, halfWidth + 0.05, abs(dot(strand, normalize(V + L * 0.35 + up * 0.55)) - 0.42))) * smoothstep(0.25, 0.75, dot(N, V)) * (0.3 + 0.7 * lit);
			if ((uint(mesh.factors.w) & 16) != 0) { glint = paintedGlint.r * smoothstep(0.1, 0.7, dot(N, V)) * (0.3 + 0.7 * lit); }
		}
		color += anime.highlight.rgb * (direct + ambient * 0.35) * glint;
	}
	if (any(anime.rim.rgb > 0))
	{
		const float rim = AnimeRimAmount(world, Ngeom, anime.rim.w) * smoothstep(0.35, 0.75, 1 - saturate(dot(N, V)));
		color += lerp(albedo, float3(1), 0.35) * anime.rim.rgb * (direct * smoothstep(-0.35, 0.45, dot(N, L)) + ambient * 0.25) * rim;
	}
	return color;
}
[shader("fragment")]
float4 fragmentMain(VertexOutput input, bool front : SV_IsFrontFace) : SV_Target
{
#ifdef AE_WEB_CUSTOM_MATERIAL
	float4 graphColor = ShadeGraphMaterial(input, front);
	if (DistanceFadeDiscard(meshes[input.instance].distanceFade.xy, input.world, frame.visibilityCamera.xyz, input.position.xy)) { discard; }
	return graphColor;
#endif
	MeshData mesh = meshes[input.instance];
	float2 uvDx = ddx(input.uv), uvDy = ddy(input.uv);
	float3 faceN = cross(ddx(input.world), ddy(input.world));
	float4 surface = input.color * albedo.SampleGrad(materialSampler, input.uv, uvDx * exp2(frame.time.z), uvDy * exp2(frame.time.z));
	float3 cloudShade = SharedCloudShade(albedo, materialSampler, input.uv, surface.a / max(input.color.a, 1e-6), input.world, frame.camera.xyz, normalize(frame.sunDirectionIntensity.xyz), exp2(frame.time.z));
	if ((mesh.metadata.w & 512) != 0 && mesh.factors.x > 0 && (uint(mesh.factors.w) & 1) != 0)
	{
		surface.rgb *= lerp(float3(1), cloudShade, saturate(mesh.factors.x) * saturate(frame.shadingParams.w));
	}
	if ((mesh.metadata.w & 1024) != 0) { surface.a *= LightShaftCoverage(input); }
	const float3 paintedGlint = emissive.SampleGrad(materialSampler, input.uv, uvDx * exp2(frame.time.z), uvDy * exp2(frame.time.z)).xyz;
	float3 emission = mesh.emissiveRoughness.xyz * paintedGlint;
	MaterialLookDerivatives lookDerivatives;
	lookDerivatives.worldDx = ddx(input.world); lookDerivatives.worldDy = ddy(input.world);
	lookDerivatives.uvDx = uvDx; lookDerivatives.uvDy = uvDy;
	float luminance = dot(surface.rgb, float3(0.299, 0.587, 0.114));
	lookDerivatives.luminanceDx = ddx(luminance); lookDerivatives.luminanceDy = ddy(luminance);
	float3 tangentNormal = normalMap.SampleGrad(materialSampler, input.uv, uvDx * exp2(frame.time.z), uvDy * exp2(frame.time.z)).xyz * 2 - 1;
	float alphaWidth = fwidth(surface.a);
	float edgeCoverage = 1;
	float3 averageAlbedo = albedo.SampleLevel(materialSampler, input.uv, 12 + frame.time.z).rgb * input.color.rgb;

	if (frame.time.y != 0)
	{
		float3 N = dot(input.normal, input.normal) > 1e-12 ? normalize(input.normal) * (front ? 1 : -1) : SafeNormal(faceN, float3(0, 1, 0));
		float3 Ngeom = N;
		float3 T = SafeNormal(input.tangent.xyz, float3(1, 0, 0));
		T -= N * dot(T, N);
		float3 fallbackT = cross(float3(0, 1, 0), N);
		if (dot(fallbackT, fallbackT) < 1e-12) { fallbackT = cross(float3(1, 0, 0), N); }
		T = SafeNormal(T, SafeNormal(fallbackT, float3(1, 0, 0)));
		float3 B = cross(N, T) * input.tangent.w;
		float variance = 0;
		if ((uint(mesh.factors.w) & 2) != 0)
		{
			float3 tn = tangentNormal;
			float len = saturate(length(tn));
			variance = max(0, 1 - len - 0.04) / max(len, 1e-3);
			const float normalStrength = (mesh.metadata.w & 65536u) != 0u ? mesh.anime.normalStrength : 0.60;
			N = SafeNormal(lerp(N, SafeNormal(T * tn.x + B * tn.y + N * tn.z, N), normalStrength), N);
		}
		float3 orm = metallicRoughness.SampleGrad(materialSampler, input.uv, uvDx * exp2(frame.time.z), uvDy * exp2(frame.time.z)).xyz;
		float roughness = clamp(mesh.emissiveRoughness.w * orm.g, 0.04, 1);
		float metallic = saturate(mesh.factors.x * orm.b);
		float3 dx = ddx(N), dy = ddy(N);
		roughness = sqrt(saturate(roughness * roughness + min(2 * 0.15915494 * (dot(dx, dx) + dot(dy, dy)) + variance * 0.60, 0.18) * saturate(frame.shadingParams.x)));
		if ((mesh.metadata.w & 0x40000000) != 0)
		{
			float band = min(alphaWidth, 0.35) * saturate(frame.shadingParams.w);
			if (band <= 1e-4 || surface.a >= mesh.factors.z || surface.a < mesh.factors.z - band) { discard; }
			edgeCoverage = saturate((surface.a - (mesh.factors.z - band)) / band);
		}
		else if ((mesh.metadata.w & 4) != 0 && surface.a < mesh.factors.z) { discard; }
		uint depthWidth, depthHeight;
		sceneDepth.GetDimensions(depthWidth, depthHeight);
		float screenAo = saturate(ambientOcclusion.SampleLevel(sceneSampler, saturate(input.position.xy / float2(depthWidth, depthHeight)), 0).r);
		screenAo = (mesh.metadata.w & (2 | 4 | 128)) == 0 ? screenAo : 1;
		float ao = saturate(lerp(1, occlusion.SampleGrad(materialSampler, input.uv, uvDx * exp2(frame.time.z), uvDy * exp2(frame.time.z)).r, mesh.factors.y) * screenAo);
		float3 V = SafeNormal(frame.camera.xyz - input.world, N);
		float3 L = SafeNormal(frame.sunDirectionIntensity.xyz, float3(0, 1, 0));
		const bool foliage = (mesh.metadata.w & 32u) != 0;
		float3 lit = Brdf(N, V, L, surface.rgb, metallic, roughness, 1, foliage) * frame.sunColor.rgb * frame.sunDirectionIntensity.w;
		float sunVisibility = 1;
		bool receives = (mesh.metadata.w & 16) == 0;
		if (receives && frame.counts.y != 0)
		{
			float visibility = SunShadowVisibility(input.world, Ngeom, L, input.position.xy);
			sunVisibility = visibility;
			// Native retains an 8 percent diffuse floor, while blocked specular vanishes.
			float3 sun = frame.sunColor.rgb * frame.sunDirectionIntensity.w;
			float3 diffuseOnly = Brdf(N, V, L, surface.rgb, metallic, roughness, 0, foliage) * sun;
			lit = lit * visibility + diffuseOnly * (max(visibility, 0.08) - visibility);
		}
		float contact = frame.counts.w != 0 && receives && (mesh.metadata.w & 32) == 0
			? SharedContactShadow(input.world, Ngeom, L, float4x4(frame.clip0, frame.clip1, frame.clip2, frame.clip3), float4x4(frame.invClip0, frame.invClip1, frame.invClip2, frame.invClip3), sceneDepth, input.position.xy) : 1;
		float cloudShadow = receives ? CloudSunVisibility(input.world, L, frame.shadingParams.y, frame.shadingParams.z, frame.time.x) : 1;
		sunVisibility = receives && frame.counts.y != 0 ? min(min(sunVisibility, contact), cloudShadow) : 1;
		const bool toon = (mesh.metadata.w & 65536u) != 0u;
		float3 toonColor = float3(0), toonLamps = float3(0);
		if (toon)
		{
			// shortcut: the face role has no fringe shadow and no single shade anchor per character.
			// Port them when a web game bakes that role.
			const bool eyes = mesh.anime.role == kAnimeRoleEyes, face = mesh.anime.role == kAnimeRoleFace;
			const float3 toonSun = AnimeSun(), toonAmbient = AnimeAmbient(Ngeom, L);
			const float openSky = receives ? AnimeOpenSky(input.world, L, input.position.xy) : 1;
			const float3 toonLight = face ? normalize(float3(L.x, L.y * 0.35, L.z) + float3(0, 1e-4, 0)) : L;
			const float toonLit = eyes ? 0.8 : AnimeLitBand(mesh.anime, dot(face ? Ngeom : N, toonLight), face ? 1 : smoothstep(0.3, 0.7, sunVisibility));
			toonColor = AnimeDiffuse(mesh.anime, surface.rgb, toonLit, openSky, toonSun, toonAmbient);
			if (!eyes) { toonColor += AnimeAccents(mesh, input.world, surface.rgb, paintedGlint, N, Ngeom, V, L, toonLit, toonSun * openSky, toonAmbient); }
		}
		float3 sunRadiance = frame.sunColor.rgb * frame.sunDirectionIntensity.w;
		lit = (Brdf(N, V, L, surface.rgb, metallic, roughness, 1, foliage) * sunVisibility
			+ Brdf(N, V, L, surface.rgb, metallic, roughness, 0, foliage) * (max(sunVisibility, 0.08) - sunVisibility)) * sunRadiance;
		uint tilesX = (uint(frame.time.w) + 15) / 16;
		uint tile = (uint(input.position.y) / 16 * tilesX + uint(input.position.x) / 16) * (min(frame.counts.x, 128) + 1);
		for (uint i = 0; i < lightTiles[tile]; ++i)
		{
			float3 Nlocal = SafeNormal(lerp(Ngeom, N, 0.35), Ngeom);
			LightData light = lights[lightTiles[tile + 1 + i]];
			float3 delta = light.positionRadius.xyz - input.world;
			float dist2 = dot(delta, delta), radius2 = light.positionRadius.w * light.positionRadius.w;
			float3 direction = delta / max(sqrt(max(dist2, 1e-8)), 1e-4);
			float window = saturate(1 - dist2 * dist2 / max(radius2 * radius2, 1e-6));
			float attenuation = window * window / max(dist2, 0.01);
			if (attenuation <= 1e-5 || dot(Nlocal, direction) <= 1e-5) { continue; }
			if (light.directionType.w > 0)
			{
				float spot = saturate((dot(light.directionType.xyz, -direction) - light.coneShadow.y) / max(light.coneShadow.x - light.coneShadow.y, 1e-5));
				if (spot <= 1e-5) { continue; }
				attenuation *= spot;
			}
			if (receives && light.coneShadow.z >= 0)
			{
				uint layer = uint(light.coneShadow.z) + (light.directionType.w == 0 ? PointFace(-delta) : 0);
				attenuation *= ShadowVisibility(layer, input.world, Nlocal, direction, input.position.xy);
			}
			const float3 localLight = light.colorIntensity.rgb * light.colorIntensity.w * attenuation;
			if (toon) { toonLamps += Brdf(Ngeom, V, direction, float3(1), 0, 1, 0) * localLight; }
			else { lit += Brdf(Nlocal, V, direction, surface.rgb, metallic, roughness, 0.28) * localLight; }
		}
		if (toon) { toonColor += surface.rgb * AnimeLampLight(toonLamps, AnimeSun(), AnimeAmbient(Ngeom, L)); }
		float nv = max(saturate(dot(N, V)), 1e-4);
		float3 F0 = lerp(float3(0.04), surface.rgb, metallic);
		float3 F = F_Schlick(saturate(dot(V, SafeNormal(V + L, N))), F0);
		float3 skyDiffuse = SkyGradient(N, L, frame.sunColor.rgb, frame.sunDirectionIntensity.w, frame.horizon.rgb, frame.zenith.rgb, frame.ground.rgb, frame.skyParams, frame.shadingParams.y, 1);
		float3 R = SafeNormal(lerp(reflect(-V, N), N, roughness * roughness), N);
		float3 skySpecular = SkySpecularProbe(R, input.world, L, frame.sunColor.rgb, frame.sunDirectionIntensity.w, frame.horizon.rgb, frame.zenith.rgb, frame.ground.rgb, frame.skyParams, frame.shadingParams.y, frame.shadingParams.z, frame.time.x, roughness);
		float3 ambient = (frame.ambient.rgb + skyDiffuse) * surface.rgb * (1 - F) * (1 - metallic) * MultiBounceAo(ao, surface.rgb)
			+ skySpecular * EnvSpecularWeight(F0, EnvBrdfApprox(roughness, nv)) * SpecularOcclusion(ao, nv, roughness);
		float3 finalColor = max(lit + ambient + emission, float3(0));
		MaterialLookFrame look;
		look.cameraWorldPos = frame.camera;
		look.objectAmbient = frame.objectAmbient;
		look.objectLight0Direction = frame.objectLight0Direction;
		look.objectLight0Color = frame.objectLight0Color;
		look.objectLight1Direction = frame.objectLight1Direction;
		look.objectLight1Color = frame.objectLight1Color;
		look.skyHorizonColor = frame.horizon;
		look.skyZenithColor = frame.zenith;
		if (toon)
		{
			finalColor = max(toonColor + emission, float3(0));
		}
		else if ((mesh.metadata.w & 1024) != 0)
		{
			finalColor = surface.rgb + emission;
		}
		else if ((mesh.metadata.w & 2048) != 0)
		{
			float coverage;
			finalColor = SharedGemShade(look, surface.rgb, averageAlbedo, input.world, mesh.emissiveRoughness.w,
				emission, sunVisibility, coverage, lookDerivatives);
			surface.a = max(surface.a, coverage);
		}
		else if ((mesh.metadata.w & 8192) != 0)
		{
			WaterFrame water;
			water.viewProj = float4x4(frame.clip0, frame.clip1, frame.clip2, frame.clip3);
			water.invViewProj = float4x4(frame.invClip0, frame.invClip1, frame.invClip2, frame.invClip3);
			water.cameraWorldPos = frame.camera; water.sunDirectionIntensity = frame.sunDirectionIntensity; water.sunColor = frame.sunColor;
			water.skyHorizonColor = frame.horizon; water.skyZenithColor = frame.zenith; water.skyVoidColor = frame.ground;
			water.skyParams = frame.skyParams; water.shadingParams = frame.shadingParams; water.shadowParams = float4(0, 0, 1, frame.counts.w);
			water.elapsedTime = frame.time.x; water.sceneDepthValid = true; water.sceneColorValid = true;
			water.explicitLodBias = frame.time.z;
			WaterMaterial material;
			material.baseColorFactor = mesh.color; material.emissiveFactor = float4(mesh.emissiveRoughness.xyz, 0);
			material.uvScroll = mesh.uvScroll.xy; material.roughnessFactor = mesh.emissiveRoughness.w; material.metallicFactor = mesh.factors.x;
			material.flags = mesh.metadata.w; material.albedoSlot = (uint(mesh.factors.w) & 1) != 0 ? 0 : 0xFFFFFFFFu;
			WaterDerivatives derivatives;
			derivatives.worldDx = lookDerivatives.worldDx; derivatives.worldDy = lookDerivatives.worldDy;
			derivatives.uvDx = lookDerivatives.uvDx * exp2(frame.time.z); derivatives.uvDy = lookDerivatives.uvDy * exp2(frame.time.z);
			float3 vertexColor = (mesh.metadata.w & 8) != 0 ? input.rawvertexColor : float3(1);
			if (any(vertexColor < float3(0)) || any(vertexColor > float3(1)) || dot(vertexColor, vertexColor) < 0.0025) { vertexColor = float3(1); }
			float coverage;
			finalColor = SharedWaterShade(water, material, albedo, materialSampler, sceneDepth, sceneAlbedo, derivatives, surface.rgb, surface.a, input.uv, input.rawUv,
				input.world, Ngeom, input.position.xy, vertexColor * mesh.color.rgb, sunVisibility, coverage);
			surface.a = coverage;
		}
		else if ((mesh.metadata.w & 64) != 0)
		{
			float3 vertexColor = (mesh.metadata.w & 8) != 0 ? input.rawvertexColor : float3(1);
			if (any(vertexColor < float3(0)) || any(vertexColor > float3(1)) || dot(vertexColor, vertexColor) < 0.0025) { vertexColor = float3(1); }
			float3 bakedLight = max(vertexColor * mesh.color.rgb, float3(1e-4));
			float3 skyShade = SkyGradient(Ngeom, L, frame.sunColor.rgb, frame.sunDirectionIntensity.w, frame.horizon.rgb, frame.zenith.rgb, frame.ground.rgb, frame.skyParams, frame.shadingParams.y, 1);
			float3 shadeLight = min(bakedLight, frame.ambient.rgb + skyShade);
			float facing = (mesh.metadata.w & 32) != 0 ? 1 : smoothstep(0, 0.1, dot(Ngeom, L));
			float bakedVisibility = frame.counts.y != 0 ? sunVisibility * facing : 1;
			float3 bakedLit = shadeLight * ao + (bakedLight - shadeLight) * bakedVisibility;
			finalColor = surface.rgb * (bakedLit / bakedLight) * SharedBlobShadowVisibility(frame.volumeCounts.xy, frame.blobs, input.world, (mesh.metadata.w & 32) != 0 ? 1 : saturate(Ngeom.y * 2)) + emission;
			if ((mesh.metadata.w & (32 | 64 | 512)) == (32 | 64))
			{
				float back = saturate(-dot(Ngeom, L)), into = saturate(dot(-V, L));
				float peak = max(max(surface.r, surface.g), max(surface.b, 1e-4));
				float3 glow = surface.rgb * lerp(float3(1), surface.rgb / peak, 0.6);
				finalColor += glow * (0.6 * back * (0.4 + 0.6 * into * into) * bakedVisibility * saturate(frame.shadingParams.w));
			}
		}
		else if ((mesh.metadata.w & 128) != 0)
		{
			float3 Nobj = Ngeom;
			if ((uint(mesh.factors.w) & 2) != 0) { Nobj = SharedObjectLitNormal(Ngeom, input.world, input.uv, tangentNormal, lookDerivatives); }
			float3 objectLight = frame.objectAmbient.rgb * ao
				+ frame.objectLight0Color.rgb * (saturate(dot(Nobj, frame.objectLight0Direction.xyz)) * sunVisibility)
				+ frame.objectLight1Color.rgb * saturate(dot(Nobj, frame.objectLight1Direction.xyz));
			finalColor = surface.rgb * pow(max(objectLight, float3(0)), float3(2.2));
			if ((uint(mesh.factors.w) & 4) != 0)
			{
				float3 key = pow(max(frame.objectLight0Color.rgb, float3(0)), float3(2.2)) * sunVisibility;
				float3 fill = pow(max(frame.objectLight1Color.rgb, float3(0)), float3(2.2));
				finalColor *= 1 - 0.35 * metallic;
				finalColor += ObjectLitSpecular(Nobj, V, frame.objectLight0Direction.xyz, roughness, F0) * key
					+ ObjectLitSpecular(Nobj, V, frame.objectLight1Direction.xyz, roughness, F0) * fill;
				float2 env = EnvBrdfApprox(roughness, saturate(dot(Nobj, V)));
				float3 sky = SkyGradient(reflect(-V, Nobj), L, frame.sunColor.rgb, frame.sunDirectionIntensity.w, frame.horizon.rgb, frame.zenith.rgb, frame.ground.rgb, frame.skyParams, frame.shadingParams.y, roughness);
				finalColor += sky * (F0 * env.x + env.y) * (ao * 0.75);
			}
			finalColor += emission;
			if ((mesh.metadata.w & 16384) != 0)
			{
				finalColor = max(finalColor + SharedCharacterLook(look, surface.rgb, surface.a, mesh.factors.z, (mesh.metadata.w & 4) != 0,
					Nobj, V, input.world, input.uv, roughness, emission, sunVisibility, ao, lookDerivatives), float3(0));
			}
			if ((mesh.metadata.w & 4096) != 0)
			{
				float3 key = pow(max(frame.objectLight0Color.rgb, float3(0)), float3(2.2)) * sunVisibility;
				finalColor += key * lerp(surface.rgb, float3(1), 0.6) * (PickupHighlight(N, V, frame.objectLight0Direction.xyz, roughness) * 0.2);
			}
		}
		if ((mesh.metadata.w & 32768) != 0)
			finalColor += SharedGrassBacklight(surface.rgb, V, L, frame.sunColor.rgb, frame.sunDirectionIntensity.w, sunVisibility, mesh.grassParams.w);
		float fogAmount = frame.skyParams.z > 0 ? 0 : HeightFogAmount(frame.camera.xyz, input.world, frame.fogParams.x, frame.fogParams.y, frame.fogParams.w);
		if (frame.skyParams.z <= 0 && (mesh.metadata.w & (512 | 1024 | 256 | 65536)) == 0)
		{
			float aerial = 0.22 * saturate(frame.shadingParams.w) * smoothstep(50, 450, length(input.world - frame.camera.xyz));
			finalColor = lerp(finalColor, float3(0.36, 0.47, 0.92), max(aerial - fogAmount, 0));
		}
		if (fogAmount > 0)
		{
			float3 fog = HeightFogColor(SafeNormal(input.world - frame.camera.xyz, N), L, frame.sunColor.rgb, frame.sunDirectionIntensity.w,
				frame.horizon.rgb, frame.zenith.rgb, frame.ground.rgb, frame.fogParams.z, frame.skyParams, frame.shadingParams.y);
			finalColor = lerp(finalColor, fog, fogAmount);
		}
		finalColor *= 1 - SharedDarknessVolumeAmount(frame.volumeCounts.z, frame.darkness, frame.camera.xyz, input.world);
		EffectData effect = effects[mesh.metadata.x];
		if (DistanceFadeDiscard(mesh.distanceFade.xy, input.world, frame.visibilityCamera.xyz, input.position.xy)) { discard; }
		if (effect.params.w != 0) { return ShadeProcedural(input, effect); }
		return float4(finalColor, (mesh.metadata.w & 2) != 0 ? saturate(surface.a) : edgeCoverage);

	}
	if ((mesh.metadata.w & 4) != 0 && surface.a < mesh.factors.z) { discard; }
	if (DistanceFadeDiscard(mesh.distanceFade.xy, input.world, frame.visibilityCamera.xyz, input.position.xy)) { discard; }
	EffectData effect = effects[mesh.metadata.x];
	if (effect.params.w != 0) { return ShadeProcedural(input, effect); }
	return float4(EncodeSrgb(surface.rgb + emission), surface.a);
}

[shader("fragment")]
float4 outlineMain(VertexOutput input) : SV_Target
{
	MeshData mesh = meshes[input.instance];
	const float4 base = input.color * albedo.Sample(materialSampler, input.uv);
	if ((mesh.metadata.w & 4) != 0 && base.a < mesh.factors.z) { discard; }
	if (DistanceFadeDiscard(mesh.distanceFade.xy, input.world, frame.visibilityCamera.xyz, input.position.xy)) { discard; }
	const float3 L = SafeNormal(frame.sunDirectionIntensity.xyz, float3(0, 1, 0));
	const float3 light = AnimeAmbient(float3(0, 1, 0), L) + AnimeSun() * (kAnimeShadeSun * max(AnimeOpenSky(input.world, L, input.position.xy), kAnimeBounce));
	float3 color = base.rgb * mesh.anime.outline.rgb * light;
	const float fogAmount = frame.skyParams.z > 0 ? 0 : HeightFogAmount(frame.camera.xyz, input.world, frame.fogParams.x, frame.fogParams.y, frame.fogParams.w);
	color = lerp(color, HeightFogColor(normalize(input.world - frame.camera.xyz), L, frame.sunColor.rgb, frame.sunDirectionIntensity.w,
		frame.horizon.rgb, frame.zenith.rgb, frame.ground.rgb, frame.fogParams.z, frame.skyParams, frame.shadingParams.y), fogAmount);
	return float4(color * (1 - SharedDarknessVolumeAmount(frame.volumeCounts.z, frame.darkness, frame.camera.xyz, input.world)), 1);
}
[shader("fragment")]
AuxiliaryOutput auxiliaryMain(VertexOutput input, bool front : SV_IsFrontFace)
{
#ifdef AE_WEB_CUSTOM_MATERIAL
	AuxiliaryOutput graphOutput = ShadeGraphAuxiliary(input, front);
	if (DistanceFadeDiscard(meshes[input.instance].distanceFade.xy, input.world, frame.visibilityCamera.xyz, input.position.xy)) { discard; }
	return graphOutput;
#endif
	MeshData mesh = meshes[input.instance];
	float2 uvDx = ddx(input.rawUv) * exp2(frame.time.z), uvDy = ddy(input.rawUv) * exp2(frame.time.z);
	float4 base = albedo.SampleGrad(materialSampler, input.rawUv, uvDx, uvDy);
	float alpha = input.color.a * albedo.SampleGrad(materialSampler, input.uv, uvDx, uvDy).a;
	float3 orm = metallicRoughness.SampleGrad(materialSampler, input.rawUv, uvDx, uvDy).rgb;
	float3 N = SafeNormal(input.prepassNormal, float3(0, 1, 0)) * (front ? 1 : -1);
	float3 dx = ddx(N), dy = ddy(N);
	float roughness = clamp(mesh.emissiveRoughness.w * orm.g, 0.04, 1);
	roughness = sqrt(saturate(roughness * roughness + min(2 * 0.15915494 * (dot(dx, dx) + dot(dy, dy)), 0.18)));
	float3 vertexColor = (mesh.metadata.w & 8) != 0 ? input.rawvertexColor : float3(1);
	if (any(vertexColor < float3(0)) || any(vertexColor > float3(1)) || dot(vertexColor, vertexColor) < 0.0025) { vertexColor = float3(1); }
	if ((mesh.metadata.w & (2 | 512)) != 0 || ((mesh.metadata.w & 4) != 0 && alpha < mesh.factors.z)) { discard; }
	if (DistanceFadeDiscard(mesh.distanceFade.xy, input.world, frame.visibilityCamera.xyz, input.position.xy)) { discard; }
	AuxiliaryOutput output;
	output.depth = input.position.z;
	output.surface = float4(EncodeOctNormal(N), saturate(roughness), saturate(mesh.factors.x * orm.b));
	output.baseColor = float4(saturate(mesh.color.rgb * base.rgb * vertexColor), 1);
	return output;
}
