// Direct light with ray-traced shadows. Needs Capability::ray_query.
import aether.trace;
import rt_scene;
import common;
import brdf;
import lights;
import direct_pass;

// With many lamps, walls hide most of them from most pixels. So tiles of 8 x 8 pixels remember which lamps they saw of late, and a pixel asks only
// for those that its tile or a neighbour knows. A memory never says what is lit, only whom to ask: whatever it holds, light can be late but not
// wrong. A tile looks for the lamps it does not know with a ray each per picture, from another pixel each time, and asks anew where they may have
// come into sight: where something that throws shadows moved between it and a lamp, where a lamp is new, and where it shows another surface. A single
// pixel asks for every lamp if what it shows was hidden in the picture before.
struct Memory
{
    StructuredBuffer<uint> before;    // per tile: lamps seen in this period of kPeriod pictures, in the one before, and by the pixels of the picture before; then the box around its surfaces
    RWStructuredBuffer<uint> after;   // the same, of this picture
    RWStructuredBuffer<uint> wanted;  // per tile: whom it wants to be asked in this picture, whether it knows nothing and asks for all, and which of its pixels do, 64 bits
    StructuredBuffer<uint> told;      // by the CPU, see kNumbers and the following
    Texture2D<float2> motion;
    Texture2D<uint> showed;           // depth and normal in the picture before, see pack_shown, to tell which surfaces were hidden there
    RWTexture2D<uint> shows;          // the same texture, for the next one
    uint2 tiles;
    uint words;   // of 32 lamps each, up to kMostWords
    uint others;  // lights that no tile remembers: every pixel asks for them
    uint turn;    // counts the pictures that the memory has seen
    uint forget;  // nothing is known
    uint boxes;   // where something moved
    uint still;   // every pixel shows what it showed in the picture before
    float2 jitter;  // of the picture before
}
struct Params { RtScene scene; DirectInputs inputs; Memory memory; }
ParameterBlock<Params> params;

// Leaves the surface along its normal, further away from the eye where positions are less exact.
Ray shadow_ray(Surface s, Path path)
{
    float offset = 1e-3 + 2e-4 * length(s.position - params.inputs.frame.eye.xyz);
    return { s.position + s.normal * offset, 0, path.direction, max(path.distance - 2 * offset, 0) };
}
struct SolidVisibility : IVisibility
{
    float visible(Light light, uint number, Surface s, Path path, uint2 pixel) { return rt_any_opaque(params.scene, shadow_ray(s, path)) ? 0 : 1; }
    bool costly() { return true; }
}
struct AlphaVisibility : IVisibility
{
    float visible(Light light, uint number, Surface s, Path path, uint2 pixel) { return rt_any(params.scene, shadow_ray(s, path)) ? 0 : 1; }
    bool costly() { return true; }
}

static const uint kTile = 8, kPeriod = 16, kMostWords = 8;

// Cheap necessary conditions for any receiver in the box to see the lamp.
// For a spot, even the largest projection on its axis must reach the outer
// cosine times the *shortest* distance. Keep a margin for normalisation and
// painted_cone's finite minimum aperture. Wide spots keep their whole ball.
bool can_reach(Light light, float3 lo, float3 hi)
{
    if (light.type == kDirectional) return true;
    float3 low = lo - light.position.xyz, high = hi - light.position.xyz;
    float3 delta = max(max(low, -high), 0);
    float distance2 = dot(delta, delta);
    // The diffuse return of a host lamp has a minimum squared range of 1e-6.
    float range2 = max(light.position.w * light.position.w, 1e-6);
    if (distance2 > range2 * 1.00001) return false;
    if (light.type == kSpot && light.right.w > 0 && painted(light))
    {
        float3 extent = max(low * light.direction.xyz, high * light.direction.xyz);
        float furthest = extent.x + extent.y + extent.z;
        if (furthest + 1e-4 * sqrt(range2) < min(light.right.w, 1 - 1e-6) * sqrt(distance2)) return false;
    }
    return true;
}

// A street or a building can have many short-range bulbs that do not cast
// shadows. Those aren't candidates for lamp memory. Find the ones that can
// possibly reach each tile *before* asking every pixel. The box encloses the
// actual reconstructed receivers, also in an orthographic view. Keep
// directionals, and keep original light order and sample numbers exactly.
groupshared float4 receivers[64];
groupshared float3 line_low[kTile], line_high[kTile];
groupshared uint reaches[64];
groupshared uint in_reach[kMostWords];

