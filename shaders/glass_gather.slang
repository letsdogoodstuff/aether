// The light around surfaces that let light through (glass_light.slang), and what the nearest of them mirrors. Rays that hit
// something read the light there from the irradiance cache of the realtime GI, as reflections of opaque surfaces do.
import gi_lookup;
import rt_scene;
import rt_lights;
import brdf;
import aether.trace;
import common;
import atmosphere;
import air;
import glass_light;
import glass_pass;
import lights;
import water_memory;

struct Params
{
    RtScene scene;
    GiLookup gi;  // only with global illumination
    Frame frame;
    Air air;
    Texture2D<float> depth;
    SamplerState clamped;
    Texture2DArray<float4> before;   // the grid of the previous frame
    WTexture2DArray<float4> grid;
    Texture2DArray<float4> around;   // the grid of this one
    Texture2DArray<float4> air_light;
    Texture2D<uint4> nearest;        // of the layer
    Texture2D<uint2> matt;
    RWTexture2D<float4> layer;
    // What water remembers of the pictures before, see `Kept`. The light on it and what it mirrors, neither times what it sends back.
    Texture2D<float4> old_light;
    Texture2D<uint2> old_mirror;
    WTexture2D<float4> new_light;
    WTexture2D<uint2> new_mirror;
    RWTexture2D<float4> lit;         // Layer.lit
    StructuredBuffer<Light> lights;
    uint turn;
    uint known;   // 1: `before` is from the previous frame, 2: and the view is the same
    float limit;  // of rays that a cell remembers
    float quick;  // and where the light changes, see `follow`
    float2 range, before_range;  // of the slices of the grid, and of `before`
    uint calm;    // for how many pictures water remembers its light, 0: nothing is known. + 256: nor of what it mirrors. + 512: there is some
    uint end;
}
ParameterBlock<Params> params;

static const uint kRays = 2, kAtFirst = 12;  // per cell and frame
static const float kTries = 12;              // frames that a new cell waits for the light cache to know what its rays hit
static const uint kSteps = 3;                // until a ray must be outside, as in openness.slang
static const float kReachesSky = 0.8;        // of them where nothing is in the way; the same

// As sample_2d, but with four numbers that belong together: two calls of that one go up in step, so they would only ever meet along
// a line. This is the R4 sequence.
float4 sample_4d(uint2 pixel, uint dimension, uint number)
{
    uint h = hash(pixel.x + hash(pixel.y + hash(dimension)));
    uint4 v = uint4(h, hash(h), hash(h + 1), hash(h + 2)) + number * uint4(3679390609u, 3152041523u, 2700274807u, 2313257605u);
    return float4(v >> 8) / 16777216.0;
}
float3 on_sphere(float2 u)
{
    float z = 1 - 2 * u.x, r = sqrt(max(0, 1 - z * z)), phi = 2 * kPi * u.y;
    return float3(r * cos(phi), r * sin(phi), z);
}

