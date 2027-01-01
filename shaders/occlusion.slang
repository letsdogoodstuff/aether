// How much of the hemisphere above a surface nearby geometry leaves open, weighted by the cosine, from the depth buffer
// (ground-truth ambient occlusion, Jimenez et al. 2016). Too few steps miss the highest occluder, an error that no average
// repairs, while noise averages out. So few places are searched per frame, but those well.
//   pick:   the distance of one pixel of every 3 by 3, another one every frame. Below 0: it hides nothing
//   search: one direction from each of those. 4 by 4 of them have 16 different ones, which turn every frame
//   smooth: the mean of 16, as far as they lie in the same plane
//   gather: for every pixel, the nearest of those means, averaged with what earlier frames gathered
import common;
import occlusion_view;

struct Params
{
    Frame frame;
    float radius;      // metres
    uint turn;         // of the pattern
    uint has_history;
    uint still;        // each pixel shows what it showed in the history
    Texture2D<float> depth;
    Texture2D<uint2> normal;
    Texture2D<float2> motion;
    Texture2D<float> distances;
    Texture2D<uint> found;
    Texture2D<uint> history;
    SamplerState corners;      // for the 4 texels around a point
    WTexture2D<uint> target;   // found, or the new history
    WTexture2D<float> picked;
    Texture2D<float4> albedo;  // w: 0 for what only the camera sees: it hides nothing
}
ParameterBlock<Params> params;

static const int kBlock = 3;          // renderer.cpp has it too
static const uint kSteps = 16;        // to each side, at most
static const float kBridge = 0.6;     // of the radius
static const float kThickness = 0.005;  // of the distance: how far from a plane something still counts as in it
static const float kLongest = 24;     // frames that count while something moves
// What a mean of few directions may be off by, for each part that is hidden: where several lie in the plane, and where one does.
static const float kUnsure = 0.15, kUnsureAlone = 0.5;
static const uint kGathered[4] = { 3, 2, 0, 1 };  // where Gather puts the texels (0, 0), (1, 0), (0, 1), (1, 1)

// A texel stands for one pixel of its block, so its distance is always that of a place where a surface really is.
int2 texels() { return (int2(params.frame.size) + kBlock - 1) / kBlock; }
int2 place()
{
    int i = int(params.turn % (kBlock * kBlock)) * 4 % (kBlock * kBlock);
    return int2(i % kBlock, i / kBlock);
}
int2 pixel_of(int2 texel) { return min(texel * kBlock + place(), int2(params.frame.size) - 1); }
float3 position_of(int2 pixel, float along) { return params.frame.position(params.frame.sample_point(uint2(pixel)), along); }

// `marked`: for a scene with something that only the camera sees. Its distances are negative.
void picked(uint3 id, constexpr bool marked)
{
    int2 texel = int2(id.xy);
    if (any(texel >= texels())) return;
    int3 at = int3(pixel_of(texel), 0);
    float along = params.frame.distance(params.depth.Load(at));
    if (marked && params.albedo.Load(at).a < 0.5) along = -along;
    params.picked.Store(texel, along);
}
[shader("compute")][numthreads(8, 8, 1)] void pick(uint3 id : SV_DispatchThreadID) { picked(id, false); }
[shader("compute")][numthreads(8, 8, 1)] void pick_marked(uint3 id : SV_DispatchThreadID) { picked(id, true); }

// The plane through the line of sight and a direction on the screen, in which occluders are looked for.
struct Slice
{
    float gamma;   // of the projected normal, from the line of sight
    float share;   // what this direction counts, 1 on average
    float2 low;    // cosine of the lowest horizon to each side
    float2 horizon;

