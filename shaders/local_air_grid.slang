// Fills the grid of local_air.slang, in steps: how far the picture goes in each column, and in those around it; the light at a place in every cell, by
// one shadow ray, averaged over time; and the sum along each column. The light around comes from the grid of glass_light.slang and is
// read anew in every picture, as that is an average already.
//
// The light is kept apart from how dense the air is. So what is averaged over time changes slowly, while the puffs, which move, are
// computed anew in every picture and leave no trails.
import aether.trace;
import rt_scene;
import light_through;
import common;
import sky;
import lights;
import glass_light;
import light_at_point;
import local_air;

struct Volume
{
    float4 inside[3];  // rows, from the world to where it is a cube of side 1, or the ball in that
    float4 color;      // w: extinction per metre
    float4 drift;      // where the noise has gone, in its waves. w: waves per metre
    float softness;
    float noise;
    uint ball;
    uint pad;
}

struct Params
{
    RtScene scene;
    Frame frame;
    Sky sky;
    StructuredBuffer<Volume> volumes;
    StructuredBuffer<Light> lights;
    StructuredBuffer<float4> state;
    Texture2DArray<float4> around;   // see glass_light.slang
    SamplerState clamped;
    Texture2D<float> depth;
    Texture2D<float> reaches;        // of the step before
    RWTexture2D<float> reach;
    Texture2DArray<float4> before;   // light of the picture before, in nits. w: of how many rays
    WTexture2DArray<float4> light;
    Texture2DArray<float4> lit;      // of this one
    WTexture2DArray<float4> seen;
    WTexture2DArray<float4> glow;    // of the light around, what haze sends to the eye: as fine as `around`
    Texture2DArray<float4> glowing;  // the same
    uint count;
    uint flags;       // 1: `around` holds the light, 2: `around` holds the openness, 4: shadows are traced, 8: every other cell keeps its light, by turns, 16: `glowing` holds something
    uint turn;
    uint known;       // 1: `before` is from the picture before, 2: and the view is the same
    float far;
    float far_before;
    float limit;      // of rays that a cell remembers
    uint pad;
    float2 range;     // of the slices of `around`
    uint pad1, pad2;
}
ParameterBlock<Params> params;

static const float kForward = 0.3;  // how much the light goes on in its direction, as in haze and fine mist (Henyey-Greenstein's g)

float2 centre(uint2 column) { return (float2(column) + 0.5) / float2(kLocalGrid.xy); }
// Along the ray through a point of the picture, for one metre along the viewing direction.
float stretched(float2 at) { return length(params.frame.view_direction(at)); }

// How far the picture goes in a column at most, in metres along its rays.
[shader("compute")][numthreads(8, 8, 1)]
void reach(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= kLocalGrid.xy)) return;
    float2 size = float2(params.frame.size), from = float2(id.xy) / float2(kLocalGrid.xy) * size, to = float2(id.xy + 1) / float2(kLocalGrid.xy) * size;
    uint2 first = uint2(from), end = min(uint2(ceil(to)), params.frame.size);
    float least = 1;  // depth is reversed
    for (uint y = first.y; y < end.y && least > 0; y += 2)
        for (uint x = first.x; x < end.x; x += 2)
        {
            float4 d = params.depth.Gather(params.clamped, (float2(x, y) + 1) / size);
            least = min(least, min(min(d.x, d.y), min(d.z, d.w)));
        }
    // The corner that is farthest from the middle has the longest way.
    float2 out = max(abs(from / size - 0.5), abs(to / size - 0.5)) + 0.5;
    params.reach[id.xy] = least > 0 ? params.frame.distance(least) * stretched(out * size) : 1e9;
}

// And in those beside it, which read it too.
[shader("compute")][numthreads(8, 8, 1)]
void widen(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= kLocalGrid.xy)) return;
    float reaches = 0;
    float2 uv = centre(id.xy), texel = 1 / float2(kLocalGrid.xy);
    for (int k = 0; k < 4; ++k)
    {
        float4 r = params.reaches.Gather(params.clamped, uv + 0.5 * texel * float2((k & 1) != 0 ? 1 : -1, (k & 2) != 0 ? 1 : -1));
        reaches = max(reaches, max(max(r.x, r.y), max(r.z, r.w)));
    }
    params.reach[id.xy] = reaches * 1.01;
}

