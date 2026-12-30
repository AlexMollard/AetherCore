// Depth of field: a lens focuses one plane, and everything else lands as a disc.
//
// The size of that disc is optics, not a stylistic radius. Focal length and aperture are
// authored on the camera, AetherCore.cpp folds the constant part into one coefficient,
// and all that is left here is |d - S| / d.
//
// Gathering, not scattering. A lens really does SPREAD each point over its disc, which a
// rasteriser cannot do directly - so instead each pixel asks its neighbours "is your disc
// wide enough to reach me?" and averages the ones that say yes. That test is what keeps a
// sharp foreground from smearing into a blurred background: a sharp pixel's disc is a
// point, so it never reaches anywhere it should not, however blurred its neighbour is.
//
// Half resolution, because the output is by definition out of focus. There is no detail
// in it to lose, and the taps get a free 2x2 average from sampling the full-res colour
// bilinearly.

#include "include/PostEffectResources.slangh"

#include "include/FullScreenTriangle.slangh"
#include "include/ShadowSampling.slangh"
#include "include/DepthOfField.slangh"

struct DofPush
{
	AE_POST_ADDRESS frameConstantsAddr;
	uint     hdrSlot;
	uint     depthSlot;
	uint     width;   // half-res target
	uint     height;
	float    focusDistance;
	float    cocCoeff;
	float    maxCocPixels;
};
AE_POST_PUSH(DofPush)

// Enough of the disc to read as bokeh rather than a ring of copies. A Vogel spiral
// spreads them evenly at any count, so this is a straight cost dial.
static const uint kTaps = 24u;

float ViewDistance(float ndcDepth, float2 uv, AE_POST_FRAME_REF fc)
{
	const float4 clip = float4(uv * 2.0f - 1.0f, ndcDepth, 1.0f);
	const float4 world = mul(AE_POST_FIELD(fc, invViewProj), clip);
	return distance(world.xyz / max(world.w, 1e-6f), AE_POST_FIELD(fc, cameraWorldPos).xyz);
}

// Blur circle DIAMETER in full-resolution pixels, signed: negative in front of the focus
// plane, positive behind it. The sign only tells near from far; the disc uses the size.
float CircleOfConfusion(float ndcDepth, float2 uv, AE_POST_FRAME_REF fc, float fullHeight)
{
	if (ndcDepth >= 1.0f)
	{
		// Sky sits at infinity, which is as far out of focus as anything gets.
		return pc.maxCocPixels;
	}
	const float d = ViewDistance(ndcDepth, uv, fc);
	const float signedGap = d - pc.focusDistance;
	const float coc = pc.cocCoeff * fullHeight * abs(signedGap) / max(d, 1e-4f);
	return clamp(coc, 0.0f, pc.maxCocPixels) * ((signedGap < 0.0f) ? -1.0f : 1.0f);
}

