// The clouds behind the scene. Of each 4 x 4 pixels one ray is traced per picture; four pictures fill half the resolution, and
// each is laid onto those before, moved to where the same clouds are now. What passes is in alpha.
import common;
import atmosphere;
import sky;
import cloud_layer;

struct Params
{
    Frame frame;
    CloudLayer layer;
    float2 moved;   // the eye among the clouds since the picture before, in km
    float rescale;  // factor on that picture
    uint turn;      // number of this one
    uint flags;
    uint pad;
    Texture2D<float> depth;
    Texture2D<float4> traced;   // w negative: nobody sees the sky there
    Texture2D<float4> history;
    Texture2D<uint> ages;       // how many pictures are in it
    SamplerState clamped;
    WTexture2D<float4> target;
    WTexture2D<uint> ages_target;
}
ParameterBlock<Params> params;
static const uint kHasHistory = 1, kStill = 2, kOtherLight = 4;
static const uint kSteps = 24;
static const uint kOldest = 24, kOldestCalm = 56, kOldestStill = 255;  // a new ray counts 1/8 at least in a view that moves, 1/16 if hardly
static const uint kOldestLit = 8;    // while the light changes fast, or the old one would stay
static const float kHardly = 0.25;  // of a texel per picture: clouds that drift, or an eye that walks

uint2 quarter_pattern(uint picture)
{
    const uint2 order[4] = { uint2(0, 0), uint2(1, 1), uint2(1, 0), uint2(0, 1) };
    return order[picture % 4];
}

[shader("compute")][numthreads(8, 8, 1)]
void trace(uint3 id : SV_DispatchThreadID)
{
    Frame frame = params.frame;
    if (any(id.xy * 4 >= frame.size)) return;
    // Two pixels around the block count too, because pixels there read what it gives. A row that the gaps between these
    // reads miss is found by the block beside.
    bool seen = false;
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 3; ++x)
            seen = seen || any(params.depth.Gather(params.clamped, (float2(id.xy * 4) + float2(x, y) * 3 - 1) / frame.size) <= 0);
    float4 cloud = float4(0, 0, 0, -1);
    if (seen)
    {
        uint round = params.turn / 4;
        float2 point = float2(id.xy * 4 + quarter_pattern(params.turn) * 2) + sample_2d(id.xy, 63, round) * 2;
        cloud = params.layer.seen(normalize(frame.view_direction(point)), sample_2d(id.xy, 62, round).x, kSteps);
        cloud.rgb = min(cloud.rgb * frame.exposure, 65000);
    }
    params.target.Store(id.xy, cloud);
}

float4 history_at(float2 uv, float2 size)  // Catmull-Rom in five reads (Jimenez 2016), as in temporal.slang
{
    float2 p = uv * size, middle = floor(p - 0.5) + 0.5, f = p - middle;
    float2 w0 = f * (-0.5 + f * (1 - 0.5 * f)), w1 = 1 + f * f * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2, a = (middle - 1) / size, b = (middle + w2 / w12) / size, c = (middle + 2) / size;
    float4 sum = params.history.SampleLevel(params.clamped, float2(b.x, a.y), 0) * (w12.x * w0.y)
        + params.history.SampleLevel(params.clamped, float2(a.x, b.y), 0) * (w0.x * w12.y)
        + params.history.SampleLevel(params.clamped, b, 0) * (w12.x * w12.y)
        + params.history.SampleLevel(params.clamped, float2(c.x, b.y), 0) * (w3.x * w12.y)
        + params.history.SampleLevel(params.clamped, float2(b.x, c.y), 0) * (w12.x * w3.y);
    float weight = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return max(sum / weight, 0);
}

[shader("compute")][numthreads(8, 8, 1)]
void rebuild(uint3 id : SV_DispatchThreadID)
{
    Frame frame = params.frame;
    uint2 size = (frame.size + 1) / 2, quarter = (frame.size + 3) / 4;
    if (any(id.xy >= size)) return;
    int2 own = int2(id.xy / 2);

    // Around the pixel: every ray stands for its whole block here.
    float4 mean = 0, square = 0, smooth = 0;
    float count = 0, weights = 0;
    float2 place = (float2(id.xy) + 0.5) / 2 - (float2(quarter_pattern(params.turn)) + 0.5) / 2;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            float4 c = params.traced.Load(int3(clamp(own + int2(x, y), 0, int2(quarter) - 1), 0));
            if (c.a < 0) continue;
            mean += c;
            square += c * c;
            count += 1;
            float2 off = place - float2(own + int2(x, y));
            float w = exp(-1.5 * dot(off, off));
            smooth += c * w;
            weights += w;
        }
    if (count == 0)
    {
        params.target.Store(id.xy, float4(0, 0, 0, 1));
        params.ages_target.Store(id.xy, 0);
        return;
    }
    smooth /= weights;
    float4 traced = params.traced.Load(int3(own, 0));
    bool still = (params.flags & kStill) != 0;

    // Where the same cloud was. It is far away, so any distance in the layer will do.
    float2 uv = (float2(id.xy) + 0.5) / float2(size);
    bool known = (params.flags & kHasHistory) != 0;
    if (known && !still)
    {
        float3 d = normalize(frame.view_direction(float2(id.xy) * 2 + 1));
        float3 v = d * way_to_clouds(d.y) + float3(params.moved.x, 0, params.moved.y);
        float4 before = mul(float4(v, 0), frame.previous_clip_from_world);
        uv = before.xy / max(before.w, 1e-6) * float2(0.5, -0.5) + 0.5;
        known = before.w > 1e-6 && all(uv >= 0) && all(uv <= 1);
    }
    // Then what is known is right: nothing hid it, it is in the same light and almost at the same place.
    bool calm = count == 9 && (params.flags & kOtherLight) == 0 && length(uv * float2(size) - float2(id.xy) - 0.5) < kHardly;
    uint oldest = (params.flags & kOtherLight) != 0 ? kOldestLit : still ? kOldestStill : calm ? kOldestCalm : kOldest;
    uint age = known ? min(params.ages.Load(int3(min(uint2(uv * float2(size)), size - 1), 0)), oldest) : 0;
    float4 color = smooth;  // a guess, which counts as one ray
    if (age > 0)
    {
        if (still) color = params.history.Load(int3(id.xy, 0)) * float4(params.rescale.xxx, 1);
        else
        {
            color = history_at(uv, float2(size)) * float4(params.rescale.xxx, 1);
            color.a = min(color.a, 1);
            if (count >= 4 && !calm)
            {
                // Else not: the rays of one picture may all miss a wisp, which would go out at once and come back slowly.
                mean /= count;
                float4 spread = 1.5 * sqrt(max(square / count - mean * mean, 0)) + float4(mean.rgb * 0.02, 0.01);
                color = clamp(color, mean - spread, mean + spread);
            }
            color = lerp(color, smooth, 0.25 * saturate(1 - age / 12.0));  // else a view that turns begins with dots
        }
        if (all(id.xy % 2 == quarter_pattern(params.turn)) && traced.a >= 0) color = lerp(color, traced, 1 / (2 + float(age / 4)));
    }
    params.target.Store(id.xy, color);
    params.ages_target.Store(id.xy, min(age + 1, oldest));
}