// As sample_2d, but with three numbers that belong together (the R3 sequence).
float3 sample_3d(uint2 pixel, uint dimension, uint number)
{
    uint h = hash(pixel.x + hash(pixel.y + hash(dimension)));
    uint3 v = uint3(h, hash(h), hash(h + 1)) + number * uint3(3518319155u, 2882110346u, 2360945576u);
    return float3(v >> 8) / 16777216.0;
}
// Per unit of solid angle: how much of the light that arrives from `light` goes on towards the eye.
float phase(float3 light, float3 eye)
{
    float g = kForward, k = 1 + g * g + 2 * g * dot(light, eye);
    return (1 - g * g) / (4 * kPi * k * sqrt(k));
}
bool in_any_volume(float3 p, float width)
{
    for (uint i = 0; i < params.count; ++i)
    {
        Volume v = params.volumes[i];
        float3 q = abs(transform_point(v.inside, p)), more = width * float3(length(v.inside[0].xyz), length(v.inside[1].xyz), length(v.inside[2].xyz));
        if (v.ball != 0 ? length(q) < 0.5 + max(more.x, max(more.y, more.z)) : all(q < 0.5 + more)) return true;
    }
    return false;
}

// What the air at p sends to the eye by lamps and the sun if it dims nothing, in nits per unit of its scattering.
float3 light_in(float3 p, float3 eye, float width, uint3 id)
{
    Frame frame = params.frame;
    // One lamp, by what it would give without shadows.
    float pick = sample_2d(id.xy, 500 + id.z, params.turn).x, total = 0;
    float2 u = sample_2d(id.xy, 600 + id.z, params.turn);
    float3 light = 0, way = 0;
    float share = 0;
    bool shadowed = false;
    for (uint i = 0; i < frame.light_count; ++i)
    {
        Light lamp = params.lights[i];
        Arriving l = arriving(lamp, p, u, width);
        float3 sent = l.light * phase(l.direction, eye);
        float adds = luminance(sent);
        if (adds <= 0) continue;
        total += adds;
        float part = adds / total;
        if (pick < part)
        {
            pick /= part;
            light = sent;
            share = adds;
            way = l.way;
            shadowed = lamp.casts_shadows != 0;
        }
        else pick = (pick - part) / (1 - part);
    }
    if (share > 0)
    {
        light *= total / share;
        if (shadowed && (params.flags & 4) != 0)
        {
            float distance = length(way);
            Ray ray = { p, 0, way / distance, distance * 0.999 };
            light *= (params.scene.flags & 4) == 0 ? (rt_any_opaque(params.scene, ray) ? 0 : 1) : light_through(params.scene, ray);
        }
    }
    return min(light, 60000);
}

// The same for the light around, which changes little within a cell of its grid.
[shader("compute")][numthreads(4, 4, 4)]
void shine(uint3 id : SV_DispatchThreadID)
{
    if (any(id >= kGlassGrid)) return;
    Frame frame = params.frame;
    float2 uv = (float2(id.xy) + 0.5) / float2(kGlassGrid.xy);
    float3 eye = -normalize(frame.view_direction(uv * float2(frame.size))), light;
    if ((params.flags & 1) != 0)
    {
        Around a = light_around(params.around, params.clamped, uv, distance_of(id.z, params.range), params.range);
        light = a.from(-eye * kForward);  // of first-order light, scattering keeps that much of the direction
    }
    else
    {
        // Irradiance keeps two thirds of the direction, so this weighs the two sides to keep as much as above.
        float open = (params.flags & 2) != 0 ? grid_value(params.around, params.clamped, uv, id.z, kOpen).x : 1;
        light = lerp(sky_irradiance(params.state, eye), sky_irradiance(params.state, -eye), 0.5 + 0.75 * kForward) * open;
    }
    params.glow.Store(id, float4(min(light, 60000), 0));
}

