// Light on a coarse grid, for automatic exposure, and the way from linear light to the screen.
import common;

struct Params
{
    uint2 size;
    float to_nits;    // from stored values
    float gain;       // from stored values to display-referred values, 1 being the exposure's white
    uint curve;       // 0: clip, 1: filmic
    float bloom;      // the share of the light that `spread` replaces, or 0
    float local;      // how much of the surroundings' distance from middle grey is taken back, or 0
    float middle;     // stops from middle grey that the picture is meant to have
    float2 spread_texel;     // the share of `spread` that a texel is; it covers 2 x 2 pixels
    float2 cells_per_pixel;  // from pixels to the coordinates of `surroundings`
    float vignette;          // the share of a lens's natural falloff towards the corners, or 0
    uint pad0, pad1, pad2;
    Texture2D<float4> source;
    Texture2D<float4> albedo;
    Texture2D<float> depth;
    Texture2D<float4> emissive;
    WTexture2D<float4> target;
    Texture2D<float4> spread;  // see bloom.slang
    Texture2D<float4> surroundings;  // see local_exposure.slang
    SamplerState clamped;
    uint2 drawn;  // the size of albedo, depth and emissive; that of source is `size`
    uint2 pad;
}
ParameterBlock<Params> params;

// The brightness of what light falls on, and that of light sources, each the mean of its pixels in a cell. The first counts
// mostly as a camera's meter does, which measures the picture, and to a quarter as a hand-held one, which measures the light
// itself: so white rooms still come out brighter than dark ones. A clear sky is about as bright as a surface of albedo 0.2
// below it. The CPU sorts the cells, so no atomics are needed.
static const float kOfTheLight = 0.25;  // 0: a camera's meter, 1: a hand-held one
public static const uint2 kGrid = uint2(64, 36);
[shader("compute")][numthreads(8, 4, 1)]
void measure(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= kGrid)) return;
    const uint side = 8;
    float lit = 0, sources = 0;
    uint lit_pixels = 0, source_pixels = 0;
    for (uint i = 0; i < side * side; ++i)
    {
        float2 p = (float2(id.xy) + (float2(i % side, i / side) + 0.5) / side) / float2(kGrid) * float2(params.size);
        int2 at = int2(p * float2(params.drawn) / float2(params.size));
        float emitted = luminance(params.emissive.Load(int3(at, 0)).rgb), reflected = max(luminance(params.source.Load(int3(int2(p), 0)).rgb) - emitted, 0);
        if (emitted > reflected) { sources += emitted; ++source_pixels; continue; }
        // The rim of a light source is part of it, as the picture is smooth there and what was emitted last is not.
        float near = 0;
        for (uint k = 0; k < 4; ++k)
        {
            int2 beside = clamp(at + int2(k == 0 ? 1 : k == 1 ? -1 : 0, k == 2 ? 1 : k == 3 ? -1 : 0), 0, int2(params.drawn) - 1);
            near = max(near, luminance(params.emissive.Load(int3(beside, 0)).rgb));
        }
        if (near > reflected) continue;
        float reflects = params.depth.Load(int3(at, 0)) > 0 ? clamp(luminance(params.albedo.Load(int3(at, 0)).rgb), 0.04, 0.9) : 0.2;
        lit += reflected * pow(0.18 / reflects, kOfTheLight);
        ++lit_pixels;
    }
    params.target.Store(id.xy, float4(lit / max(lit_pixels, 1), sources / max(source_pixels, 1), 0, 0) * params.to_nits);
}

// The look of film as ACES defines it for SDR screens: deep shadows, a long shoulder, and bright colours that fade to white.
// Our own small curve, fitted to the Academy's published transform by tests/render/tone_reference.py, which also shows how
// close it comes; blue keeps its hue, where ACES turns it violet. Channels are mixed into wider primaries, bent, and mixed
// back. It shows everything 1.54 stops brighter than ACES does, because ACES is made for cinema exposure and alone puts middle
// grey at 0.10 of white. One stop is Unreal's default compensation; the rest, 1.45 times, was measured on grey cards that Unreal
// showed (docs/research/default-look.md). Here 0.18 comes out at 0.39 (168 of 255), and white paper in that light at 0.8.
float3 filmic(float3 c)
{
    const float3x3 into = float3x3(0.6039, 0.3777, 0.0184, 0.0741, 0.8993, 0.0266, 0.0267, 0.1438, 0.8295);
    const float3x3 back = float3x3(1.5238, -0.5262, 0.0024, -0.0999, 1.1249, -0.0250, -0.0046, -0.1109, 1.1155);
    const float a = 4.6507, b = 0.0654, d = 4.5555, e = 2.0889, stop = 2.9;
    c = mul(into, min(c, 1e6) * stop);
    return mul(back, c * (a * c + b) / (c * (d * c + e) + 1));
}
// What a lens lets through away from the centre: the fourth power of the cosine of the angle, here as for 35 mm on full frame,
// whose corners are 32 degrees out. The angle does not follow the camera's, so that wide views do not end in the dark.
float falloff(uint2 pixel)
{
    float2 p = (float2(pixel) + 0.5) * 2 / float2(params.size) - 1, shape = float2(params.size) / length(float2(params.size));
    float2 slope = p * shape * 0.618;
    float cos2 = 1 / (1 + dot(slope, slope));
    return cos2 * cos2;
}
float3 to_srgb(float3 c) { return select(c <= 0.0031308, c * 12.92, 1.055 * pow(max(c, 1e-6), 1 / 2.4) - 0.055); }

[shader("compute")][numthreads(8, 8, 1)]
void tone_map(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.size)) return;
    float3 c = max(params.source.Load(int3(id.xy, 0)).rgb, 0);
    float exposure = params.gain;
    if (params.local > 0)
    {
        float2 fit = params.surroundings.SampleLevel(params.clamped, (float2(id.xy) + 0.5) * params.cells_per_pixel, 0).rg;
        exposure *= exp2((params.middle - fit.x * stops_from_grey(c) - fit.y) * params.local);
    }
    if (params.bloom > 0)
    {
        float3 spread = params.spread.SampleLevel(params.clamped, (float2(id.xy) + 0.5) / 2 * params.spread_texel, 0).rgb;
        c = lerp(min(c, 65000), spread, params.bloom);
    }
    if (params.vignette > 0) exposure *= lerp(1, falloff(id.xy), params.vignette);
    c *= exposure;
    c = saturate(params.curve == 1 ? filmic(c) : c);
    // Less than one 8-bit step of noise, the same in every image, hides banding.
    float2 noise = sample_2d(id.xy, 77, 0);
    params.target.Store(id.xy, float4(to_srgb(c) + (noise.x + noise.y - 1) / 255, 1));
}