void light_tile<V : IVisibility>(DirectInputs p, V visibility, uint2 pixel, uint thread)
{
    bool inside = all(pixel < p.frame.size);
    bool tiled = false;
    if (p.frame.light_count >= 12 && p.frame.light_count <= 32 * kMostWords) tiled = painted(p.lights[0]);
    if (!tiled)
    {
        if (inside) light_pixel(p, visibility, pixel);
        return;
    }
    float depth = inside ? p.depth.Load(int3(pixel, 0)) : 0;
    receivers[thread] = float4(p.frame.position(p.frame.sample_point(pixel), p.frame.distance(depth)), depth);
    GroupMemoryBarrierWithGroupSync();
    // Use reductions instead of atomics so lanes with no geometry still
    // participate, and the result is deterministic on both Metal backends.
    if (thread < kTile)
    {
        float3 lo = 1e30, hi = -1e30;
        [unroll] for (uint x = 0; x < kTile; ++x)
        {
            float4 q = receivers[thread * kTile + x];
            if (q.w > 0) { lo = min(lo, q.xyz); hi = max(hi, q.xyz); }
        }
        line_low[thread] = lo;
        line_high[thread] = hi;
    }
    GroupMemoryBarrierWithGroupSync();
    uint mask = 0;
    if (thread * 4 < p.frame.light_count)
    {
        float3 lo = line_low[0], hi = line_high[0];
        [unroll] for (uint y = 1; y < kTile; ++y) { lo = min(lo, line_low[y]); hi = max(hi, line_high[y]); }
        for (uint i = thread * 4; i < min(thread * 4 + 4, p.frame.light_count); ++i)
        {
            if (can_reach(p.lights[i], lo, hi)) mask |= 1u << (i % 32);
        }
    }
    reaches[thread] = mask;
    GroupMemoryBarrierWithGroupSync();
    if (thread * 32 < p.frame.light_count)
    {
        uint bits = 0;
        [unroll] for (uint j = 0; j < 8; ++j) bits |= reaches[thread * 8 + j];
        in_reach[thread] = bits;
    }
    GroupMemoryBarrierWithGroupSync();
    if (!inside) return;
    float3 sum = 0;
    float sun = -1;
    if (depth > 0)
    {
        Surface s = load_surface(p, pixel, depth);
        for (uint w = 0; w * 32 < p.frame.light_count; ++w)
            for (uint bits = in_reach[w]; bits != 0; bits &= bits - 1)
            {
                uint i = 32 * w + firstbitlow(bits);
                Light light = p.lights[i];
                float visible;
                bool first_sun = light.type == kDirectional && sun < 0;
                sum += reflect_light(light, i, s, visibility, pixel, p.frame.index, p.frame.exposure, first_sun, visible);
                if (first_sun) sun = visible;
            }
    }
    p.target.Store(pixel, float4(min(sum * p.frame.exposure, 65000), sun < 0 ? 1 : sun));
}

// Without anything transparent in the scene, which is faster.
[shader("compute")][numthreads(8, 8, 1)]
void direct_solid(uint3 id : SV_DispatchThreadID, uint thread : SV_GroupIndex)
{
    SolidVisibility v;
    light_tile(params.inputs, v, id.xy, thread);
}
// Needs RtScene::intersection().
[shader("compute")][numthreads(8, 8, 1)]
void direct_alpha(uint3 id : SV_DispatchThreadID, uint thread : SV_GroupIndex)
{
    AlphaVisibility v;
    light_tile(params.inputs, v, id.xy, thread);
}

// The tests build these with 1, to compare with: a memory that has every lamp asked for, and one that never looks for what is new.
#ifndef EVERY_LAMP
#define EVERY_LAMP 0
#endif
#ifndef NEVER_LOOKS
#define NEVER_LOOKS 0
#endif

static const uint kNumbers = 0, kOthers = 256, kUsed = 512, kFresh = 520, kBoxes = 528;  // in Memory::told: the light of each bit; the others; bits in use; bits to look for anew; boxes, 6 numbers each
static const uint kBox = 6;
static const uint kTold = 3;  // numbers in Memory::wanted behind the lamps of a tile
// Of the lamps that may have come into sight, so few are asked by every pixel at once. If there are more, as many rays are shared among them, but
// at least kRays pixels look for each: light through a keyhole may reach only a few pixels of a tile.
static const uint kOutright = 4, kRays = 8;
uint rays_for_each(uint lamps) { return max(kRays, kOutright * 64 / max(lamps, 1) / kRays * kRays); }

