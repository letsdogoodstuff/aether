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

// The look of film as ACES defines it for SDR screens, set to what Unreal 5.8 showed of 256 cards: deep shadows, a long shoulder, and
// bright colours that fade to white. Steps 2 to 4 and the shares of 0.96 and 0.93 are the Academy's, published with ACES 1.3 (its
// licence: docs/licenses/aces.txt); step 1 and the curve were chosen and fitted by those cards. Together they come within 0.71 of 255
// of them on average, 14.4 at worst (tests/render/tone_reference.py, docs/research/default-look.md).
// Here 0.18 comes out at 0.39 (169 of 255), and white paper in that light at 0.8.
float3 filmic(float3 c)
{
    const float3x3 to_ap1 = float3x3(0.613097, 0.339523, 0.047379, 0.070194, 0.916354, 0.013452, 0.020616, 0.109570, 0.869815);
    const float3 brightness = float3(0.272229, 0.674082, 0.053690);
    c = mul(to_ap1, min(c, 1e6));
    // 1. Bright, strong colours move towards wider primaries: by their saturation, times a response curve of their brightness.
    const float3x3 wider = float3x3(1.4442, -0.3758, -0.0684, -0.0900, 1.1009, -0.0109, -0.0252, -0.0946, 1.1198);
    const float half_way = 0.0145;  // the cube of the brightness at which the curve is at a half, 0.24
    float high = max(c.r, max(c.g, c.b)), low = min(c.r, min(c.g, c.b)), y = max(dot(c, brightness), 0), cube = y * y * y;
    c = lerp(c, mul(wider, c), (high - low) / max(high, 1e-9) * (cube / (cube + half_way)));
    // 2. Blue light would turn violet where it gets bright: 0.6 of the Academy's cure. It is a way to work, so `back` undoes it after the curve.
    const float3x3 less_blue = float3x3(0.963184, 0, 0.036816, 0, 0.898476, 0.101524, 0, 0, 1);
    c = max(mul(less_blue, c), 0);
    // 3. Strong reds get a little darker, by a smooth bump over 135 degrees of hue around red in the Academy's widest primaries.
    const float3x3 to_ap0 = float3x3(0.695452, 0.140679, 0.163869, 0.044795, 0.859671, 0.095534, -0.005526, 0.004025, 1.001501);
    float3 v = mul(to_ap0, c);
    float most = max(v.r, max(v.g, v.b)), saturation = max(most - max(min(v.r, min(v.g, v.b)), 1e-10), 0) / max(most, 0.01);
    float along = 2 * v.r - v.g - v.b, across = v.g - v.b;
    float hue = acos(clamp(along / max(sqrt(along * along + 3 * across * across), 1e-9), -1, 1)) * 1.697653, rest = max(2 - hue, 0);
    float bump = hue < 1 ? 1 + hue * hue * (0.75 * hue - 1.5) : rest * rest * rest / 4;
    c = max(c + float3(1.451439, -0.076554, 0.008316) * (bump * saturation * (0.03 - v.r) * 0.18), 0);
    // 4. A little less colour, the curve for each channel, less colour again, and back to the screen's primaries (all in `back`).
    c = lerp(dot(c, brightness).xxx, c, 0.96) * 2.9;
    const float a = 4.7112, b = 0.0619, d = 4.6229, e = 2.0537;
    const float3x3 back = float3x3(1.665365, -0.596422, -0.068942, -0.106713, 1.228016, -0.121303, -0.004120, -0.086308, 1.090429);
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
