// The way to the screen as it was before bloom, local exposure and vignette, and with only one of them: what lens_test.cpp holds
// the pictures of shaders/display.slang against when an effect is off. Whoever changes the tone curve there changes it here.
import common;

struct Params  // as in display.slang
{
    uint2 size;
    float to_nits, gain;
    uint curve;
    float bloom, local, middle;
    float2 spread_texel, cells_per_pixel;
    float vignette;
    uint pad0, pad1, pad2;
    Texture2D<float4> source;
    Texture2D<float4> albedo;
    Texture2D<float> depth;
    Texture2D<float4> emissive;
    WTexture2D<float4> target;
    Texture2D<float4> spread;
    Texture2D<float4> surroundings;
    SamplerState clamped;
    uint2 drawn, pad;
}
ParameterBlock<Params> params;

float3 filmic(float3 c)
{
    const float3x3 into = float3x3(0.6039, 0.3777, 0.0184, 0.0741, 0.8993, 0.0266, 0.0267, 0.1438, 0.8295);
    const float3x3 back = float3x3(1.5238, -0.5262, 0.0024, -0.0999, 1.1249, -0.0250, -0.0046, -0.1109, 1.1155);
    const float a = 4.6507, b = 0.0654, d = 4.5555, e = 2.0889, stop = 2.9;
    c = mul(into, min(c, 1e6) * stop);
    return mul(back, c * (a * c + b) / (c * (d * c + e) + 1));
}
float3 to_srgb(float3 c) { return select(c <= 0.0031308, c * 12.92, 1.055 * pow(max(c, 1e-6), 1 / 2.4) - 0.055); }

float3 light(uint2 id) { return max(params.source.Load(int3(id, 0)).rgb, 0); }
void show(uint2 id, float3 c)
{
    c = saturate(params.curve == 1 ? filmic(c) : c);
    float2 noise = sample_2d(id, 77, 0);
    params.target.Store(id, float4(to_srgb(c) + (noise.x + noise.y - 1) / 255, 1));
}

[shader("compute")][numthreads(8, 8, 1)]
void plain(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    show(id.xy, light(id.xy) * params.gain);
}

[shader("compute")][numthreads(8, 8, 1)]
void only_bloom(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    float3 spread = params.spread.SampleLevel(params.clamped, (float2(id.xy) + 0.5) / 2 * params.spread_texel, 0).rgb;
    show(id.xy, lerp(min(light(id.xy), 65000), spread, params.bloom) * params.gain);
}

[shader("compute")][numthreads(8, 8, 1)]
void only_local_exposure(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    float3 c = light(id.xy);
    float2 fit = params.surroundings.SampleLevel(params.clamped, (float2(id.xy) + 0.5) * params.cells_per_pixel, 0).rg;
    show(id.xy, c * (params.gain * exp2((params.middle - fit.x * stops_from_grey(c) - fit.y) * params.local)));
}

[shader("compute")][numthreads(8, 8, 1)]
void only_vignette(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    float2 size = params.size, slope = ((float2(id.xy) + 0.5) * 2 / size - 1) * (size / length(size)) * 0.618;
    float cos2 = 1 / (1 + dot(slope, slope));
    show(id.xy, light(id.xy) * (params.gain * lerp(1, cos2 * cos2, params.vignette)));
}
