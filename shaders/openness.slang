// How open to the sky each place is, for the sky ambient of fast mode. Rays wander from surface to surface; the share that
// gets out within a few steps is the openness. In the open it is near 1, in a room about the window's share of the view times
// the number of steps. An approximation: it knows nothing of the color or brightness of what it meets.
//
// Few rays per frame suffice, because results are kept in cells in world space, found by hashing (as Gautron, "Real-time
// ray-traced ambient occlusion of complex scenes using spatial hashing", 2020). A cell belongs to one of the six axis
// directions, so that the two faces of a thin wall do not mix. Its size is a power of two that grows with the distance to the
// eye. Every ray counts for cells of four sizes: indoors, where few rays get out, the small ones need seconds to learn how
// many, and until then the large ones have to do.
import aether.trace;
import atomic;
import rt_scene;
import common;
import openness_view;

struct Params
{
    RtScene scene;
    Frame frame;
    Texture2D<float> depth;
    Texture2D<uint2> normal;
    RWStructuredBuffer<uint> cells;  // kWords per cell: key, new samples, those that got out, share, samples | idle frames << 20
    WTexture2D<float4> target;
    uint2 tiles;
    uint turn;   // counts the calls of `wander`
    uint limit;  // samples a cell remembers
}
ParameterBlock<Params> params;

static const uint kCells = 32768, kWords = 5;  // as in renderer.cpp
static const uint kTries = 8;
static const uint kNone = 0xFFFFFFFF;
static const uint kSteps = 3;
static const int kSizes = 4;
// Rays per tile: many for a cell that has just come into view, and more than one until enough of them got out.
static const uint kNew = 2048, kAtFirst = 12, kFewOut = 100, kFew = 8192, kMore = 4;
// How far a cell trusts the next larger ones: as if so many of their rays had got out. Between these limits their difference
// decides, and larger cells are asked until so many rays got out.
static const float kAlikeAtLeast = 25, kAlikeAtMost = 400, kEnoughOut = 3000;
static const uint kMaxIdle = 1023;

struct Place { float3 position; float3 normal; float along; int level; float next; }  // next: share of level + 1
bool place_at(uint2 tile, out Place p)
{
    p = {};
    uint2 pixel = min(tile * kTile + tile_offset(params.turn), params.frame.size - 1);
    float depth = params.depth.Load(int3(pixel, 0));
    if (depth <= 0) return false;
    p.along = params.frame.distance(depth);
    p.position = params.frame.position(params.frame.sample_point(pixel), p.along);
    p.normal = unpack_normal(params.normal.Load(int3(pixel, 0)).x);
    // About a tenth of the image's height, and more where a surface is seen at a grazing angle, which has fewer pixels.
    float view = 2 * length(params.frame.up.xyz) * (params.frame.orthographic() ? 1 : p.along);
    float3 away = params.frame.orthographic() ? params.frame.forward.xyz : normalize(p.position - params.frame.eye.xyz);
    float level = log2(max(view / 10, 1e-4) / sqrt(max(abs(dot(away, p.normal)), 0.05)));
    p.level = int(floor(level));
    p.next = level - p.level;
    return true;
}
// In cells. Off the surface, so that a floor on the border between two layers is always in the same one.
float3 cell_position(Place p, int level) { return p.position * exp2(-float(level)) + p.normal * 0.25; }

// `make`: adds the cell if it is missing. kNone if there is no room, or none could be had: samples for a cell without a key would
// stay in it until it belongs to another place.
uint find(int3 q, int level, uint side, bool make)
{
    uint tag = uint(level + 64) * 6 + side;
    uint3 u = uint3(q);
    uint start = hash(u.x + hash(u.y + hash(u.z + hash(tag))));
    uint key = hash(u.z + hash(u.x + hash(tag + hash(u.y + 77)))) | 1;
    for (uint i = 0; i < kTries; ++i)
    {
        uint cell = (start + i) % kCells, held = make ? fill_empty(params.cells, cell * kWords, key) : params.cells[cell * kWords];
        if (held == key) return cell;
        if (held == 0) return kNone;
    }
    return kNone;
}