struct Cell { float3 position; float4 value[4]; float count; float width; float recent, tries; float3 before; }
// A new point in it for each frame, which lies in front of what is opaque: so no light comes through walls. And what is known.
Cell cell_at(uint3 id, uint kinds)
{
    Cell c = {};
    float2 size = float2(params.frame.size);
    float4 u = sample_4d(id.xy, 100 + id.z, params.turn);
    float2 at = min((float2(id.xy) + u.xy) / float2(kGlassGrid.xy) * size, size - 0.5);
    float along = distance_of(id.z - 0.5 + u.z, params.range);
    float depth = params.depth.Load(int3(uint2(at), 0));
    if (depth > 0) along = min(along, params.frame.distance(depth) * 0.98);
    c.position = params.frame.position(at, along);
    c.width = 2 * length(params.frame.up.xyz) / kGlassGrid.y * (params.frame.orthographic() ? 1 : along);
    if (params.known == 0) return c;
    float middle = distance_of(id.z, params.range);
    float3 before = float3((float2(id.xy) + 0.5) / float2(kGlassGrid.xy), slice_at(middle, params.before_range));
    if ((params.known & 2) == 0)
    {
        float4 clip = mul(float4(params.frame.position(before.xy * size, middle), 1), params.frame.previous_clip_from_world);
        if (clip.w <= 1e-6) return c;
        before = float3(clip.xy / clip.w * float2(0.5, -0.5) + 0.5, slice_at(params.frame.distance(clip.z / clip.w), params.before_range));
        if (any(before.xy < 0) || any(before.xy > 1)) return c;
    }
    if (before.z < -0.6 || before.z > kGlassGrid.z - 0.4) return c;  // the range has grown
    for (uint k = 0; k < kinds; ++k) c.value[k] = grid_value(params.before, params.clamped, before.xy, before.z, k);
    float4 known = grid_value(params.before, params.clamped, before.xy, before.z, kCount);
    c.count = known.x;
    c.recent = known.y;
    c.tries = known.w;
    c.before = before;
    return c;
}
// A cell that remembers many rays is calm, but would follow a change slowly. So each also keeps the mean brightness over few rays. Where
// that is far from the one over many, the light has changed: the cell takes over that brightness and remembers few again. The few alone
// vary by a tenth, and by a third where the light comes from small bright places, so the cells around are asked as well: noise differs
// from cell to cell, a lamp does not.
// Less than kDark (nits) is none: there the steps of half floats would pass for a change in every picture.
static const float kDark = 1e-4;
void follow(inout Cell c)
{
    if (c.count <= params.quick) return;
    float many = c.value[0].x + c.value[1].x + c.value[2].x, own = abs(c.recent - many) / max(max(c.recent, many), kDark), all = 0;
    for (uint i = 0; i < 8; ++i)
    {
        float3 step = float3(i & 1, i >> 1 & 1, i >> 2) * 2 - 1;
        float2 near = grid_value(params.before, params.clamped, c.before.xy + step.xy / float2(kGlassGrid.xy), c.before.z + step.z, kCount).yz;
        all += (near.x - near.y) / max(max(near.x, near.y), kDark);
    }
    float changed = max(smoothstep(0.15, 0.3, abs(all) / 8), smoothstep(0.7, 0.95, own));
    if (changed <= 0) return;
    float scale = lerp(1, clamp(c.recent / max(many, 1e-20), 0.25, 4), changed);
    for (uint k = 0; k < 3; ++k) c.value[k] *= scale;
    c.count *= pow(params.quick / c.count, changed);
}
void keep(uint3 id, float4 value, uint kind)
{
    // Rounded up or down by chance: what a frame adds is often less than the steps of half floats.
    float4 step = asfloat(max(asuint(value) & 0x7F800000, 0x38800000)) / 1024;
    value = floor(value / step + sample_2d(id.xy, 300 + id.z * 4 + kind, params.turn).x) * step;
    params.grid.Store(uint3(id.xy, id.z + kind * kGlassGrid.z), value);
}

static const float kUnseen = 1024;  // 1 over what a lamp must add to be asked in every picture
// In nits, what leaves the surface at a ray's end against the ray. `width`: of the bundle of rays that this one stands for.
// `aimed`: how many points on emitters are sampled as well, for each ray over all directions; they share by the balance heuristic
// (Veach 1997). `sharp`: for a mirror, which no emitters are sampled for, and which also shows what is only seen.
// `seen`: how much of a nit is seen in the picture, where 1 is white: a lamp that adds next to nothing seldom sends a ray for its shadow.
bool light_at(RtWetHit met, float3 direction, float width, float4 u, bool sharp, float seen, float aimed, out float3 light)
{
    light = 0;
    RtHit hit = met.hit;
    if (!hit.valid()) { light = sharp ? rt_sky(params.scene, met.direction) : rt_sky_diffuse(params.scene, met.direction); return true; }
    RtSurface s = rt_surface(params.scene, hit, direction);
    RtHitMaterial m = rt_material(params.scene, s, width, abs(dot(s.geometric_normal, direction)));
    m.base_color *= met.own;
    float3 direct, bounce;
    bool known = gi_irradiance(params.gi, params.scene, s, u.xy - 0.5, direct, bounce);
    if (m.only_seen && !sharp) m.emissive = 0;  // the glass of a lamp, whose light counts by itself
    m.emissive /= 1 + 4 * kPi * aimed * rt_emissive_density(params.scene, s, direction, hit.t);
    // The cells of the cache are too coarse for shadows in a mirror.
    if (sharp && width < 0.5 * gi_cell_size(params.gi, s.position))
    {
        direct = 0;
        float3 origin = rt_offset(s);
        float total = 0, chosen_weight = 0;
        uint chosen = kRtNone;
        for (uint i = 0; i <= params.scene.light_count; ++i)
        {
            bool last = i == params.scene.light_count;
            if (last && chosen == kRtNone) break;
            RtLight lamp = params.scene.lights[last ? chosen : i];
            float weight = last ? chosen_weight / total : 1;
            if (!last)
            {
                float adds = rt_light_importance(lamp, origin, s.normal);
                if (adds <= 0) continue;
                if (lamp.type != kRtDirectional)
                {
                    total += adds;
                    float share = adds / total;
                    if (u.z < share) { chosen = i; chosen_weight = adds; u.z /= share; }
                    else u.z = (u.z - share) / (1 - share);
                    continue;
                }
            }
            RtLightSample l = rt_sample_light(lamp, origin, u.xw);
            float cosine = dot(s.normal, l.direction);
            if (!l.valid() || cosine <= 0 || dot(s.geometric_normal, l.direction) <= 0) continue;
            float3 sent = l.light * (cosine / (weight * kPi));
            float chance = last ? saturate(luminance(m.base_color * sent) * seen * kUnseen) : 1;
            if (chance < 1 && u.z >= chance) continue;
            if (lamp.casts_shadows != 0 && rt_any(params.scene, { origin, 0, l.direction, l.distance })) continue;
            direct += sent / chance;
        }
    }
    light = (m.emissive + m.base_color * (direct + bounce)) * met.share;
    return known || any(m.emissive > 0);
}

