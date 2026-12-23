// Light on a coarse grid, for automatic exposure, and the way from linear light to the screen.
import common;

struct Params
{
    uint2 size;
    float to_nits;    // from stored values
    float gain;       // from stored values to display-referred values, 1 being the exposure's white
    uint curve;       // 0: clip, 1: filmic
    float bloom;      // the share of the light that `spread` replaces, or 0
    float2 spread_texel;  // the share of `spread` that a texel is; it covers 2 x 2 pixels
    Texture2D<float4> source;
    Texture2D<float4> albedo;
    Texture2D<float> depth;
    WTexture2D<float4> target;
    Texture2D<float4> spread;  // see bloom.slang
    SamplerState clamped;
}
ParameterBlock<Params> params;

// The brightness that a grey card would have in place of what is seen: like a hand-held light meter, this measures the
// light and not the surfaces, so a white room stays white and a dark one dark. A clear sky is about as bright as a
// surface of albedo 0.2 below it. The CPU sorts the cells, so no atomics are needed.
public static const uint2 kGrid = uint2(64, 36);
[shader("compute")][numthreads(8, 4, 1)]
void measure(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= kGrid)) return;
    const uint side = 8;
    float sum = 0;
    for (uint i = 0; i < side * side; ++i)
    {
        float2 p = (float2(id.xy) + (float2(i % side, i / side) + 0.5) / side) / float2(kGrid) * float2(params.size);
        int3 at = int3(int2(p), 0);
        float reflects = params.depth.Load(at) > 0 ? clamp(luminance(params.albedo.Load(at).rgb), 0.04, 0.9) : 0.2;
        sum += luminance(params.source.Load(at).rgb) * 0.18 / reflects;
    }
    params.target.Store(id.xy, float4(sum / (side * side) * params.to_nits, 0, 0, 0));
}

// The look of film as ACES defines it for SDR screens: deep shadows, a long shoulder, and bright colours that fade to white.
// Our own small curve, fitted to the Academy's published transform by tests/render/tone_reference.py, which also shows how
// close it comes; blue keeps its hue, where ACES turns it violet. Channels are mixed into wider primaries, bent, and mixed
// back. It shows everything one stop brighter than ACES does, as Unreal does by default: ACES is made for cinema exposure,
// and alone puts middle grey at 0.10 of white. Here 0.18 comes out at 0.26 (140 of 255), and white paper in that light at 0.7.
float3 filmic(float3 c)
{
    const float3x3 into = float3x3(0.6039, 0.3777, 0.0184, 0.0741, 0.8993, 0.0266, 0.0267, 0.1438, 0.8295);
    const float3x3 back = float3x3(1.5238, -0.5262, 0.0024, -0.0999, 1.1249, -0.0250, -0.0046, -0.1109, 1.1155);
    const float a = 4.6507, b = 0.0654, d = 4.5555, e = 2.0889, stop = 2;
    c = mul(into, min(c, 1e6) * stop);
    return mul(back, c * (a * c + b) / (c * (d * c + e) + 1));
}
float3 to_srgb(float3 c) { return select(c <= 0.0031308, c * 12.92, 1.055 * pow(max(c, 1e-6), 1 / 2.4) - 0.055); }

[shader("compute")][numthreads(8, 8, 1)]
void tone_map(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    float3 c = max(params.source.Load(int3(id.xy, 0)).rgb, 0);
    if (params.bloom > 0)
    {
        float3 spread = params.spread.SampleLevel(params.clamped, (float2(id.xy) + 0.5) / 2 * params.spread_texel, 0).rgb;
        c = lerp(min(c, 65000), spread, params.bloom);
    }
    c *= params.gain;
    c = saturate(params.curve == 1 ? filmic(c) : c);
    // Less than one 8-bit step of noise, the same in every image, hides banding.
    float2 noise = sample_2d(id.xy, 77, 0);
    params.target.Store(id.xy, float4(to_srgb(c) + (noise.x + noise.y - 1) / 255, 1));
}