[shader("fragment")]
float4 fragmentMain(float4 svPos : SV_Position) : SV_Target0
{
	AE_POST_FRAME_REF fc = AE_POST_LOAD_FRAME(pc.frameConstantsAddr);

	const int2 coord = int2(svPos.xy);
	const float2 halfSize = float2(pc.width, pc.height);
	const float2 fullSize = halfSize * 2.0f;
	const float2 uv = (float2(coord) + 0.5f) / halfSize;

	const int2 fullCoord = coord * 2;
	const float centreDepth = g_textures[pc.depthSlot].Load(int3(fullCoord, 0)).r;
	const float centreCoc = CircleOfConfusion(centreDepth, uv, fc, fullSize.y);

	// Radius in HALF-res pixels: the value is a full-res diameter, so halve it for a
	// radius and halve it again for the resolution.
	const float centreRadius = abs(centreCoc) * 0.25f;

	// Near and far are gathered SEPARATELY, because they occlude differently.
	//
	// Something behind the focus plane is hidden by whatever is in front of it, so its
	// blur has to stay behind the silhouette that covers it. Something in FRONT of the
	// focus plane is not hidden by anything - the lens spreads it over the background,
	// and its own outline dissolves. A single accumulator cannot express both: with one
	// pool the output alpha can only describe how defocused THIS pixel is, so a sharp
	// background pixel under a blurred foreground reports alpha 0 and keeps its sharp
	// value. The foreground then stops dead at its own silhouette - a hard edge on the
	// one part of the image that should have none.
	//
	// A tap is near field only if it is both in front of focus and actually defocused;
	// a sharp near tap belongs with the far pool, where its own outline is preserved.
	const bool centreIsNear = (centreCoc < 0.0f) && (abs(centreCoc) > kDofFullResPixels);

	// The centre is a tap like any other and must carry the same weight, or it wins by
	// default. A tap's weight is 1/r^2 because a wide disc spreads the same light over
	// more area; giving the centre a flat 1.0 while its neighbours each got 1/36 left a
	// fully defocused pixel still 60% its own sharp value, and the silhouette of a sphere
	// well outside the focus plane softened by two pixels instead of twenty-four.
	// It stands for the area of its own texel, in the units the spiral below uses.
	const float centreWeight = 0.318f / max(centreRadius * centreRadius, 1.0f);
	const float3 centreColour = g_textures[pc.hdrSlot].SampleLevel(g_linearSampler, uv, 0.0f).rgb;

	float3 farSum = centreIsNear ? float3(0.0f, 0.0f, 0.0f) : centreColour * centreWeight;
	float farWeight = centreIsNear ? 0.0f : centreWeight;
	float3 nearSum = centreIsNear ? centreColour * centreWeight : float3(0.0f, 0.0f, 0.0f);
	float nearWeight = centreIsNear ? centreWeight : 0.0f;

	// Accumulated only over the spiral, never the centre: the spiral's taps already divide
	// the whole search disc between them, and the centre is an extra sample at the origin.
	float nearCoverageWeight = 0.0f;

	// The gather radius has to cover the widest disc that could reach here, not this
	// pixel's own. A sharp pixel in front of a blurred background still needs to collect
	// from it, and its own radius is zero.
	const float searchRadius = max(centreRadius, pc.maxCocPixels * 0.25f);
	if (searchRadius > 0.5f)
	{
		// Rotate each pixel's spiral so the taps do not land on the same angles
		// everywhere, which would show the disc as a fixed star pattern.
		const float phi = InterleavedGradientNoise(svPos.xy) * kTwoPi;

		// The taps crowd towards the middle, and each is weighted by the ring of the disc it
		// stands for. Spread evenly, a pixel whose own disc is a third of the search radius
		// was left with three or four taps, and thin lines came out as dots.
		float innerArea = 0.0f;

		[unroll]
		for (uint i = 0u; i < kTaps; ++i)
		{
			const float outerArea = pow(float(i + 1u) / float(kTaps), 1.5f);
			const float area = (outerArea - innerArea) * searchRadius * searchRadius;
			innerArea = outerArea;
			const float angle = float(i) * 2.39996323f + phi;
			const float2 offset = pow((float(i) + 0.5f) / float(kTaps), 0.75f) * searchRadius * float2(cos(angle), sin(angle));
			const float dist = length(offset);
			const float2 tapUv = clamp((float2(coord) + 0.5f + offset) / halfSize, 0.0f, 1.0f);

			const int2 tapFull = clamp(int2(tapUv * fullSize), int2(0, 0), int2(int(fullSize.x) - 1, int(fullSize.y) - 1));
			const float tapDepth = g_textures[pc.depthSlot].Load(int3(tapFull, 0)).r;
			const float tapCoc = CircleOfConfusion(tapDepth, tapUv, fc, fullSize.y);
			const float tapRadius = abs(tapCoc) * 0.25f;

			// The whole test: does this neighbour's disc actually cover this pixel? A
			// half-texel of slack keeps the transition from quantising into rings.
			if (tapRadius + 0.5f < dist)
			{
				continue;
			}

			// A wide disc spreads the same light over more area, so it arrives dimmer.
			// Without this a single bright out-of-focus pixel dominates everything its
			// disc touches and reads as a hard blob rather than as bokeh.
			const float w = area / max(tapRadius * tapRadius, 1.0f);
			const float3 tapColour = g_textures[pc.hdrSlot].SampleLevel(g_linearSampler, tapUv, 0.0f).rgb;

			if (tapCoc < 0.0f && abs(tapCoc) > kDofFullResPixels)
			{
				nearSum += tapColour * w;
				nearWeight += w;
				nearCoverageWeight += w * DofHalfResShare(tapCoc);
			}
			else
			{
				farSum += tapColour * w;
				farWeight += w;
			}
		}
	}

	// The far pool can legitimately come up EMPTY. Inside a near silhouette every
	// background tap is sharp, and a sharp tap's disc is a point - so it correctly fails
	// the reach test and contributes nothing. Dividing by that empty weight yields black,
	// and compositing the near field over black darkens the inside of every near edge:
	// measured as a ring dipping to 104 against a 117 backdrop, a dark halo exactly where
	// the silhouette should be dissolving.
	//
	// What is behind the near object there is genuinely unknown - it is occluded, and a
	// gather cannot invent it. The centre's own colour is the one honest estimate of what
	// this pixel shows, so the near field blends toward that instead of toward nothing.
	// Outside the silhouette the centre is itself a far sample, so farWeight is never zero
	// there and this changes nothing.
	const float3 farColour = (farWeight > 1e-4f) ? (farSum / farWeight) : centreColour;
	const float3 nearColour = (nearWeight > 1e-4f) ? (nearSum / nearWeight) : centreColour;

	// How much of the lens the near field blocks, derived rather than dialled in.
	//
	// Each tap stands for a known area of the search disc. A near tap of radius r was
	// itself smeared across pi*r^2 by the lens, so the share of the aperture looking at it
	// is the ratio of those two areas - which is the weight already in hand. Summing over
	// the near taps gives the blocked fraction directly.
	//
	// It lands where it should at both ends: a pixel entirely inside a near object whose
	// blur fills the search disc collects the whole disc over R^2 and comes out at
	// exactly 1, and a small near object that fills only its own narrower disc still
	// reaches 1 because its taps are correspondingly heavier. Nothing to tune.
	const float nearCoverage = saturate(nearCoverageWeight);

	// Alpha is how far this pixel has left focus: nothing until the disc is wide enough
	// for half resolution to hold it. A pixel that is
	// itself sharp still has to yield to a near disc lying over it, so whichever of the
	// two claims more wins.
	const float farBlend = DofHalfResShare(centreCoc);
	const float alpha = max(farBlend, nearCoverage);

	// The colour has to be what belongs at THIS alpha, not the finished pixel.
	//
	// The tonemap composites lerp(sharp, thisColour, alpha), so a near edge carrying
	// coverage c would otherwise land twice: once mixing the near field in at c here,
	// and again as the alpha the blend applies - leaving c^2 of it. At 35% coverage that
	// is 12%, and it was measured: the orange bled about a third as far past the
	// silhouette as its circle of confusion says it should.
	//
	// So each field is weighted by the share of the blend it is entitled to and the sum
	// divided back out by alpha, which the composite then multiplies straight back in.
	// Every case falls out of it: pure far gives farColour at alpha 1, pure near gives
	// nearColour at alpha 1, and a near edge over a sharp background gives nearColour at
	// alpha c - so the composite mixes it exactly once, at c.
	const float3 colour = (farColour * farBlend * (1.0f - nearCoverage) + nearColour * nearCoverage) / max(alpha, 1e-4f);

	return float4(colour, alpha);
}
