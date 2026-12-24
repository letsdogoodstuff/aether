// What temporal.slang does, for pictures drawn with fewer pixels than are shown: each drawn pixel is one sample, somewhere
// between the pixels shown, and lands in those around it. Over some frames every pixel gets samples of its own.
// The idea is that of B. Karis, "High Quality Temporal Supersampling" (SIGGRAPH 2014) and of AMD's FSR 2 (GDC 2022). For pack, sharp and
// the bounds of the history see temporal.slang, which names their sources.
import common;

struct Params
{
    uint2 drawn;
    uint2 shown;
    float2 jitter;   // of the samples from their pixel centres, in drawn pixels
    uint has_history;
    uint still;      // nothing moved: a pixel is the plain mean of the samples in it, as when drawn at full size
    float rescale;   // of the history, whose exposure may differ
    float least;     // weight of a new sample while still, as in temporal.slang
    float counts;    // how many samples a history without a count stands for, or 0
    float toward;    // the share of `other` in the result
    Texture2D<float4> current;
    Texture2D<float> depth;
    Texture2D<float2> motion;   // in drawn pixels
    Texture2D<float2> surface;  // roughness, metallic
    Texture2D<float4> history;  // alpha: how many samples are in it
    Texture2D<float4> other;    // made by another upscaler
    SamplerState clamped;
    WTexture2D<float4> target;
    Texture2D<float> reactive;  // 1: earlier pictures do not count here
    uint has_reactive;
}
ParameterBlock<Params> params;

// How fast a sample's weight falls with the square of its distance in pixels: the Gaussian closest to a Blackman-Harris window 3.3 pixels wide,
// the filter that Karis (2014) names, over the plane. Our own fit, tests/render/window_fit.py; along a line it would be 2.22.
static const float kNarrow = 2.24;
static const float kBounds = 1.25;                      // standard deviations that the history may be off, as in temporal.slang
static const float kLongest = 8, kLongestMirror = 4;    // samples that count while something moves, as in temporal.slang
static const float kGuess = 0.05;                       // what a picture's neighbours count for in a still view, until a sample of its own arrives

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

float3 sharp(float2 p)
{
    float2 size = float2(params.shown), middle = floor(p - 0.5) + 0.5, f = p - middle;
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

float4 gathered(uint2 id)
{
    int2 last = int2(params.drawn) - 1;
    float2 ratio = float2(params.drawn) / float2(params.shown);
    float2 centre = (float2(id) + 0.5) * ratio - params.jitter;  // on the grid of samples, which lie at 0.5, 1.5, ...
    int2 pixel = clamp(int2(floor(centre)), 0, last);  // the nearest
    if (params.still != 0 && params.has_history != 0)
    {
        float4 before = params.history.Load(int3(id, 0));
        before.rgb *= params.rescale;
        if (params.counts > 0) before.a = params.counts;
        // A sample counts for the one pixel that it lies in.
        float2 lies = (float2(pixel) + 0.5 + params.jitter) / ratio;
        if (all(uint2(lies) == id))
        {
            float share = max(1 / (before.a + 1), params.least);
            before = float4(lerp(before.rgb, params.current.Load(int3(pixel, 0)).rgb, share), min(1 / share, 4096));
        }
        return before;
    }
    float3 mean = 0, square = 0, sum = 0;
    float weight = 0, nearest = -1;
    int2 found = pixel;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            int2 at = clamp(pixel + int2(x, y), 0, last);
            float3 c = pack(params.current.Load(int3(at, 0)).rgb);
            mean += c / 9;
            square += c * c / 9;
            float2 away = (float2(pixel + int2(x, y)) + 0.5 - centre) / ratio;  // in pixels shown
            float w = exp(-kNarrow * dot(away, away));
            sum += c * w;
            weight += w;
            float depth = params.depth.Load(int3(at, 0));
            if (depth > nearest) { nearest = depth; found = at; }
        }
    float3 color = sum / max(weight, 1e-6);
    weight = clamp(weight, 0.02, 1);
    float2 from = float2(id) + 0.5 + params.motion.Load(int3(found, 0)) / ratio;
    if (params.has_history == 0 || any(from < 0) || any(from > float2(params.shown)))
        return float4(unpack(color), params.still != 0 ? kGuess : weight);
    float3 history = pack(sharp(from) * params.rescale);
    float3 extent = sqrt(max(square - mean * mean, 0)) * kBounds + 1e-5;
    float3 off = abs(history - mean) / extent;
    float outside = max(off.x, max(off.y, off.z));
    if (outside > 1) history = mean + (history - mean) / outside;
    float2 surface = params.surface.Load(int3(pixel, 0));
    float mirror = nearest > 0 ? surface.y * (1 - smoothstep(0.1, 0.5, surface.x)) : 0;
    float longest = lerp(kLongest, kLongestMirror, mirror);
    float count = min(params.history.Load(int3(clamp(int2(from), 0, int2(params.shown) - 1), 0)).a, longest);
    if (outside > 1) count = min(count, max(longest / outside, 4));
    if (params.has_reactive != 0) count *= 1 - params.reactive.Load(int3(pixel, 0));
    return float4(unpack(lerp(history, color, weight / (count + weight))), count + weight);
}

[shader("compute")][numthreads(8, 8, 1)]
void upscale(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.shown)) return;
    float4 color = gathered(id.xy);
    if (params.toward > 0) color.rgb = lerp(color.rgb, params.other.Load(int3(id.xy, 0)).rgb, params.toward);
    params.target.Store(id.xy, color);
}