// Needs RtScene::intersection(), as all here.
[shader("compute")][numthreads(4, 4, 4)]
void gather_light(uint3 id : SV_DispatchThreadID)
{
    if (any(id >= kGlassGrid)) return;
    Cell c = cell_at(id, 3);
    follow(c);
    uint rays = c.count < kAtFirst ? kAtFirst : kRays, aimed = params.scene.emissive_count > 0 ? rays / 2 : 0;
    float usual = luminance(float3(c.value[0].x, c.value[1].x, c.value[2].x));
    float3 mean = 0, got[kAtFirst], from[kAtFirst];
    float3x3 toward = 0;
    float found = 0, bright = 0;
    for (uint i = 0; i < rays; ++i)
    {
        uint number = params.turn * kAtFirst + i;
        float4 u = sample_4d(id.xy, 400 + id.z, number);
        float3 d = on_sphere(u.xy), light;
        RtWetHit met = rt_closest_wet(params.scene, { c.position, 0, d, 1e5 }, true);
        RtHit hit = met.hit;
        if (!light_at(met, d, c.width + max(hit.t, 0) * 0.5, float4(u.zw, 0, 0), false, 0, float(aimed) / float(rays), light)) continue;
        // A ray that happens on a small lamp would show for many frames. So one ray moves a cell by no more than 4/3 of its light, and cells
        // that remember so few rays show the mean of 27, see share_light. The limit must not be lower: it is measured by the cell's own
        // light, which it lowers. At 16 times that, half the light was missing of a bright wall that one ray of eight meets.
        if (c.count >= kAtFirst && usual > 0) light *= min(1, clamp(c.count * 4 / 3, 16, 64) * usual / max(luminance(light), 1e-9) + 1e-3);
        got[uint(found)] = light;
        from[uint(found)] = d;
        bright += luminance(light);
        ++found;
    }
    for (uint i = 0; i < uint(found); ++i)
    {
        // Nor is it known in a new cell what is usual, but for what the other rays found.
        float3 light = got[i];
        float own = luminance(light), others = bright - own;
        if (c.count < kAtFirst && others > 0) light *= min(1, 4 * others / ((found - 1) * own + 1e-20));
        mean += light;
        toward[0] += light.r * from[i];
        toward[1] += light.g * from[i];
        toward[2] += light.b * from[i];
    }
    // Not known yet is not dark. While the cache has no light for most of what a new cell's rays hit, the cell shows the mean of what they
    // did find in these pictures, with the rest dark, and begins again in the next one. Else one ray that meets a flame would stand for
    // all, for many pictures. Some places never get light in the cache: after a few pictures the cell goes on with what its rays found.
    bool early = c.count < kAtFirst && found * 2 < rays, wait = early && c.tries < kTries;
    float cast = early && !wait ? float(rays) : found;
    if (wait) found = rays;
    // Rays alone would find a small lamp so seldom that its light came in patches.
    for (uint i = 0; i < aimed; ++i)
    {
        uint number = params.turn * kAtFirst + i;
        RtEmissiveSample e = rt_sample_emissive(params.scene, c.position, sample_4d(id.xy, 700 + id.z, number));
        if (e.sample.density <= 0) continue;
        float3 to = rt_offset(e.position, e.normal, e.extent) - c.position;  // just before the triangle itself
        float away = max(length(to), 1e-6);
        Ray ray = { c.position, 0, to / away, away };
        if (rt_any(params.scene, ray)) continue;
        float3 light = e.sample.light * rt_through_water(params.scene, ray, false) * (found * e.sample.density / (4 * kPi * aimed * e.sample.density + rays));
        mean += light;
        toward[0] += light.r * e.sample.direction;
        toward[1] += light.g * e.sample.direction;
        toward[2] += light.b * e.sample.direction;
    }
    float count = wait ? 0 : min(c.count + cast, params.limit), weight = found > 0 ? 1 / (wait ? found * (c.tries + 1) : max(count, found)) : 0;
    float many = 0;
    for (uint k = 0; k < 3; ++k)
    {
        float4 value = c.value[k] + (float4(mean[k], 3 * toward[k]) - c.value[k] * found) * weight;
        // Light from one direction alone is this much, and nothing is more: so no mistake in what is remembered can grow.
        value.yzw *= min(1, 3 * max(value.x, 0) / max(length(value.yzw), 1e-20));
        many += value.x;
        keep(id, value, k);
    }
    float few = c.recent + (mean.r + mean.g + mean.b - c.recent * found) * (wait || found <= 0 ? weight : 1 / max(min(count, params.quick), found));
    keep(id, float4(count, few, many, wait ? c.tries + 1 : 0), kCount);
}