// The light in one cell. With `keeps` it is what the picture before had there, if it had any.
void fill(uint3 id, bool keeps)
{
    if (any(id >= kLocalGrid)) return;
    params.light.Store(id, 0);
    Frame frame = params.frame;
    float2 size = float2(frame.size), uv = centre(id.xy);
    float from = local_edge(id.z, params.far), to = local_edge(id.z + 1, params.far);
    float2 texel = 1 / float2(kLocalGrid.xy);
    if (from > params.reaches.Load(int3(id.xy, 0))) return;
    float middle = 0.5 * (from + to), forward = frame.orthographic() ? 1 : 1 / stretched(uv * size);
    float3 there = frame.position(uv * size, middle * forward);
    float width = length(frame.up.xyz) / kLocalGrid.y * (frame.orthographic() ? 1 : middle * forward);  // half of it
    if (!in_any_volume(there, 2 * max(width, 0.5 * (to - from)))) return;

    float4 old = 0;
    if (params.known != 0)
    {
        float3 was = float3(uv, id.z + 0.5);
        bool inside = true;
        if ((params.known & 2) == 0)
        {
            float4 clip = mul(float4(there, 1), frame.previous_clip_from_world);
            inside = clip.w > 1e-6;
            if (inside)
            {
                float2 at = clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
                was = float3(at, slice_of(frame.distance(clip.z / clip.w) * stretched(at * size), params.far_before));
                inside = all(at >= 0) && all(at <= 1) && was.z < kLocalGrid.z;
            }
        }
        if (inside)
        {
            float z = clamp(was.z - 0.5, 0, kLocalGrid.z - 1), below = min(floor(z), kLocalGrid.z - 2);
            float2 q = clamp(was.xy, 0.5 * texel, 1 - 0.5 * texel);
            float4 a = params.before.SampleLevel(params.clamped, float3(q, below), 0), b = params.before.SampleLevel(params.clamped, float3(q, below + 1), 0);
            // A side that has no light yet does not count.
            float wa = a.w > 0 ? below + 1 - z : 0, wb = b.w > 0 ? z - below : 0;
            if (wa + wb > 1e-3) old = (a * wa + b * wb) / (wa + wb);
        }
    }

    if (keeps && old.w > 0)
    {
        params.light.Store(id, old);
        return;
    }

    float3 u = sample_3d(id.xy, 400 + id.z, params.turn);
    float2 at = min((float2(id.xy) + u.xy) * texel * size, size - 0.5);
    float bent = stretched(at), distance = lerp(from, to, u.z);
    float depth = params.depth.Load(int3(uint2(at), 0));
    if (depth > 0)
    {
        // Never behind what is seen, so that no light comes through walls.
        float most = frame.distance(depth) * bent * 0.98;
        if (most < from && old.w > 0)
        {
            params.light.Store(id, old);
            return;
        }
        distance = min(distance, most);
    }
    float along = frame.orthographic() ? distance : distance / bent;
    float3 p = frame.position(at, along), eye = frame.orthographic() ? -frame.forward.xyz : normalize(frame.eye.xyz - p);
    float count = min(old.w, params.limit) + 1;
    float4 now = float4(lerp(old.rgb, light_in(p, eye, max(width, 0.5 * (to - from)), id), 1 / count), count);
    // Rounded up or down by chance, since what a picture adds is often less than the steps of half floats.
    float3 step = asfloat(max(asuint(now.rgb) & 0x7F800000, 0x38800000)) / 1024;
    now.rgb = floor(now.rgb / step + sample_2d(id.xy, 700 + id.z, params.turn).x) * step;
    params.light.Store(id, now);
}

[shader("compute")][numthreads(4, 4, 4)]
void gather(uint3 id : SV_DispatchThreadID)
{
    if ((params.flags & 8) == 0)
    {
        fill(id, false);
        return;
    }
    // Two cells for each thread. All trace in the first round and none in the second: threads side by side wait for each other, so a
    // chess board of cells that trace and cells that do not costs as much as if all did.
    uint odd = (id.y + id.z + params.turn) & 1;
    for (uint i = 0; i < 2; ++i) fill(uint3(2 * id.x + ((odd + i) & 1), id.yz), i > 0);
}

// Even noise from 0 to 1, 0.5 on average, with waves of length 1.
float waves(float3 p)
{
    int3 cell = int3(floor(p));
    float3 f = p - floor(p);
    f = f * f * f * (f * (f * 6 - 15) + 10);
    float v[8];
    for (int k = 0; k < 2; ++k)
    {
        uint z = hash(uint(cell.z + k));
        for (int j = 0; j < 2; ++j)
        {
            uint y = hash(uint(cell.y + j) + z);
            for (int i = 0; i < 2; ++i) v[k * 4 + j * 2 + i] = float(hash(uint(cell.x + i) + y) >> 8) / 16777216.0;
        }
    }
    float4 x = lerp(float4(v[0], v[2], v[4], v[6]), float4(v[1], v[3], v[5], v[7]), f.x);
    float2 y = lerp(x.xz, x.yw, f.y);
    return lerp(y.x, y.y, f.z);
}
// How much denser the puffs make the air at p than it is on average. `across`: metres that are read as one.
float puffs(Volume v, float3 p, float across)
{
    float3 q = p * v.drift.w - v.drift.xyz;
    float sum = 0, size = across * v.drift.w, weight = 0.5;
    for (int i = 0; i < 3; ++i)
    {
        // Waves that are too fine for the grid are left out, or they would flicker.
        float shows = saturate(1.5 - 2 * size);
        if (shows > 0) sum += (waves(q) - 0.5) * weight * shows;
        // The finer ones go their own way, so that puffs change while they drift.
        q = q * 2.03 + float3(17.1, 31.7, 5.3) + v.drift.zxy * 0.31;
        size *= 2;
        weight *= 0.5;
    }
    float torn = saturate(0.5 + 2.2 * sum);
    return lerp(1, 2 * torn * torn * (3 - 2 * torn), v.noise);
}
// Of the full density, at a place inside.
float fades(Volume v, float3 q)
{
    if (v.softness <= 0) return 1;
    if (v.ball != 0) return smoothstep(0, v.softness, 1 - 2 * length(q));
    float3 f = smoothstep(0, v.softness, 1 - 2 * abs(q));
    return f.x * f.y * f.z;
}