groupshared float4 g_at[64];  // what the pixels show; w: depth, 0 for nothing
groupshared float3 g_low, g_high;
groupshared uint g_shown, g_new, g_count;
groupshared uint g_now[kMostWords], g_past[kMostWords], g_seen[kMostWords], g_anew[kMostWords], g_list[kMostWords * 32];
groupshared uint g_hidden[64];
groupshared uint g_bits[64 * kMostWords], g_old[8 * kMostWords], g_state[64];  // what each thread has to say; others gather it. (InterlockedOr after a ray loses bits on Metal.)

// 64 consecutive numbers give every pixel of the tile once, and any eight in a row from a multiple of eight lie in eight columns and eight rows: a
// strip of light one pixel wide across the tile is met by every such set.
uint2 spread_in_tile(uint i)
{
    uint x = i & 7;
    return uint2(x, ((i >> 3) + 3 * x) & 7);
}

// Whether something in `low` to `high` may be between a point of the box a and a lamp of that size: whether the box that shrinks from one to the
// other meets it on its way. On each axis both ends move evenly, so each condition holds for a part of the way.
bool may_cross(float3 low, float3 high, float3 lamp, float size, float3 box_low, float3 box_high)
{
    float3 from = (low + high - box_low - box_high) / 2, reach = (high - low + box_high - box_low) / 2;
    float3 way = lamp - (low + high) / 2, grow = size - (high - low) / 2;
    float3 b0 = way - grow, b1 = -way - grow, a0 = from - reach, a1 = -from - reach;
    b0 = select(abs(b0) < 1e-9, float3(1e-9), b0);
    b1 = select(abs(b1) < 1e-9, float3(1e-9), b1);
    float3 t0 = -a0 / b0, t1 = -a1 / b1;
    float3 last = min(select(b0 > 0, t0, float3(1)), select(b1 > 0, t1, float3(1))), first = max(select(b0 < 0, t0, float3(0)), select(b1 < 0, t1, float3(0)));
    return max(first.x, max(first.y, first.z)) <= min(last.x, min(last.y, last.z));
}

// Half a float of depth, and 8 bits for each axis of a normal as pack_normal has it.
uint pack_shown(float depth, uint normal) { return f32tof16(depth) | (normal >> 8 & 0xFF) << 16 | (normal >> 24) << 24; }
float shown_depth(uint v) { return f16tof32(v & 0xFFFF); }
float3 shown_normal(uint v) { return unpack_normal((v >> 16 & 0xFF) << 8 | (v >> 24) << 24 | 0x00800080); }

// Whether the picture before showed something else at the place of this surface: it was behind something, or not there. What a tile knows was seen by
// what it showed, so nobody has asked for such a pixel: something that moves away can uncover the light of a lamp that shines from another side.
bool was_hidden(Frame f, Memory m, uint2 pixel, float3 at)
{
    float4 clip = mul(float4(at, 1), f.previous_clip_from_world);
    if (clip.w <= 0) return true;
    float3 then = clip.xyz / clip.w;
    float2 from = (then.xy * float2(0.5, -0.5) + 0.5) * float2(f.size);
    bool moves = any(abs(from - f.sample_point(pixel) - m.motion.Load(int3(pixel, 0))) > 0.5);
    if (moves)
    {
        // It moves by itself. If it throws shadows, it lies in one of the boxes, and every lamp that its tile does not know is looked for.
        for (uint i = 0; i < m.boxes; ++i)
        {
            uint b = kBoxes + i * kBox;
            float3 low = float3(asfloat(m.told[b]), asfloat(m.told[b + 1]), asfloat(m.told[b + 2])), high = float3(asfloat(m.told[b + 3]), asfloat(m.told[b + 4]), asfloat(m.told[b + 5]));
            if (all(at >= low - 0.02) && all(at <= high + 0.02)) return false;
        }
        // Else it throws none, and light comes to this place as before. If a surface was seen here that faced the same way, its lamps are known: a
        // ground that follows the eye in steps is the same ground.
    }
    // Of the four samples around it one lies on the same side of any edge that passes, so between them is the depth that it had.
    int2 corner = int2(floor(from - 0.5 - m.jitter));
    if (any(corner < -1) || any(corner >= int2(f.size))) return true;
    float low = 1, high = 0;
    bool faced = !moves;
    float3 normal = moves ? unpack_normal(params.inputs.normal.Load(int3(pixel, 0)).x) : float3(0);
    for (uint k = 0; k < 4; ++k)
    {
        uint shown = m.showed.Load(int3(clamp(corner + int2(k & 1, k >> 1), int2(0), int2(f.size) - 1), 0));
        float depth = shown_depth(shown);
        low = min(low, depth);
        high = max(high, depth);
        faced = faced || (depth > 0 && dot(shown_normal(shown), normal) > 0.99);
    }
    if (!faced) return true;
    float spare = then.z * 0.005 + then.z * then.z * 0.01 / f.forward.w;  // half a percent of the distance and 1 cm
    return then.z < low - spare || then.z > high + spare;
}