interface ITracer
{
    RtHit closest(Ray ray);
    bool any(Ray ray);
}
struct Solid : ITracer
{
    RtHit closest(Ray ray) { return rt_closest_opaque(params.scene, ray, kRtMaskShadow); }
    bool any(Ray ray) { return rt_any_opaque(params.scene, ray); }
}
struct Alpha : ITracer
{
    RtHit closest(Ray ray) { return rt_closest(params.scene, ray, kRtMaskShadow); }
    bool any(Ray ray) { return rt_any(params.scene, ray); }
}

Ray cosine_ray(float3 position, float3 normal, uint2 tile, uint step, uint path)
{
    float2 u = sample_2d(tile, 40 + step, params.turn + path * 7919);
    float3 t, b;
    basis(normal, t, b);
    float r = sqrt(u.x), phi = 2 * kPi * u.y;
    return { position, 0, t * (r * cos(phi)) + b * (r * sin(phi)) + normal * sqrt(1 - u.x), 1e6 };
}
bool gets_out<T : ITracer>(T tracer, float3 position, float3 normal, uint2 tile, uint path)
{
    for (uint i = 0; i + 1 < kSteps; ++i)
    {
        Ray ray = cosine_ray(position, normal, tile, i, path);
        RtHit hit = tracer.closest(ray);
        if (!hit.valid()) return true;
        RtSurface s = rt_surface(params.scene, hit, ray.direction);
        position = rt_offset(s);
        normal = s.geometric_normal;
    }
    return !tracer.any(cosine_ray(position, normal, tile, kSteps - 1, path));
}

// Stops at the largest number. (Metal warns if the result of an atomic is not used, and a warning fails the build.)
void add(uint at, uint count)
{
    uint before;
    InterlockedAdd(params.cells[at], count, before);
    if (before + count < before) params.cells[at] = 0xFFFFFFFF;
}
void wander<T : ITracer>(T tracer, uint2 tile)
{
    Place p;
    if (any(tile >= params.tiles) || !place_at(tile, p)) return;
    float offset = 1e-3 + 2e-4 * length(p.position - params.frame.eye.xyz);
    // The sides share a slanted surface by its squared normal, which adds up to 1; `spread` weights them alike.
    float3 share = p.normal * p.normal;
    float u = sample_2d(tile, 50, params.turn).x * (share.x + share.y + share.z);
    uint axis = u < share.x ? 0 : u < share.x + share.y ? 1 : 2, side = axis * 2 + (p.normal[axis] < 0 ? 1 : 0);
    uint paths = 1, got_out = 0;
    for (int size = 0; size < kSizes; ++size)
    {
        int level = p.level + size;
        uint cell = find(int3(floor(cell_position(p, level))), level, side, true);
        if (size == 0)
        {
            if (cell != kNone)
            {
                float known = float(params.cells[cell * kWords + 4] & 0xFFFFF);
                if (known < kFew && known * asfloat(params.cells[cell * kWords + 3]) < kFewOut) paths = kMore;
                if (known < min(kNew, params.limit / 2)) paths = kAtFirst;
            }
            for (uint i = 0; i < paths; ++i) got_out += gets_out(tracer, p.position + p.normal * offset, p.normal, tile, i) ? 1 : 0;
        }
        if (cell == kNone) continue;
        add(cell * kWords + 1, paths);
        add(cell * kWords + 2, got_out);
    }
}
[shader("compute")][numthreads(8, 8, 1)]
void wander_solid(uint3 id : SV_DispatchThreadID) { Solid t; wander(t, id.xy); }
// Needs RtScene::intersection().
[shader("compute")][numthreads(8, 8, 1)]
void wander_alpha(uint3 id : SV_DispatchThreadID) { Alpha t; wander(t, id.xy); }

