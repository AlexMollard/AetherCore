// Dear ImGui's fragment stage, with one addition: an image drawn smaller than its texture (the scene
// viewport rendered above panel size) averages the texels under each pixel instead of skipping them.

[[vk::binding(0, 0)]] Texture2D g_texture;
[[vk::binding(0, 1)]] SamplerState g_sampler;

struct FragmentInput
{
	[[vk::location(0)]] float4 color;
	[[vk::location(1)]] float2 uv;
};

[shader("fragment")]
float4 main(FragmentInput input) : SV_Target0
{
	uint width, height, levels;
	g_texture.GetDimensions(0, width, height, levels);
	const float2 footprint = fwidth(input.uv);
	const float2 texels = footprint * float2(width, height);
	if (levels > 1 || all(texels <= 1.01))
	{
		return input.color * g_texture.Sample(g_sampler, input.uv);
	}
	// One bilinear tap covers two texels; four a side is right up to an eighth of the size.
	const int2 grid = clamp(int2(ceil(texels * 0.5)), 2, 4);
	float4 sum = 0;
	for (int y = 0; y < grid.y; ++y)
	{
		for (int x = 0; x < grid.x; ++x)
		{
			sum += g_texture.SampleLevel(g_sampler, input.uv + footprint * ((float2(x, y) + 0.5) / float2(grid) - 0.5), 0);
		}
	}
	return input.color * sum / float(grid.x * grid.y);
}
