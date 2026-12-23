// Light on a coarse grid, for automatic exposure, and the way from linear light to the screen.
import common;

struct Params
{
    uint2 size;
    float to_nits;    // from stored values
    float gain;       // from stored values to display-referred values, 1 being the exposure's white
    uint curve;       // 0: clip, 1: filmic
    uint pad0, pad1, pad2;
    Texture2D<float4> source;
    Texture2D<float4> albedo;
    Texture2D<float> depth;
    WTexture2D<float4> target;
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

// A film-like curve: a power law in the shadows (contrast) and a soft shoulder. Middle grey comes out a little lighter,
// at 0.24, white in the same light at 0.75, and three stops below grey at 0.02. Channels
// are first mixed a little, so that very bright colours fade to white, and separated again afterwards.
float3 filmic(float3 c)
{
    const float contrast = 1.3, grey = 0.18, shown = 0.24, mix = 0.1;
    c = max(lerp(c, luminance(c), mix), 0);
    float3 p = pow(c, contrast);
    c = p / (p + pow(grey, contrast) * (1 / shown - 1));
    return max((c - luminance(c) * mix) / (1 - mix), 0);
}
float3 to_srgb(float3 c) { return select(c <= 0.0031308, c * 12.92, 1.055 * pow(max(c, 1e-6), 1 / 2.4) - 0.055); }

[shader("compute")][numthreads(8, 8, 1)]
void tone_map(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    float3 c = max(params.source.Load(int3(id.xy, 0)).rgb, 0) * params.gain;
    c = saturate(params.curve == 1 ? filmic(c) : c);
    // Less than one 8-bit step of noise, the same in every image, hides banding.
    float2 noise = sample_2d(id.xy, 77, 0);
    params.target.Store(id.xy, float4(to_srgb(c) + (noise.x + noise.y - 1) / 255, 1));
}