// A few rays that met something bright make a cell of a new grid far too bright, which shows as a blob. Its neighbours do not share that
// mistake. So what is read is the mean of a cell and the 26 around it, each as much as it knows. The older a cell, the less it asks:
// not at all from kGrown rays on. Not across walls: a neighbour does not count if it lies behind what is seen at the cell, or the cell
// behind what is seen at the neighbour. Rays of a cell that is behind something itself begin in front of that, see `cell_at`.
// Cells that still wait for the light cache (0 rays) hold what is not known as dark, so only others that wait ask them.
static const float2 kGrown = float2(256, 1024);
float slice_of_scene(int2 cell)
{
    float2 at = (float2(cell) + 0.5) / float2(kGlassGrid.xy) * float2(params.frame.size);
    float depth = params.depth.Load(int3(int2(at), 0));
    return depth > 0 ? slice_at(params.frame.distance(depth), params.range) : 1e6;
}
[shader("compute")][numthreads(4, 4, 4)]
void share_light(uint3 id : SV_DispatchThreadID)
{
    if (any(id >= kGlassGrid)) return;
    float4 sum[3], state = params.around.Load(int4(id.xy, kCount * kGlassGrid.z + id.z, 0));
    bool waits = state.x <= 0;
    float weight = waits ? kAtFirst : state.x, young = 1 - smoothstep(kGrown.x, kGrown.y, state.x);
    for (uint k = 0; k < 3; ++k) sum[k] = params.around.Load(int4(id.xy, k * kGlassGrid.z + id.z, 0)) * weight;
    if (young > 0)
    {
        float wall = slice_of_scene(int2(id.xy)), own = min(id.z, wall);
        for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            int2 at = int2(id.xy) + int2(x, y);
            if (any(at < 0) || any(at >= int2(kGlassGrid.xy))) continue;
            float behind = slice_of_scene(at);
            for (int z = int(id.z) - 1; z <= int(id.z) + 1; ++z)
            {
                if (z < 0 || z >= int(kGlassGrid.z) || all(int3(at, z) == int3(id))) continue;
                if (z > behind ? abs(behind - own) > 1 : z > wall || own > behind) continue;
                float knows = params.around.Load(int4(at, int(kCount * kGlassGrid.z) + z, 0)).x;
                if (knows <= 0 && waits) knows = kAtFirst;
                if (knows <= 0) continue;
                knows *= young;
                for (uint k = 0; k < 3; ++k) sum[k] += params.around.Load(int4(at, int(k * kGlassGrid.z) + z, 0)) * knows;
                weight += knows;
            }
        }
    }
    for (uint k = 0; k < 3; ++k) params.grid.Store(uint3(id.xy, k * kGlassGrid.z + id.z), sum[k] / weight);
    params.grid.Store(uint3(id.xy, kCount * kGlassGrid.z + id.z), state);
}