void look<V : IVisibility>(V visibility, uint2 tile, uint bit, uint2 at, uint thread)
{
    DirectInputs p = params.inputs;
    float4 here = g_at[at.y * kTile + at.x];
    if (here.w == 0) return;
    uint2 pixel = tile * kTile + at;
    uint i = params.memory.told[kNumbers + bit];
    // Most of the lamps a tile does not know are simply too far away.
    // Reject that particular sample before reading its G-buffer and BRDF.
    // Keep the candidate count and the sampling schedule of every lamp.
    Light source = p.lights[i];
    if (!can_reach(source, here.xyz, here.xyz)) return;
    float visible;
    float3 light = reflect_light(source, i, load_surface(p, pixel, here.w), visibility, pixel, p.frame.index, p.frame.exposure, true, visible);
    if (any(light > 0)) g_bits[thread * kMostWords + bit / 32] |= 1u << (bit % 32);
}

void look_around<V : IVisibility>(V visibility, uint2 tile, uint thread)
{
    DirectInputs p = params.inputs;
    Memory m = params.memory;
    uint words = m.words, row = 3 * words + kBox, at = (tile.y * m.tiles.x + tile.x) * row, w = 0;
    uint2 pixel = tile * kTile + uint2(thread % kTile, thread / kTile);
    float depth = all(pixel < p.frame.size) ? p.depth.Load(int3(pixel, 0)) : 0;
    g_at[thread] = depth > 0 ? float4(p.frame.position(p.frame.sample_point(pixel), p.frame.distance(depth)), depth) : float4(0);
    g_hidden[thread] = depth > 0 && m.still == 0 && m.forget == 0 && NEVER_LOOKS == 0 && was_hidden(p.frame, m, pixel, g_at[thread].xyz) ? 1 : 0;
    for (w = 0; w < kMostWords; ++w) g_bits[thread * kMostWords + w] = 0;
    g_state[thread] = 0;
    if (thread < 8)
        for (w = 0; w < kMostWords; ++w) g_old[thread * kMostWords + w] = 0;
    GroupMemoryBarrierWithGroupSync();

    // What was known where these surfaces were in the picture before, if they were in sight: within the box around what that tile showed. Each corner
    // brings what the pixels there saw. What was known beyond that comes from one place, another one each picture: from all of them it would spread by
    // a tile with every picture of a camera that moves, until everybody asks for everything.
    if (thread < 5)
    {
        static const uint2 kCorner[4] = { uint2(0, 0), uint2(7, 0), uint2(0, 7), uint2(7, 7) };
        uint2 spot = thread == 0 ? spread_in_tile(m.turn + hash(at + 1)) : kCorner[thread - 1];
        if (thread == 0 && g_at[spot.y * kTile + spot.x].w == 0)  // something thin before the sky
            for (uint i = 0; i < 64; ++i)
                if (g_at[i].w > 0) { spot = uint2(i % kTile, i / kTile); break; }
        float4 here = g_at[spot.y * kTile + spot.x];
        if (here.w > 0)
        {
            uint2 corner = tile * kTile + spot;
            float2 from = float2(corner) + 0.5 + m.motion.Load(int3(corner, 0));
            float4 clip = mul(float4(here.xyz, 1), p.frame.previous_clip_from_world);
            bool known = false;
            // From where this surface was, or else from what was seen at its place, see was_hidden.
            for (uint way = 0; way < 2 && !known && m.forget == 0; ++way)
            {
                if (way == 1) from = clip.w > 0 ? (clip.xy / clip.w * float2(0.5, -0.5) + 0.5) * float2(p.frame.size) : float2(-1);
                if (any(from < 0) || any(from >= float2(p.frame.size))) continue;
                uint2 source = uint2(from) / kTile;
                uint old = (source.y * m.tiles.x + source.x) * row, box = old + 3 * words;
                float3 low = float3(asfloat(m.before[box]), asfloat(m.before[box + 1]), asfloat(m.before[box + 2]));
                float3 high = float3(asfloat(m.before[box + 3]), asfloat(m.before[box + 4]), asfloat(m.before[box + 5]));
                float3 margin = 0.15 + 0.25 * max(high - low, 0);  // also for what moves
                known = all(here.xyz >= low - margin) && all(here.xyz <= high + margin);
                for (w = 0; known && w < words; ++w)
                {
                    g_bits[thread * kMostWords + w] = m.before[old + 2 * words + w] | (thread == 0 ? m.before[old + w] : 0);
                    g_old[thread * kMostWords + w] = thread == 0 ? m.before[old + words + w] : 0;
                }
            }
            g_state[thread] = known ? 1 : 2;
        }
    }
    if (thread == 8)
    {
        float3 low = 1e30, high = -1e30;
        for (uint i = 0; i < 64; ++i)
            if (g_at[i].w > 0) { low = min(low, g_at[i].xyz); high = max(high, g_at[i].xyz); }
        g_low = low;
        g_high = high;
        g_shown = low.x <= high.x ? 1 : 0;
    }
    GroupMemoryBarrierWithGroupSync();
    if (thread < kMostWords)
    {
        uint now = 0, past = 0;
        for (uint i = 0; i < 5; ++i)
        {
            now |= g_bits[i * kMostWords + thread];
            past |= g_old[i * kMostWords + thread];
        }
        g_now[thread] = now;
        g_past[thread] = past;
    }
    if (thread == 8)
    {
        uint state = 0;
        for (uint i = 0; i < 5; ++i) state |= g_state[i];
        g_new = NEVER_LOOKS != 0 ? m.forget : state == 1 ? 0 : 1;
    }
    GroupMemoryBarrierWithGroupSync();

    // Which of the lamps that the tile does not know may have come into sight.
    bool looks = g_shown != 0 && g_new == 0 && NEVER_LOOKS == 0;
    uint anew = 0;
    for (uint bit = thread, k = 0; looks && bit < words * 32; bit += 64, ++k)
    {
        uint one = 1u << (bit % 32), word = bit / 32;
        if ((m.told[kUsed + word] & one) == 0 || (g_now[word] & one) != 0) continue;
        bool ask = (m.told[kFresh + word] & one) != 0;
        if (!ask && m.boxes != 0)
        {
            Light light = p.lights[m.told[kNumbers + bit]];
            float size = rectangular_source(light) ? length(light.right.xyz) + length(light.up.xyz) : light.direction.w;
            float3 away = max(max(g_low - light.position.xyz, light.position.xyz - g_high), 0);
            bool near = dot(away, away) < light.position.w * light.position.w;
            for (uint i = 0; near && !ask && i < m.boxes; ++i)
            {
                uint b = kBoxes + i * kBox;
                ask = may_cross(g_low, g_high, light.position.xyz, size, float3(asfloat(m.told[b]), asfloat(m.told[b + 1]), asfloat(m.told[b + 2])),
                                float3(asfloat(m.told[b + 3]), asfloat(m.told[b + 4]), asfloat(m.told[b + 5])));
            }
        }
        if (ask) anew |= 1u << k;
    }
    for (w = 0; w < kMostWords; ++w) g_bits[thread * kMostWords + w] = 0;
    g_state[thread] = anew;
    GroupMemoryBarrierWithGroupSync();
    if (thread < kMostWords)
    {
        uint mask = 0;
        for (uint bit = 0; bit < 32; ++bit)
        {
            uint lamp = thread * 32 + bit;
            mask |= (g_state[lamp % 64] >> (lamp / 64) & 1) << bit;
        }
        g_anew[thread] = mask;
    }
    GroupMemoryBarrierWithGroupSync();
    if (thread < kMostWords)
    {
        uint first = 0;
        for (w = 0; w < thread; ++w) first += countbits(g_anew[w]);
        for (uint bits = g_anew[thread]; bits != 0; bits &= bits - 1) g_list[first++] = thread * 32 + firstbitlow(bits);
        if (thread == kMostWords - 1) g_count = first;
    }
    GroupMemoryBarrierWithGroupSync();

    bool outright = g_count <= kOutright;
    if (looks)
    {
        uint tile_hash = hash(at + 1);
        uint rays = rays_for_each(g_count);
        for (uint q = thread; !outright && q < g_count * rays; q += 64)
        {
            uint bit = g_list[q / rays];
            look(visibility, tile, bit, spread_in_tile((m.turn + hash(tile_hash + bit)) * rays + q % rays), thread);
        }
        for (uint bit = thread; bit < words * 32; bit += 64)
        {
            uint one = 1u << (bit % 32), word = bit / 32;
            if ((m.told[kUsed + word] & one) != 0 && ((g_now[word] | g_anew[word]) & one) == 0) look(visibility, tile, bit, spread_in_tile(m.turn + hash(tile_hash + bit)), thread);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (thread < words)
    {
        uint seen = 0;
        for (uint i = 0; i < 64; ++i) seen |= g_bits[i * kMostWords + thread];
        bool fresh = m.turn % kPeriod == 0;
        uint current = (fresh ? 0 : g_now[thread]) | seen, past = fresh ? g_now[thread] : g_past[thread];
        m.after[at + thread] = current;
        m.after[at + words + thread] = past;
        m.after[at + 2 * words + thread] = 0;
        m.wanted[(tile.y * m.tiles.x + tile.x) * (words + kTold) + thread] = g_shown == 0 ? 0 : current | past | (outright ? g_anew[thread] : 0);
    }
    if (thread == 0) m.wanted[(tile.y * m.tiles.x + tile.x) * (words + kTold) + words] = g_shown != 0 && g_new != 0 ? 1 : 0;
    if (thread < 2)
    {
        uint hidden = 0;
        for (uint i = 0; i < 32; ++i) hidden |= g_hidden[thread * 32 + i] << i;
        m.wanted[(tile.y * m.tiles.x + tile.x) * (words + kTold) + words + 1 + thread] = hidden;
    }
    if (thread == 0)
        for (uint i = 0; i < 3; ++i)
        {
            m.after[at + 3 * words + i] = asuint(g_low[i]);
            m.after[at + 3 * words + 3 + i] = asuint(g_high[i]);
        }
}

void light_remembered<V : IVisibility>(V visibility, uint2 pixel, uint2 tile, uint thread)
{
    DirectInputs p = params.inputs;
    Memory m = params.memory;
    uint words = m.words, w = 0;
    // look_around already bounded the actual receivers. Intersect both
    // lists with this box: unshadowed bulbs never enter the memory, and a
    // neighbour (or a disocclusion) can request distant shadowed lamps.
    // Keep original bit positions, hence sample numbers and summation order.
    bool tiled = EVERY_LAMP == 0 && p.frame.light_count >= 12 && painted(p.lights[0]);
    if (tiled)
    {
        uint other = 0, shadow = 0;
        uint start = thread * 4;
        if (start < max(m.others, words * 32))
        {
            uint box = (tile.y * m.tiles.x + tile.x) * (3 * words + kBox) + 3 * words;
            float3 lo = float3(asfloat(m.after[box]), asfloat(m.after[box + 1]), asfloat(m.after[box + 2]));
            float3 hi = float3(asfloat(m.after[box + 3]), asfloat(m.after[box + 4]), asfloat(m.after[box + 5]));
            for (uint k = start; k < min(start + 4, m.others); ++k)
                if (can_reach(p.lights[m.told[kOthers + k]], lo, hi)) other |= 1u << (k % 32);
            if (start < words * 32)
            {
                uint used = m.told[kUsed + start / 32];
                for (uint k = start; k < start + 4; ++k)
                {
                    uint one = 1u << (k % 32);
                    if ((used & one) == 0) continue;  // holes have no light number
                    if (can_reach(p.lights[m.told[kNumbers + k]], lo, hi)) shadow |= one;
                }
            }
        }
        reaches[thread] = other;
        g_state[thread] = shadow;
    }
    else if (thread * 32 < m.others) in_reach[thread] = ~0u >> (32 - min(32u, m.others - thread * 32));
    if (thread < words)
    {
        uint wanted = EVERY_LAMP != 0 || m.wanted[(tile.y * m.tiles.x + tile.x) * (words + kTold) + words] != 0 ? ~0u : 0u;
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x)
            {
                uint2 other = uint2(clamp(int2(tile) + int2(x, y), int2(0), int2(m.tiles) - 1));
                wanted |= m.wanted[(other.y * m.tiles.x + other.x) * (words + kTold) + thread];
            }
        g_past[thread] = m.told[kUsed + thread];
        g_now[thread] = wanted & g_past[thread];
    }
    for (w = 0; w < kMostWords; ++w) g_bits[thread * kMostWords + w] = 0;
    GroupMemoryBarrierWithGroupSync();
    if (tiled)
    {
        if (thread * 32 < m.others)
        {
            uint other = 0;
            [unroll] for (uint j = 0; j < 8; ++j) other |= reaches[thread * 8 + j];
            in_reach[thread] = other;
        }
        if (thread < words)
        {
            uint shadow = 0;
            [unroll] for (uint j = 0; j < 8; ++j) shadow |= g_state[thread * 8 + j];
            g_past[thread] = shadow;
            g_now[thread] &= shadow;
        }
        GroupMemoryBarrierWithGroupSync();
    }

    bool inside = all(pixel < p.frame.size);
    float depth = inside ? p.depth.Load(int3(pixel, 0)) : 0;
    float3 sum = 0;
    float sun = -1;
    if (depth > 0)
    {
        Surface s = load_surface(p, pixel, depth);
        bool all_lamps = (m.wanted[(tile.y * m.tiles.x + tile.x) * (words + kTold) + words + 1 + thread / 32] >> (thread % 32) & 1) != 0;
        for (w = 0; w * 32 < m.others; ++w)
            for (uint bits = in_reach[w]; bits != 0; bits &= bits - 1)
            {
                uint i = m.told[kOthers + w * 32 + firstbitlow(bits)];
                Light light = p.lights[i];
                float visible;
                bool first_sun = light.type == kDirectional && sun < 0;  // its visibility is kept, so it is asked every time
                sum += reflect_light(light, i, s, visibility, pixel, p.frame.index, p.frame.exposure, first_sun, visible);
                if (first_sun) sun = visible;
            }
        for (w = 0; w < words; ++w)
        {
            uint seen = 0;
            for (uint bits = all_lamps ? g_past[w] : g_now[w]; bits != 0; bits &= bits - 1)
            {
                uint bit = firstbitlow(bits), i = m.told[kNumbers + w * 32 + bit];
                float visible;
                float3 light = reflect_light(p.lights[i], i, s, visibility, pixel, p.frame.index, p.frame.exposure, false, visible);
                sum += light;
                if (any(light > 0)) seen |= 1u << bit;
            }
            g_bits[thread * kMostWords + w] = seen;
        }
    }
    if (inside)
    {
        p.target.Store(pixel, float4(min(sum * p.frame.exposure, 65000), sun < 0 ? 1 : sun));
        m.shows.Store(pixel, pack_shown(depth, p.normal.Load(int3(pixel, 0)).x));
    }
    GroupMemoryBarrierWithGroupSync();
    if (thread < words)
    {
        uint seen = 0;
        for (uint i = 0; i < 64; ++i) seen |= g_bits[i * kMostWords + thread];
        m.after[(tile.y * m.tiles.x + tile.x) * (3 * words + kBox) + 2 * words + thread] = seen;
    }
}

#define TILE_ENTRY(name, Visibility, call) \
    [shader("compute")][numthreads(8, 8, 1)] \
    void name(uint3 group : SV_GroupID, uint3 id : SV_DispatchThreadID, uint thread : SV_GroupIndex) { Visibility v; call; }
TILE_ENTRY(look_solid, SolidVisibility, look_around(v, group.xy, thread))
TILE_ENTRY(look_alpha, AlphaVisibility, look_around(v, group.xy, thread))
TILE_ENTRY(remembered_solid, SolidVisibility, light_remembered(v, id.xy, group.xy, thread))
TILE_ENTRY(remembered_alpha, AlphaVisibility, light_remembered(v, id.xy, group.xy, thread))