    __init(float3 n, float3 v, float2 direction)
    {
        float3 across = normalize(params.frame.right.xyz) * direction.x - normalize(params.frame.up.xyz) * direction.y;
        float3 t = normalize(across - v * dot(across, v));
        float2 flat = float2(dot(n, v), dot(n, t));  // the normal within the plane
        gamma = atan2(flat.y, flat.x);
        share = max(flat.x + gamma * flat.y, 0);
        low = float2(sin(gamma), -sin(gamma));  // cos(gamma -+ pi / 2)
        horizon = low;
    }
    [mutating] void add(uint side, float3 d, float3 n, float3 v)
    {
        float l = length(d);
        // Pixels do not lie exactly in the plane, so a grazing flat surface would hide itself.
        if (dot(d, n) < 0.03 * l) return;
        // Occluders lose weight towards the radius.
        horizon[side] = max(horizon[side], lerp(dot(d, v) / max(l, 1e-6), low[side], saturate(l / params.radius * 2 - 1)));
    }
    // Exactly 1 if nothing was found; the mean over all directions is the open part of the hemisphere. Can be negative.
    float open()
    {
        float h0 = max(-acos(clamp(horizon.x, -1, 1)), gamma - kPi / 2), h1 = min(acos(clamp(horizon.y, -1, 1)), gamma + kPi / 2);
        float cg = cos(gamma), sg = sin(gamma), all = cg + gamma * sg;
        float area = 0.25 * (2 * cg - cos(2 * h0 - gamma) - cos(2 * h1 - gamma) + 2 * (h0 + h1) * sg);
        return 1 - share * (1 - saturate(area / max(all, 1e-3)));
    }
}

float3 to_eye(float3 p) { return normalize(params.frame.orthographic() ? -params.frame.forward.xyz : params.frame.eye.xyz - p); }
float pixels_per_metre(float along) { return params.frame.size.y * 0.5 / (length(params.frame.up.xyz) * (params.frame.orthographic() ? 1 : along)); }

void searched(uint3 id, constexpr bool marked)
{
    int2 texel = int2(id.xy);
    if (any(texel >= texels())) return;
    int2 pixel = pixel_of(texel);
    if (params.depth.Load(int3(pixel, 0)) <= 0)
    {
        params.target.Store(texel, pack_found(1, float3(0, 0, 1)));
        return;
    }
    float along = params.distances.Load(int3(texel, 0));
    if (marked) along = abs(along);
    float3 p = position_of(pixel, along), n = unpack_normal(params.normal.Load(int3(pixel, 0)).x), v = to_eye(p);
    p += n * (along * 1e-3);
    float reach = params.radius * pixels_per_metre(along);
    if (reach < kBlock + 1)
    {
        params.target.Store(texel, pack_found(1, n));
        return;
    }
    // Every pixel takes all 16 directions in 16 frames, so that no pattern stays.
    uint cell = (id.x & 3) + (id.y & 3) * 4, order = ((reversebits(cell * 5 & 15) >> 28) + params.turn * 5) & 15;
    float phi = (order + frac((params.turn >> 4) * 0.6180339887 + 0.5)) / 16 * kPi, start = frac((cell * 7 & 15) / 16.0 + params.turn * 0.6180339887);
    float2 step = float2(cos(phi), sin(phi));
    Slice slice = Slice(n, v, step);
    uint steps = clamp(uint(reach) / kBlock, 3, kSteps);
    float3 last[2] = { float3(0), float3(0) };
    for (uint i = 0; i < steps; ++i)
    {
        float s = (i + start) / steps, r = max(s * sqrt(s) * reach, float(kBlock * (i + 1)));
        for (uint side = 0; side < 2; ++side)
        {
            int2 at = int2(floor(float2(pixel) + 0.5 + step * (side == 0 ? -r : r)));
            if (any(at < 0) || any(at >= int2(params.frame.size))) continue;
            at /= kBlock;
            float there = params.distances.Load(int3(at, 0));
            if (marked && there < 0) continue;
            float3 d = position_of(pixel_of(at), there) - p;
            slice.add(side, d, n, v);
            // The highest point is mostly between two samples, if those are on the same thing.
            if (length(d - last[side]) < kBridge * params.radius) slice.add(side, (d + last[side]) / 2, n, v);
            last[side] = d;
        }
    }
    params.target.Store(texel, pack_found(slice.open(), n));
}
[shader("compute")][numthreads(8, 8, 1)] void search(uint3 id : SV_DispatchThreadID) { searched(id, false); }
[shader("compute")][numthreads(8, 8, 1)] void search_marked(uint3 id : SV_DispatchThreadID) { searched(id, true); }