[shader("compute")][numthreads(4, 4, 4)]
void gather_openness(uint3 id : SV_DispatchThreadID)
{
    if (any(id >= kGlassGrid)) return;
    Cell c = cell_at(id, 1);
    uint rays = c.count < kAtFirst ? kAtFirst : kRays;
    float out = 0;
    for (uint i = 0; i < rays; ++i)
    {
        uint number = params.turn * kAtFirst + i;
        float4 random = sample_4d(id.xy, 400 + id.z, number);
        Ray ray = { c.position, 0, on_sphere(random.xy), 1e6 };
        for (uint k = 0; k < kSteps; ++k)
        {
            RtHit hit = rt_closest(params.scene, ray, kRtMaskShadow);
            if (!hit.valid()) { ++out; break; }
            RtSurface s = rt_surface(params.scene, hit, ray.direction);
            float2 u = k == 0 ? random.zw : sample_2d(id.xy, 500 + id.z, number);
            float3 t, b;
            basis(s.geometric_normal, t, b);
            float r = sqrt(u.x), phi = 2 * kPi * u.y;
            ray.origin = rt_offset(s);
            ray.direction = t * (r * cos(phi)) + b * (r * sin(phi)) + s.geometric_normal * sqrt(1 - u.x);
        }
    }
    float count = min(c.count + rays, params.limit);
    float shown = c.value[0].y + (out - c.value[0].y * rays) / count;  // y: the share itself
    keep(id, float4(saturate(shown / kReachesSky), shown, 0, 0), kOpen);
    keep(id, float4(count, 0, 0, 0), kCount);
}

// What reaches the eye, times exposure, of light that the nearest surface of the layer sends to it.
float3 as_seen(float3 light, float2 at, float3 way, float along)
{
    light *= params.frame.exposure;
    if (!params.air.any()) return light;
    float reach = length(way);
    float2 uv = at / float2(params.frame.size);
    return light * (through_air(params.air, params.air_light, params.clamped, 1, uv, way.y / reach, along * reach / 1000) -
                    through_air(params.air, params.air_light, params.clamped, 0, uv, way.y / reach, along * reach / 1000));
}
void add_to_layer(uint2 pixel, float3 light)
{
    float4 layer = params.layer[pixel];
    params.layer[pixel] = float4(clamp(layer.rgb + light, -65000, 65000), layer.a);
}

static const float kMirrorKept = 16;  // pictures; waves move on
// How far apart normals may be that mirror about the same, and how much what one mirrors says of what the other does.
float leans(float alpha) { return 0.5 * alpha + 0.01; }
float alike(float3 off, float lean) { return exp2(-dot(off, off) / (lean * lean)); }
// What was mirrored there and at four places around, by waves that lean the same way. `radius`: in pixels.
Kept recall_mirror(uint2 pixel, Then t, float3 n, float alpha, float radius)
{
    Kept o = {};
    float lean = leans(alpha);
    float2 to;
    sincos(2 * kPi * sample_2d(pixel, 75, params.frame.index).x, to.y, to.x);
    for (uint i = 0; i < 5; ++i)
    {
        to = float2(-to.y, to.x);
        int2 q = int2(round(t.at + (i == 0 ? float2(0) : to * radius * (i % 2 == 0 ? 1 : 0.6))));
        if (any(q < 0) || any(q >= int2(params.frame.size)) || (i > 0 && radius < 1)) continue;
        uint2 v = params.old_mirror.Load(int3(q, 0));
        uint age = v.y >> 16;
        if (age_of(age) <= 0 || abs(distance_from(age) - t.along) > t.slack * (i == 0 ? 1 : 2)) continue;
        float w = alike(unpack_slope(v.y & 0xFFFF) - n, lean);
        o.light += unpack_light(v.x) * w;
        o.count += age_of(age) * w;
        o.weight += w;
    }
    if (o.weight > 1e-3) { o.light /= o.weight; o.count /= o.weight; }
    return o;
}

