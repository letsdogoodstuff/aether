// Anti-aliasing and noise removal over time, for moving pictures: each frame adds one sample per pixel to what earlier
// frames gathered, found again by the motion of the surface. Alpha counts the frames in it.
// Its parts are known ones: samples weighed by their brightness from B. Karis, "High Quality Temporal Supersampling" (SIGGRAPH 2014), bounds
// by the mean and the deviations of the neighbours from M. Salvi, "An Excursion in Temporal Supersampling" (GDC 2016), and a history read
// by Catmull-Rom in five bilinear reads from J. Jimenez, "Filmic SMAA" (SIGGRAPH 2016). upscale.slang and clouds.slang share them.
import common;

struct Params
{
    Frame frame;
    uint has_history;
    uint still;      // nothing moved, so the picture converges: every frame counts the same, but the newest at least `least`
    float rescale;   // of the history, whose exposure may differ
    float least;
    Texture2D<float4> current;
    Texture2D<float> depth;
    Texture2D<float2> motion;
    Texture2D<float2> surface;  // roughness, metallic
    Texture2D<float4> history;
    SamplerState clamped;
    WTexture2D<float4> target;
    Texture2D<float> reactive;  // 1: earlier frames do not count here, see specks_draw.slang
    uint has_reactive;
}
ParameterBlock<Params> params;

#ifndef ONLY_NEWEST
#define ONLY_NEWEST 0  // 1: the picture as it was drawn, for lamp_memory_test.cpp
#endif
static const float kLongest = 8, kLongestMirror = 4;  // frames that count while something moves; measured in live_test.cpp
// Standard deviations that the history may be off. Salvi uses 1, and says that more is calmer and leaves more behind. So it is here: with 1, 1.25,
// 1.5 and 2 a still view that starts to move changes by 2.2, 1.9, 1.8 and 1.7 of 255 (upscale_test.cpp), and in a fast turn the picture is off
// by 2.90, 2.95, 2.99 and 3.04 (live_test.cpp). In between, 1.25 is a choice; 2 fails the first of the two.
static const float kBounds = 1.25;

// Compresses highlights, so that single bright samples do not flicker (Karis), and turns the colour to brightness and two differences (YCoCg).
float3 pack(float3 c)
{
    c /= 1 + luminance(c);
    return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25)));
}
float3 unpack(float3 c)
{
    float t = c.x - c.z;
    float3 rgb = max(float3(t + c.y, c.x + c.z, t - c.y), 0);
    return rgb / max(1 - luminance(rgb), 1e-3);
}

// Catmull-Rom with five bilinear reads (Jimenez): the two middle ones of four share a read, and the corners, whose weights are small, are left
// out. It stays sharp when read again and again, unlike a bilinear one.
float3 sharp(float2 p)
{
    float2 size = float2(params.frame.size), middle = floor(p - 0.5) + 0.5, f = p - middle;
    float2 w0 = f * (-0.5 + f * (1 - 0.5 * f)), w1 = 1 + f * f * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2, a = (middle - 1) / size, b = (middle + w2 / w12) / size, c = (middle + 2) / size;
    float4 sum = 0;
    sum += float4(params.history.SampleLevel(params.clamped, float2(b.x, a.y), 0).rgb, 1) * (w12.x * w0.y);
    sum += float4(params.history.SampleLevel(params.clamped, float2(a.x, b.y), 0).rgb, 1) * (w0.x * w12.y);
    sum += float4(params.history.SampleLevel(params.clamped, b, 0).rgb, 1) * (w12.x * w12.y);
    sum += float4(params.history.SampleLevel(params.clamped, float2(c.x, b.y), 0).rgb, 1) * (w3.x * w12.y);
    sum += float4(params.history.SampleLevel(params.clamped, float2(b.x, c.y), 0).rgb, 1) * (w12.x * w3.y);
    return max(sum.rgb / sum.a, 0);
}

[shader("compute")][numthreads(8, 8, 1)]
void temporal(uint3 id : SV_DispatchThreadID)
{
    int2 pixel = int2(id.xy), last = int2(params.frame.size) - 1;
    if (any(pixel > last)) return;
    float3 color = params.current.Load(int3(pixel, 0)).rgb;
    if (params.has_history == 0 || ONLY_NEWEST != 0)
    {
        params.target.Store(pixel, float4(color, 1));
        return;
    }
    if (params.still != 0)
    {
        float4 before = params.history.Load(int3(pixel, 0));
        float weight = max(1 / (before.a + 1), params.least);
        params.target.Store(pixel, float4(lerp(before.rgb * params.rescale, color, weight), min(1 / weight, 4096)));
        return;
    }
    // Colours around the pixel bound what the history may be. An edge moves with whatever is nearest.
    float3 mean = 0, square = 0;
    float nearest = -1;
    int2 found = pixel;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            int2 at = clamp(pixel + int2(x, y), 0, last);
            float3 c = pack(params.current.Load(int3(at, 0)).rgb);
            mean += c / 9;
            square += c * c / 9;
            float depth = params.depth.Load(int3(at, 0));
            if (depth > nearest) { nearest = depth; found = at; }
        }
    float2 from = float2(pixel) + 0.5 + params.motion.Load(int3(found, 0));
    if (any(from < 0) || any(from > float2(params.frame.size)))
    {
        params.target.Store(pixel, float4(color, 1));
        return;
    }
    float3 history = pack(sharp(from) * params.rescale);
    float3 extent = sqrt(max(square - mean * mean, 0)) * kBounds + 1e-5;
    float3 off = abs(history - mean) / extent;
    float outside = max(off.x, max(off.y, off.z));
    if (outside > 1) history = mean + (history - mean) / outside;
    // What smooth metal shows is a reflection, which does not move with the surface.
    float2 surface = params.surface.Load(int3(pixel, 0));
    float mirror = nearest > 0 ? surface.y * (1 - smoothstep(0.1, 0.5, surface.x)) : 0;
    float longest = lerp(kLongest, kLongestMirror, mirror);
    float count = min(params.history.Load(int3(clamp(int2(from), 0, last), 0)).a, longest - 1);
    if (outside > 1) count = min(count, max(longest / outside, 4));  // it shows something else now
    if (params.has_reactive != 0) count *= 1 - params.reactive.Load(int3(pixel, 0));
    params.target.Store(pixel, float4(unpack(lerp(history, pack(color), 1 / (count + 1))), count + 1));
}
