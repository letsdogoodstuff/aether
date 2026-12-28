// The reflection of soft tiles: rough surfaces that are no metals, and perhaps sky between them. They reflect about 4% of the light, and
// that evenly. So one pixel of 2x2, taking turns, reads the screen probes for all that show the same surface, and the average over
// frames is kept for the four together. The others only take it over, which is most of the work saved: here reading and writing
// pixels costs as much as the lookups.
import gi_math;
import refl;

ParameterBlock<Refl> refl;

Pixel pixel_of(Near n, uint2 at)
{
    Pixel p = {};
    float3 across = refl.view.across(float2(at) + 0.5 + refl.jitter, refl.size);
    p.along = n.along;
    p.position = refl.view.eye.xyz + across * n.along;
    p.view = -normalize(across);
    p.normal = n.normal;
    p.roughness = n.roughness;
    p.alpha = n.roughness * n.roughness;
    p.n_dot_v = clamp(dot(p.normal, p.view), 1e-3, 1);
    p.f0 = 0.04;
    return p;
}

// The average so far at a place among the quads, from those that showed the same surface. No frames in it: there is none.
float4 remembered(float2 at, Pixel p, float expected, float apart)
{
    float4 old = 0;
    float2 corner = floor(at), f = at - corner;
    float weight = 0;
    for (uint i = 0; i < 4; ++i)
    {
        int2 step = int2(i & 1, i >> 1), q = int2(corner) + step;
        float2 w2 = lerp(1 - f, f, float2(step));
        float w = w2.x * w2.y;
        if (w < 1e-3 || any(q < 0) || any(q * 2 + 1 >= int2(refl.size))) continue;
        uint2 shown = uint2(q) * 2 + quad_pixel(q, refl.frame - 1);  // the pixel that worked for these four
        Near was = Near(refl.old_packed[shown]);
        if (was.along <= 0 || abs(was.along - expected) > apart || dot(was.normal, p.normal) < 0.8) continue;
        old += (was_soft(refl, shown) ? refl.soft[q] : refl.history[shown]) * w;
        weight += w;
    }
    return weight > 0.01 ? old / weight : 0;
}

// What this frame says about a pixel, and what was known before.
struct Seen
{
    Gathered now;
    float4 old;  // radiance, frames in it
}
Seen see(uint2 pixel, uint2 quad, Pixel p)
{
    // The 16 quads of a tile share one sequence, so that their directions together cover the lobe evenly: drawn one by one, the mean
    // over a tile would be as noisy as 16 samples are, where 64 pixels had one each. Each quad has every place in turn.
    Seen o;
    uint2 local = quad & 3, tile = quad >> 2;
    uint place = ((local.x & 1) | (local.y & 1) << 1 | (local.x & 2) << 1 | (local.y & 2) << 2) + refl.frame & 15, seed = hash(tile.x, tile.y);
    float2 at = frac(float2(to_unit(hash(seed, refl.frame, 6)), to_unit(hash(seed, refl.frame, 8))) + float2(place, reversebits(place) >> 28) / 16.0);
    o.now = gather_probes(refl, pixel, p, refl.probe_samples * 2, refl.frame * 16 + place, seed, at, true);
    o.old = 0;
    if (refl.reset == 0 && (refl.flags & kUseTemporal) != 0)
    {
        float2 before = float2(pixel) + 0.5 + refl.jitter + refl.motion[pixel];
        float expected = surface_depth(refl, p, refl.previous.pixel(p.position, refl.size), before);
        o.old = remembered(float2(quad) + refl.motion[pixel] * 0.5, p, expected, 0.03 * expected / max(0.1, p.n_dot_v));
    }
    return o;
}
float4 average(Seen s, bool changed)
{
    if (!s.now.found) return s.old;
    float count = min((changed ? min(s.old.w, refl.relit != 0 ? 1 : 3) : s.old.w) + 1, refl.max_history);
    return float4(lerp(s.old.rgb, s.now.light, 1 / count), count);
}

// Two tiles per group, a thread for each 2x2: with one tile half of the lanes that run together would be idle.
groupshared float4 gs_change[32];  // how much brighter it is now than before, its square, the brighter of both; whether that is known
groupshared float4 gs_light[32];   // the new average, w: whether there is one
groupshared float3 gs_position[32];
groupshared float3 gs_normal[32];