// The light that the nearest surface sends back in all directions, from the irradiance cache in the place of the grid. The cells
// of the grid are as deep as a third of their distance: far away, what lies in the shade of a bridge was lit by the open sky.
// It changes slowly over the water: there one pixel of each square of four asks, by turns, for all of them. Each thread has such a square.
// While the cells there are young every picture knows more than those before, so water averages no more than this many.
static const float kKeptYoung = 4;
[shader("compute")][numthreads(8, 8, 1)]
void light_nearest(uint3 id : SV_DispatchThreadID)
{
    uint2 turn = turn_of_four(params.frame.index);
    float3 of_square = 0;
    bool square_young = false;
    float along_square = -1;  // how far away what the square knows was asked; below 0: nothing yet
    for (uint i = 0; i < 4; ++i)
    {
        uint k = (turn.x | turn.y << 1) ^ i;
        uint2 pixel = id.xy * 2 + uint2(k & 1, k >> 1);
        if (any(pixel >= params.frame.size)) continue;
        uint4 near = params.nearest.Load(int3(pixel, 0));
        uint2 matt = params.matt.Load(int3(pixel, 0));
        bool water = near.y != 0 && (matt.x & kIsWater) != 0;
        if (!water || (matt.x & kShare) == 0)
        {
            if ((params.calm & 512) != 0) params.new_light.Store(pixel, float4(0));
            if (near.y == 0 || (matt.x & kShare) == 0) continue;
        }
        float along = asfloat(near.y);
        float2 at = params.frame.sample_point(pixel);
        float3 way = params.frame.view_direction(at);
        RtSurface s = {};
        s.position = params.frame.position(at, along);
        s.normal = s.geometric_normal = water ? unpack_slope(matt.y & 0xFFFF) : unpack_normal(matt.y);
        float3 assumed = light_around(params.around, params.clamped, at / float2(params.frame.size), along, params.range).onto(s.normal);
        float3 others = of_square;
        bool young = square_young, known = water && (params.calm & 255) != 0 && along_square > 0 && abs(along - along_square) < 0.05 * along;
        if (!known)
        {
            // Spread over the neighbours, so that the cells do not show.
            float4 u = sample_4d(pixel, 74, params.frame.index);
            known = gi_bounce_near(params.gi, params.scene, s, u.xy + u.zw - 1, assumed, others, young);
            if (water && known)
            {
                of_square = others;
                square_young = young;
                along_square = along;
            }
        }
        if (water)
        {
            Then before = {};
            Kept kept = {};
            if ((params.calm & 255) != 0 && then(params.frame, pixel, surface_motion(params.frame, pixel, s.position, matt.x, near.w), s.position, abs(dot(normalize(way), s.normal)), before)) kept = recall_light(params.old_light, params.frame.size, before);
            float count = min(kept.count + (known ? 1 : 0), young ? min(float(params.calm & 255), kKeptYoung) : float(params.calm & 255));
            if (kept.count > 0) others = known ? lerp(kept.light, others, 1 / max(count, 1)) : kept.light;
            known = known || kept.count > 0;
            params.new_light.Store(pixel, known ? keep_light(others, along, max(count, 1), sample_2d(pixel, 76, params.frame.index).x) : float4(0));
        }
        if (!known) continue;
        add_to_layer(pixel, as_seen(unpack_share(matt.x) * (others - assumed), at, way, along));
    }
}