void smoothed(uint3 id, constexpr bool marked)
{
    int2 texel = int2(id.xy), last = texels() - 1;
    if (any(texel > last)) return;
    Found own = unpack_found(params.found.Load(int3(texel, 0)));
    float signed_along = params.distances.Load(int3(texel, 0)), along = marked ? abs(signed_along) : signed_along;
    float3 p = position_of(pixel_of(texel), along);
    float sum = 0, weight = 0;
    // The square lies to each of the four sides in turn, so that over time it is centred. Where little of it lies in the
    // plane, as beside an edge, a larger one makes up for that.
    int2 first = texel - 2 + int2(params.turn & 1, params.turn >> 1 & 1);
    for (int ring = 0; ring < 2 && weight < 4; ++ring)
        for (int y = -2 * ring; y < 4 + 2 * ring; ++y)
            for (int x = -2 * ring; x < 4 + 2 * ring; ++x)
            {
                if (ring > 0 && x >= 0 && x < 4 && y >= 0 && y < 4) continue;
                int2 q = first + int2(x, y);
                if (any(q < 0) || any(q > last)) continue;
                float there = params.distances.Load(int3(q, 0));
                if (marked && (there < 0) != (signed_along < 0)) continue;
                Found one = unpack_found(params.found.Load(int3(q, 0)));
                float3 d = position_of(pixel_of(q), marked ? abs(there) : there) - p;
                float w = saturate(2 - abs(dot(d, own.normal)) / (along * kThickness)) * saturate(dot(own.normal, one.normal) * 4 - 3);
                sum += one.open * w;
                weight += w;
            }
    params.target.Store(texel, pack_found(weight > 0 ? sum / weight : own.open, own.normal));
}
[shader("compute")][numthreads(8, 8, 1)] void smooth(uint3 id : SV_DispatchThreadID) { smoothed(id, false); }
[shader("compute")][numthreads(8, 8, 1)] void smooth_marked(uint3 id : SV_DispatchThreadID) { smoothed(id, true); }

