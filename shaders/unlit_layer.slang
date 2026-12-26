// What becomes of the layer of unlit.slang once it is drawn.
//   in_front: takes away what glass and specks before the opaque surfaces hide, and fills the holes that those leave in the light
//   settle:   gathers earlier pictures, at the size shown, as temporal.slang and upscale.slang do with the light
import common;

struct Params
{
    uint2 drawn, shown;  // `settle` alone reads `shown` and what follows, up to has_layer
    float2 jitter;       // as in upscale.slang
    uint has_history;
    uint still;
    float least;
    uint has_layer;      // `layer` holds glass, or specks, or both
    uint fills;          // `picture` is of this frame alone, with its glass and specks: there is nothing else in the holes
    uint pad;
    Texture2D<float4> current;
    Texture2D<float> depth;
    Texture2D<float2> motion;
    Texture2D<float4> history;
    Texture2D<float> counts;     // the samples that are in it
    SamplerState clamped;
    Texture2D<float4> emissive;  // w: see `near` in unlit.slang
    Texture2D<float4> layer;
    RWTexture2D<float4> picture;
    RWTexture2D<float4> target;
    WTexture2D<float> new_counts;
    uint2 end;
}
ParameterBlock<Params> params;

[shader("compute")][numthreads(8, 8, 1)]
void in_front(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.drawn)) return;
    int3 at = int3(id.xy, 0);
    float hole = params.emissive.Load(at).a;
    if (hole <= 0) return;
    float4 layer = params.has_layer != 0 ? params.layer.Load(at) : 0;
    bool fills = params.fills != 0 && hole >= 1;
    float3 light = fills ? params.picture[id.xy].rgb : layer.rgb;
    // A spark covers nothing, but one sees it before a dark colour and before a light one: it takes the place of as much as it is bright.
    float hides = saturate(max(layer.a, max(light.r, max(light.g, light.b)))) * hole;
    if (hides > 0) params.target[id.xy] = params.target[id.xy] * (1 - hides);
    if (!fills) return;
    if (hides > 1.0 / 256)
    {
        params.picture[id.xy] = float4(light / hides, 1);
        return;
    }
    // The light beside it goes on for two pixels, as far as what makes the picture larger looks around. Farther in nobody reads any.
    bool deep = true;
    for (uint i = 0; i < 9; ++i) deep = deep && all(params.emissive.GatherAlpha(params.clamped, (float2(id.xy) + float2(i % 3, i / 3) * 2 - 1) / float2(params.drawn)) >= 1);
    if (deep) return;
    float3 sum = 0;
    float weights = 0;
    for (int y = -2; y <= 2; ++y)
        for (int x = -2; x <= 2; ++x)
        {
            int2 from = int2(id.xy) + int2(x, y);
            if (any(from < 0) || any(from >= int2(params.drawn)) || params.emissive.Load(int3(from, 0)).a >= 1) continue;
            float weight = exp2(-2.0 * (x * x + y * y));
            sum += params.picture[from].rgb * weight;
            weights += weight;
        }
    if (weights > 0) params.picture[id.xy] = float4(sum / weights, 1);
}

static const float kNarrow = 2.24, kBounds = 1.25, kLongest = 8, kGuess = 0.05;  // as in upscale.slang

float4 sharp(float2 p)  // as there
{
    Params s = params;
    float2 size = float2(s.shown), middle = floor(p - 0.5) + 0.5, f = p - middle;
    float2 w0 = f * (-0.5 + f * (1 - 0.5 * f)), w1 = 1 + f * f * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2, a = (middle - 1) / size, b = (middle + w2 / w12) / size, c = (middle + 2) / size;
    float4 sum = s.history.SampleLevel(s.clamped, float2(b.x, a.y), 0) * (w12.x * w0.y);
    sum += s.history.SampleLevel(s.clamped, float2(a.x, b.y), 0) * (w0.x * w12.y);
    sum += s.history.SampleLevel(s.clamped, b, 0) * (w12.x * w12.y);
    sum += s.history.SampleLevel(s.clamped, float2(c.x, b.y), 0) * (w3.x * w12.y);
    sum += s.history.SampleLevel(s.clamped, float2(b.x, c.y), 0) * (w12.x * w3.y);
    return saturate(sum / (w12.x * (w0.y + w12.y + w3.y) + (w0.x + w3.x) * w12.y));
}

void keep(uint2 id, float4 color, float count)
{
    params.target[id] = color;
    params.new_counts.Store(id, count);
}

[shader("compute")][numthreads(8, 8, 1)]
void settle(uint3 id : SV_DispatchThreadID)
{
    Params s = params;
    if (any(id.xy >= s.shown)) return;
    bool native = all(s.drawn == s.shown);
    int2 last = int2(s.drawn) - 1;
    float2 ratio = float2(s.drawn) / float2(s.shown);
    float2 centre = (float2(id.xy) + 0.5) * ratio - s.jitter;
    int2 pixel = native ? int2(id.xy) : clamp(int2(floor(centre)), 0, last);
    if (s.still != 0 && s.has_history != 0)
    {
        float4 before = s.history.Load(int3(id.xy, 0));
        float count = s.counts.Load(int3(id.xy, 0));
        float2 lies = (float2(pixel) + 0.5 + s.jitter) / ratio;
        if (native || all(uint2(lies) == id.xy))
        {
            float share = max(1 / (count + 1), s.least);
            before = lerp(before, s.current.Load(int3(pixel, 0)), share);
            count = min(1 / share, 4096);
        }
        keep(id.xy, before, count);
        return;
    }
    float4 mean = 0, square = 0, sum = 0;
    float weight = 0, nearest = -1;
    int2 found = pixel;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            int2 at = clamp(pixel + int2(x, y), 0, last);
            float4 c = s.current.Load(int3(at, 0));
            mean += c / 9;
            square += c * c / 9;
            float2 away = (float2(pixel + int2(x, y)) + 0.5 - centre) / ratio;
            float w = native ? (x == 0 && y == 0 ? 1 : 0) : exp(-kNarrow * dot(away, away));
            sum += c * w;
            weight += w;
            float depth = s.depth.Load(int3(at, 0));
            if (depth > nearest) { nearest = depth; found = at; }
        }
    float4 color = sum / max(weight, 1e-6);
    weight = clamp(weight, 0.02, 1);
    float2 from = float2(id.xy) + 0.5 + s.motion.Load(int3(found, 0)) / ratio;
    if (s.has_history == 0 || any(from < 0) || any(from > float2(s.shown)))
    {
        keep(id.xy, color, s.still != 0 && !native ? kGuess : weight);
        return;
    }
    float4 history = sharp(from);
    float4 off = abs(history - mean) / (sqrt(max(square - mean * mean, 0)) * kBounds + 1e-5);
    float outside = max(max(off.x, off.y), max(off.z, off.w));
    if (outside > 1) history = mean + (history - mean) / outside;
    float count = min(s.counts.Load(int3(clamp(int2(from), 0, int2(s.shown) - 1), 0)), kLongest - (native ? 1 : 0));
    if (outside > 1) count = min(count, max(kLongest / outside, 4));
    keep(id.xy, lerp(history, color, weight / (count + weight)), count + weight);
}