// Adds the new samples to what each cell knows, and frees cells that nobody has looked at for long.
[shader("compute")][numthreads(64, 1, 1)]
void settle(uint3 id : SV_DispatchThreadID)
{
    uint at = id.x * kWords;
    if (params.cells[at] == 0) return;
    uint fresh = params.cells[at + 1], state = params.cells[at + 4];
    uint limit = min(max(params.limit, fresh * 12), 0xFFFFF);  // large cells get many samples in each frame
    uint samples = min(state & 0xFFFFF, limit), idle = state >> 20;
    if (fresh == 0)
    {
        if (++idle > kMaxIdle)
        {
            params.cells[at] = 0;
            params.cells[at + 3] = 0;
            samples = idle = 0;
        }
    }
    else
    {
        params.cells[at + 3] = asuint((asfloat(params.cells[at + 3]) * samples + params.cells[at + 2]) / (samples + fresh));
        params.cells[at + 1] = params.cells[at + 2] = 0;
        samples = min(samples + fresh, limit);
        idle = 0;
    }
    params.cells[at + 4] = samples | idle << 20;
}

// What the 8 cells of one size around a place know: the share that got out, and of how many rays.
float2 cells_around(Place p, int level, uint side)
{
    float3 at = cell_position(p, level) - 0.5, f = frac(at);
    int3 first = int3(floor(at));
    float sum = 0, weight = 0, samples = 0;
    for (uint corner = 0; corner < 8; ++corner)
    {
        uint3 c = uint3(corner & 1, corner >> 1 & 1, corner >> 2);
        float3 w = lerp(1 - f, f, float3(c));
        uint cell = find(first + int3(c), level, side, false);
        if (cell == kNone) continue;
        // A cell that has barely been seen, at the edge of a surface, says little.
        float known = float(params.cells[cell * kWords + 4] & 0xFFFFF), near = w.x * w.y * w.z, trust = near * min(known, 4096) + 1e-6;
        sum += asfloat(params.cells[cell * kWords + 3]) * trust;
        weight += trust;
        samples += near * known;
    }
    return float2(weight > 0 ? sum / weight : 0, samples);
}

// Openness at one pixel per tile, smooth across cells.
[shader("compute")][numthreads(8, 8, 1)]
void spread(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.tiles)) return;
    Place p;
    if (!place_at(id.xy, p))
    {
        params.target.Store(id.xy, float4(1, 0, 0, 0));
        return;
    }
    float sum = 0, weight = 0;
    for (uint axis = 0; axis < 3; ++axis)
    {
        float share = p.normal[axis] * p.normal[axis];
        if (share < 0.01) continue;
        uint side = axis * 2 + (p.normal[axis] < 0 ? 1 : 0);
        // Larger and larger cells, until some know enough. The smallest and the largest size fade in and out with the
        // distance, so that nothing jumps where the level changes.
        float2 known[kSizes];
        int size = 0;
        for (;; ++size)
        {
            known[size] = cells_around(p, p.level + size, side);
            known[size].y *= size == 0 ? 1 - p.next : size == kSizes - 1 ? p.next : 1;
            if (size == kSizes - 1 || (size > 0 && known[size].x * known[size].y > kEnoughOut)) break;
        }
        // Back again: each corrects the larger ones as far as its number of rays allows.
        float2 all = 0;
        for (; size >= 0; --size)
        {
            if (known[size].y <= 0) continue;
            // Their difference is real only as far as it is more than twice what chance would give; else single cells stand out.
            float likely = clamp(all.x, 1e-3, 1), chance = likely * (1.01 - likely), off = known[size].x - all.x;
            float differ = clamp(off * off / 4 - chance / known[size].y, likely * likely / kAlikeAtMost, likely * likely / kAlikeAtLeast);
            float before = min(all.y, chance / differ);
            all = float2(lerp(all.x, known[size].x, known[size].y / (known[size].y + before)), known[size].y + before);
        }
        if (all.y <= 0) continue;
        sum += share * all.x;
        weight += share;
    }
    params.target.Store(id.xy, pack_openness(weight > 0 ? sum / weight : 1, p.along, p.normal));
}