[shader("compute")][numthreads(32, 1, 1)]
void soft(uint group : SV_GroupID, uint local : SV_GroupThreadID)
{
    uint number = group * 2 + local / 16, own = local & 15, first = local & 16;
    bool runs = number < refl.counters[kCountSoftTiles + 3];
    uint2 quad = runs ? tile_corner(refl.tiles[refl.tile_count * 2 + number]) / 2 + uint2(own & 3, own >> 2) : uint2(0), turn = quad_pixel(quad, refl.frame);
    // The pixel whose turn it is, or the next one that shows a surface.
    Pixel one = {};
    Seen seen = {};
    uint shows = 4, one_normal = 0;
    for (uint i = 0; runs && i < 4 && shows == 4; ++i)
    {
        uint2 pixel = quad * 2 + (turn ^ uint2(i & 1, i >> 1));
        if (any(pixel >= refl.size)) continue;
        Near n = Near(refl.packed[pixel]);
        if (n.along <= 0) continue;
        shows = i;
        one = pixel_of(n, pixel);
        one_normal = refl.packed[pixel].y;
        seen = see(pixel, quad, one);
    }
    float now = luminance(seen.now.light), before = luminance(seen.old.rgb), off = now - before;
    bool known = shows < 4 && seen.now.found && seen.old.w >= 1;
    gs_change[local] = known ? float4(off, off * off, max(now, before), 1) : 0;
    GroupMemoryBarrierWithGroupSync();

    // Whether the light changed, as all quads of the tile say together: by more than their differences scatter. One alone is too noisy
    // for that, and to pull it towards such noise would lose light. Where nothing changed in the scene, nothing has to be noticed.
    bool changed = false;
    if ((refl.flags & kUnsettled) != 0)
    {
        float4 all = 0;
        for (uint i = 0; i < 16; ++i) all += gs_change[first + i];
        if (all.w >= 4)
        {
            float mean = all.x / all.w, error = sqrt(max(all.y / all.w - mean * mean, 0) / (all.w - 1));
            changed = abs(mean) > 3 * error + 0.05 * all.z / all.w;
        }
    }
    float4 light = shows < 4 ? average(seen, changed) : 0;
    gs_light[local] = float4(light.rgb, shows < 4 && light.w > 0 ? 1 : 0);
    gs_position[local] = one.position;
    gs_normal[local] = one.normal;
    GroupMemoryBarrierWithGroupSync();

    if (!runs) return;
    refl.soft_out[quad] = float4(round_to_half(light.rgb, to_unit(hash(quad.x, quad.y, refl.frame))), light.w);
    // Only for what is shown: a little of the four neighbours in the tile. In the average itself it would blur more with every frame.
    float3 shown = light.rgb * 8;
    float weight = 8;
    for (uint i = 0; shows < 4 && i < 4; ++i)
    {
        int step = int(i & 1) * 2 - 1;
        int2 q = int2(own & 3, own >> 2) + (i < 2 ? int2(step, 0) : int2(0, step));
        if (any(q < 0) || any(q > 3)) continue;
        uint other = first + q.x + q.y * 4;
        if (gs_light[other].w == 0 || abs(dot(gs_position[other] - one.position, one.normal)) > 0.01 * one.along || dot(gs_normal[other], one.normal) < 0.95) continue;
        shown += gs_light[other].rgb;
        weight += 1;
    }
    shown /= weight;
    for (uint i = 0; i < 4; ++i)
    {
        uint2 pixel = quad * 2 + (turn ^ uint2(i & 1, i >> 1));
        if (any(pixel >= refl.size)) continue;
        uint2 packed = refl.packed[pixel];
        Near n = Near(packed);
        if (n.along <= 0) { refl.result_out[pixel] = 0; continue; }
        float3 to = refl.view.eye.xyz + refl.view.across(float2(pixel) + 0.5 + refl.jitter, refl.size) * n.along - one.position;
        bool alike = abs(n.roughness - one.roughness) < 0.1 && abs(dot(to, one.normal)) < 0.01 * one.along && (packed.y == one_normal || dot(n.normal, one.normal) > 0.9);
        // On an edge the others look for themselves. Their average is what the quads around keep of the same surface.
        refl.result_out[pixel] = float4(alike ? shown : average(see(pixel, quad, pixel_of(n, pixel)), changed).rgb, 1);
    }
}