struct LampRays : IVisibility
{
    float visible(Light light, uint number, Surface s, Path path, uint2 pixel)
    {
        float offset = 1e-3 + 2e-4 * length(s.position - params.frame.eye.xyz);
        return rt_any(params.scene, { s.position + s.normal * offset, 0, path.direction, max(path.distance - 2 * offset, 0) }) ? 0 : 1;
    }
    bool costly() { return true; }
}
// What sun and lamps send into the water changes slowly over it. Where all is lit or all in the shade, one pixel of each square of four asks
// for it again, by turns, for the next picture; see draw_glass. Where a ray finds something else than what is remembered, there is a half
// shadow or something moves: from the next picture on all four ask in every picture, and each has what the four found together, except at
// edges as narrow as the square. That a ray decides only about the pictures after it keeps the light right on average.
static const float kLitInHalf = 16, kLitLeaves = 32;  // so many pictures count there; from the first number to the second nothing new was found
groupshared float4 g_lit[64];  // of a square: what its rays found, what was remembered there, how many they are, the brightest of all
bool lit_water(uint2 pixel, out float3 old, out float count)
{
    old = 0;
    count = 0;
    if (any(pixel >= params.frame.size)) return false;
    float4 v = params.lit[pixel];
    old = v.rgb;
    count = age_of(f32tof16(v.a));
    return count >= kLitEnough && params.nearest.Load(int3(pixel, 0)).y != 0 && (params.matt.Load(int3(pixel, 0)).x & kIsWater) != 0;
}
float3 lamps_into(uint2 pixel)
{
    uint2 matt = params.matt.Load(int3(pixel, 0));
    float2 at = params.frame.sample_point(pixel);
    Surface s = {};
    s.view = -normalize(params.frame.view_direction(at));
    s.position = params.frame.position(at, asfloat(params.nearest.Load(int3(pixel, 0)).y)) - s.view * f16tof32(matt.y >> 16);
    s.normal = unpack_slope(matt.y & 0xFFFF);
    s.n_dot_v = s.roughness = s.alpha = 1;
    s.diffuse = 1;
    LampRays rays;
    float3 light = 0;
    float visible, exposure = params.frame.exposure * luminance(unpack_share(matt.x));
    for (uint k = 0; k < params.frame.light_count; ++k) light += reflect_light(params.lights[k], k, s, rays, pixel, number_by_turns(params.frame.index), exposure, false, visible);
    return light;
}
[shader("compute")][numthreads(8, 8, 1)]
void lamps_in_water(uint3 id : SV_DispatchThreadID, uint3 local : SV_GroupThreadID, uint thread : SV_GroupIndex)
{
    uint2 turn = turn_of_four(params.frame.index);
    float3 old[4], found[4], together = 0;
    float count[4], low = 1e30, high = 0, most = 0;
    bool is[4], asks[4], in_half = false, differs = false;
    for (uint k = 0; k < 4; ++k)
    {
        is[k] = lit_water(id.xy * 2 + uint2(k & 1, k >> 1), old[k], count[k]);
        found[k] = 0;
        if (!is[k]) continue;
        in_half = in_half || count[k] > kLitEnough + 0.5;
        float l = luminance(old[k]);
        low = min(low, l);
        high = max(high, l);
    }
    float4 sum = 0;
    for (uint k = 0; k < 4; ++k)
    {
        asks[k] = is[k] && (in_half || k == (turn.x | turn.y << 1));
        if (!asks[k]) continue;
        uint2 pixel = id.xy * 2 + uint2(k & 1, k >> 1);
        found[k] = lamps_into(pixel);
        together += found[k];
        float now = luminance(found[k]), before = luminance(old[k]), seen = params.frame.exposure * luminance(unpack_share(params.matt.Load(int3(pixel, 0)).x));
        differs = differs || (abs(now - before) > 0.1 * max(now, before) && abs(now - before) * seen > 1.0 / 512);
        sum += float4(now, before, 1, 0);
        most = max(most, max(now, before));
    }
    g_lit[thread] = float4(sum.xyz, most);
    GroupMemoryBarrierWithGroupSync();
    if (sum.z == 0) return;
    // Where something moves, the rays of the squares around say so together, and what is remembered goes sooner.
    float4 around = 0;
    for (int y = max(int(local.y) - 1, 0); y <= min(int(local.y) + 1, 7); ++y)
        for (int x = max(int(local.x) - 1, 0); x <= min(int(local.x) + 1, 7); ++x)
        {
            float4 v = g_lit[y * 8 + x];
            around = float4(around.xyz + v.xyz, max(around.w, v.w));
        }
    float moves = smoothstep(0.25, 0.5, abs(around.x - around.y) / max(around.z * around.w, 1e-9)) * saturate(around.z / 8 - 1);
    float narrow = smoothstep(0.15, 0.35, (high - low) / max(high, 1e-9));
    together /= sum.z;
    for (uint k = 0; k < 4; ++k)
    {
        if (!is[k] || !(asks[k] || differs)) continue;
        uint2 pixel = id.xy * 2 + uint2(k & 1, k >> 1);
        float3 light = old[k];
        float c = count[k];
        if (asks[k] && !in_half) light = lerp(light, found[k], 1 / kLitEnough);
        if (in_half)
        {
            float part = lerp(1 / clamp(c, kLitEnough, kLitInHalf), 0.5, moves);
            light = lerp(light, lerp(together, found[k], narrow), part);
            c = min(c, 1 / part);
        }
        if (differs) c = min(c, kLitInHalf - 1) + 1;
        else if (in_half) c = (count[k] < kLitInHalf ? c : count[k]) + 1;
        if (c >= kLitLeaves) c = kLitEnough;
        params.lit[pixel] = keep_light(light, asfloat(params.nearest.Load(int3(pixel, 0)).y), c + 0.01, sample_2d(pixel, 78, params.frame.index).x);
    }
}