void gathered(uint3 id, constexpr bool marked)
{
    int2 pixel = int2(id.xy), last = int2(params.frame.size) - 1;
    if (any(pixel > last)) return;
    float depth = params.depth.Load(int3(pixel, 0));
    if (depth <= 0)
    {
        params.target.Store(pixel, pack_open(1, 0, 0));
        return;
    }
    float along = params.frame.distance(depth);
    float3 p = position_of(pixel, along), n = unpack_normal(params.normal.Load(int3(pixel, 0)).x);

    int2 corner = int2(floor(float2(pixel - place()) / kBlock));
    float sum = 0, weight = 0, least = 2, most = -2, fits = 0;
    float2 middle = float2(corner + 1) / float2(texels());
    uint4 founds = params.found.Gather(params.corners, middle);
    float4 distances = params.distances.Gather(params.corners, middle);
    if (marked) distances = abs(distances);
    for (int i = 0; i < 4; ++i)
    {
        int2 texel = clamp(corner + int2(i & 1, i >> 1), 0, texels() - 1), at = pixel_of(texel);
        Found one = unpack_found(founds[kGathered[i]]);
        float3 d = position_of(at, distances[kGathered[i]]) - p;
        float2 off = saturate(1 - abs(float2(at - pixel)) / kBlock);
        float same = saturate(2 - abs(dot(d, n)) / (along * kThickness)) * saturate(dot(n, one.normal) * 4 - 3), w = (off.x * off.y + 0.02) * same + 1e-5;
        sum += one.open * w;
        weight += w;
        if (same <= 0) continue;
        fits += same;
        least = min(least, one.open);
        most = max(most, one.open);
    }
    // This frame may have nothing on a thin surface; another one will.
    float now = sum / weight, add = saturate(weight * 8), count = (1 + add) / 2;
    bool moved = false;
    if (params.has_history != 0)
    {
        float2 from = float2(pixel);
        float expected = min(along, 4000);
        if (params.still == 0)
        {
            float4 clip = mul(float4(p, 1), params.frame.previous_clip_from_world);
            expected = min(params.frame.distance(clip.z / clip.w), 4000);
            float2 motion = params.motion.Load(int3(pixel, 0)), stands = (clip.xy / clip.w * float2(0.5, -0.5) + 0.5) * float2(params.frame.size) - params.frame.sample_point(uint2(pixel));
            // Where two things touch, the distance does not tell them apart.
            moved = any(abs(motion - stands) > 0.3);
            from += motion;
        }
        float facing = max(dot(n, to_eye(p)), 0.05), slope = sqrt(1 - facing * facing) / facing;
        float close = expected * 0.01 + 2 * slope / pixels_per_metre(expected);
        int2 low = int2(floor(from));
        float2 f = from - floor(from);
        float before = 0, frames = 0, found = 0;
        uint4 histories = params.history.Gather(params.corners, float2(low + 1) / float2(params.frame.size));
        for (int i = 0; i < 4; ++i)
        {
            int2 q = low + int2(i & 1, i >> 1);
            float w = ((i & 1) != 0 ? f.x : 1 - f.x) * ((i >> 1) != 0 ? f.y : 1 - f.y);
            if (w <= 0.001 || any(q < 0) || any(q > last)) continue;
            Open h = unpack_open(histories[kGathered[i]]);
            if (h.count == 0 || abs(h.along - expected) > close || (params.still == 0 && h.moved != moved)) continue;
            before += h.open * w;
            frames += h.count * w;
            found += w;
        }
        if (found > 0.05)
        {
            before /= found;
            frames /= found;
            if (params.still == 0 && most >= least)
            {
                // Something may have come near or gone away. But each mean is of few directions, which differ the more the less is
                // open, and a leaf often has a single one: how far apart these are then does not tell how far off they are.
                float noise = (1 - clamp((least + most) / 2, 0, 1)) * lerp(kUnsureAlone, kUnsure, saturate((fits - 1) / 2));
                float spread = (most - least) * 0.25 + 0.02 + noise, inside = clamp(before, least - spread, most + spread);
                if (abs(inside - before) > 0) frames = min(frames, 3);
                before = inside;
                frames = min(frames, kLongest - 1);
            }
            now = lerp(before, now, add / (frames + 1));
            count = frames + add;
        }
    }
    params.target.Store(pixel, pack_open(now, count, along, moved));
}
[shader("compute")][numthreads(8, 8, 1)] void gather(uint3 id : SV_DispatchThreadID) { gathered(id, false); }
[shader("compute")][numthreads(8, 8, 1)] void gather_marked(uint3 id : SV_DispatchThreadID) { gathered(id, true); }

// For measurements: 2 directions with 96 steps each way through every pixel's depth, not filtered. Averaged over the
// frames of a capture it converges.
[shader("compute")][numthreads(8, 8, 1)]
void exact(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.frame.size)) return;
    int2 pixel = int2(id.xy);
    float depth = params.depth.Load(int3(pixel, 0));
    if (depth <= 0)
    {
        params.target.Store(pixel, pack_open(1, 0, 0));
        return;
    }
    float along = params.frame.distance(depth);
    float3 p = position_of(pixel, along), n = unpack_normal(params.normal.Load(int3(pixel, 0)).x), v = to_eye(p);
    p += n * (along * 1e-3);
    float reach = params.radius * pixels_per_metre(along), sum = 0;
    const uint directions = 2, steps = 96;
    for (uint k = 0; k < directions; ++k)
    {
        float2 r = sample_2d(id.xy, 40, params.frame.index * directions + k);
        float2 step = float2(cos(r.x * kPi), sin(r.x * kPi));
        Slice slice = Slice(n, v, step);
        for (uint i = 0; i < steps; ++i)
        {
            float s = (i + r.y) / steps, far = max(s * s * reach, 1.0 + i);
            if (far > max(reach, 1)) break;
            for (uint side = 0; side < 2; ++side)
            {
                int2 at = pixel + int2(round(step * (side == 0 ? -far : far)));
                if (any(at < 0) || any(at >= int2(params.frame.size)) || params.albedo.Load(int3(at, 0)).a < 0.5) continue;
                slice.add(side, position_of(at, params.frame.distance(params.depth.Load(int3(at, 0)))) - p, n, v);
            }
        }
        sum += slice.open();
    }
    params.target.Store(pixel, pack_open(sum / directions, 1, along));
}