static const uint kMostVolumes = 32;  // as in local_air.cpp

[shader("compute")][numthreads(8, 8, 1)]
void sum(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= kLocalGrid.xy)) return;
    Frame frame = params.frame;
    float2 at = centre(id.xy) * float2(frame.size);
    float3 way = frame.view_direction(at), eye = frame.orthographic() ? frame.position(at, 0) : frame.eye.xyz;
    float bent = length(way);
    way /= bent;
    // Where the ray goes in and out of each.
    float2 spans[kMostVolumes];
    for (uint i = 0; i < params.count; ++i)
    {
        Volume v = params.volumes[i];
        float3 o = transform_point(v.inside, eye), d = float3(dot(v.inside[0].xyz, way), dot(v.inside[1].xyz, way), dot(v.inside[2].xyz, way));
        if (v.ball != 0)
        {
            float a = dot(d, d), b = dot(o, d), c = dot(o, o) - 0.25, root = b * b - a * c;
            spans[i] = root > 0 ? float2(-b - sqrt(root), -b + sqrt(root)) / a : float2(0, -1);
        }
        else
        {
            d = select(abs(d) < 1e-9, 1e-9, d);
            float3 a = (-0.5 - o) / d, b = (0.5 - o) / d, low = min(a, b), high = max(a, b);
            spans[i] = float2(max(low.x, max(low.y, low.z)), min(high.x, min(high.y, high.z)));
        }
    }
    float3 sent = 0;
    float passes = 1, from = 0, reaches = params.reaches.Load(int3(id.xy, 0));
    for (uint k = 0; k < kLocalGrid.z; ++k)
    {
        float to = local_edge(k + 1, params.far), middle = 0.5 * (from + to);
        float across = 2 * length(frame.up.xyz) / kLocalGrid.y * (frame.orthographic() ? 1 : middle / bent);
        float3 scatters = 0;
        float depth = 0;
        for (uint i = 0; i < params.count && from <= reaches; ++i)  // nobody sees what is behind a wall
        {
            float a = max(from, spans[i].x), b = min(to, spans[i].y);
            if (b <= a) continue;
            Volume v = params.volumes[i];
            // Twice, unless hardly anything changes in between: of the finest waves less than a quarter.
            float dense = 0;
            uint places = (b - a) * max(4 * v.drift.w, 1) < 0.25 ? 1 : 2;
            for (uint n = 0; n < places; ++n)
            {
                float3 p = eye + way * lerp(a, b, (n + 0.5) / places);
                float here = fades(v, transform_point(v.inside, p));
                if (v.noise > 0 && here > 0) here *= puffs(v, p, max(across, (b - a) / places));
                dense += here / places;
            }
            float adds = v.color.w * dense * (b - a);
            depth += adds;
            scatters += adds * v.color.rgb;
        }
        if (depth > 0)
        {
            // What it sends is dimmed by itself on the way out, too (Hillaire 2015, 28 ff.).
            float through = exp(-depth);
            // Of this cell and six beside it, as one ray each is uneven: between four cells to one side and four to the other, by turns.
            float2 uv = centre(id.xy), corner = 0.5 / float2(kLocalGrid.xy) * float2(1, (k & 1) != 0 ? 1 : -1);
            float3 light = 0.5 * (params.lit.SampleLevel(params.clamped, float3(uv + corner, k), 0).rgb + params.lit.SampleLevel(params.clamped, float3(uv - corner, k), 0).rgb);
            if ((params.flags & 16) != 0) light += grid_value(params.glowing, params.clamped, uv, slice_at(frame.orthographic() ? middle : middle / bent, params.range), 0).rgb;
            sent += scatters * light * (passes * (depth > 1e-4 ? (1 - through) / depth : 1));
            passes *= through;
        }
        params.seen.Store(uint3(id.xy, k), float4(min(sent * frame.exposure, 65000), passes));
        from = to;
    }
}