// Puts what a ray finds in the place of what the layer took from the grid for the reflection of its nearest surface.
struct Mirror
{
    float3 share, assumed, position, n, v, r, way;
    float2 at;
    float along, alpha, blur;
    bool water;
    Then before;
    Kept kept;
    void add(uint2 pixel, float3 light) { add_to_layer(pixel, as_seen(share * (light - assumed), at, way, along)); }
    void keep(uint2 pixel, float3 light, float count)
    {
        params.new_mirror.Store(pixel, uint2(pack_light(light, sample_2d(pixel, 77, params.frame.index).x), pack_slope(n) | pack_age(along, count) << 16));
    }
}
float pixel_size() { return 2 * length(params.frame.up.xyz) / params.frame.size.y; }
// False if nothing is mirrored.
bool mirror_at(uint2 pixel, out Mirror m)
{
    m = {};
    uint4 near = params.nearest.Load(int3(pixel, 0));
    if (near.y == 0) return false;
    float4 how = unpack_mirror(near.z);
    m.share = how.rgb * (1 - smoothstep(0.4, 0.6, how.w));  // the grid is enough for rough ones
    if (all(m.share <= 0)) return false;
    uint matt = params.matt.Load(int3(pixel, 0)).x;
    m.water = (matt & kIsWater) != 0;
    m.along = asfloat(near.y);
    m.at = params.frame.sample_point(pixel);
    m.way = params.frame.view_direction(m.at);
    m.n = unpack_normal(near.x);
    m.v = -normalize(m.way);
    m.position = params.frame.position(m.at, m.along);
    m.r = reflect(-m.v, m.n);
    m.assumed = light_around(params.around, params.clamped, m.at / float2(params.frame.size), m.along, params.range).from(m.r);
    float rough = max(how.w, kMinRoughness);
    m.alpha = rough * rough;
    m.blur = m.alpha / pixel_size();  // how many pixels wide a point is mirrored, about
    if (m.water && m.blur > 1 && (params.calm & 256) == 0 && (params.calm & 255) != 0 &&
        then(params.frame, pixel, surface_motion(params.frame, pixel, m.position, matt, near.w), m.position, abs(dot(m.v, m.n)), m.before))
        m.kept = recall_mirror(pixel, m.before, m.n, m.alpha, min(0.3 * m.blur, 6));
    return true;
}
// What a ray found, and how far away.
struct Found { float3 light; float far; bool known; }
Found send_mirror_ray(uint2 pixel, Mirror m)
{
    float3 t, b;
    basis(m.n, t, b);
    uint number = params.frame.index;
    float4 u = sample_4d(pixel, 70, number);
    float3 h = sample_visible_normal(normalize(float3(dot(m.v, t), dot(m.v, b), max(dot(m.v, m.n), 1e-3))), m.alpha, sample_2d(pixel, 72, number));
    float3 d = reflect(-m.v, normalize(t * h.x + b * h.y + m.n * h.z));
    if (dot(d, m.n) <= 0) d = m.r;
    RtWetHit met = rt_closest_wet(params.scene, { m.position + m.n * (0.0005 + 0.0007 * m.along), 0, d, 1e5 }, true);
    RtHit hit = met.hit;
    Found f = { 0, hit.t > 0 ? hit.t : met.behind > 0 ? met.behind : 1e4, false };
    f.known = light_at(met, d, pixel_size() * m.along + max(hit.t, 0) * max(pixel_size(), m.alpha * 0.5), u, true, luminance(m.share) * params.frame.exposure, 0, f.light);
    return f;
}
// Adds what a ray found to what the pixel remembers.
void take_in(uint2 pixel, Mirror m, Found f)
{
    if (m.water && m.blur > 1)
    {
        float count = 1;
        if (m.kept.weight > 1e-3)
        {
            // What is mirrored moves with its image behind the surface, not with the surface: no longer than the two are close.
            float4 image = mul(float4(m.position - m.v * f.far, 1), params.frame.previous_clip_from_world);
            float apart = image.w > 1e-6 ? length((image.xy / image.w * float2(0.5, -0.5) + 0.5) * float2(params.frame.size) - 0.5 - params.frame.jitter - m.before.at) : 1e4;
            float limit = min(1 + (kMirrorKept - 1) * saturate((m.blur - 1) / 4), 1 + m.blur / max(apart, 1e-3));
            count = min(m.kept.count * min(1, m.kept.weight) + (f.known ? 1 : 0), limit);
            f.light = f.known ? lerp(m.kept.light, f.light, 1 / max(count, 1)) : m.kept.light;
            f.known = true;
        }
        if (f.known) m.keep(pixel, f.light, max(count, 1));
    }
    if (f.known) m.add(pixel, f.light);
}
[shader("compute")][numthreads(8, 8, 1)]
void mirror(uint3 id : SV_DispatchThreadID)
{
    uint2 pixel = id.xy;
    if (any(pixel >= params.frame.size)) return;
    if ((params.calm & 512) != 0) params.new_mirror.Store(pixel, uint2(0));
    Mirror m;
    if (mirror_at(pixel, m)) take_in(pixel, m, send_mirror_ray(pixel, m));
}
