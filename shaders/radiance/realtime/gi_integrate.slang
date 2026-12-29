// Light at every pixel: interpolates the probes around it and evaluates their harmonics for its normal. Work: full resolution, 4
// probes of the grid and at most kTileSlots adaptive ones; for the few pixels they do not stand for, a cell of the cache.
import gi_math;
import gi_cache;
import gi;

ParameterBlock<Gi> gi;

float3 irradiance_of(uint number, float basis_scaled[9])
{
    uint4 a = gi.harmonics[number * 4], b = gi.harmonics[number * 4 + 1], c = gi.harmonics[number * 4 + 2], d = gi.harmonics[number * 4 + 3];
    uint h[14] = { a.x, a.y, a.z, a.w, b.x, b.y, b.z, b.w, c.x, c.y, c.z, c.w, d.x, d.y };
    float3 e = 0;
    for (uint i = 0; i < 27; ++i) e[i % 3] += f16tof32((i & 1) != 0 ? h[i / 2] >> 16 : h[i / 2] & 0xFFFF) * basis_scaled[i / 3];
    e += float3(f16tof32(d.y >> 16), f16tof32(d.z & 0xFFFF), f16tof32(d.z >> 16));
    return max(e, 0);
}

// How far a probe stands for the pixel, before that is weighed by `nearness`: its share in the interpolation, times how well it fits.
float weight_of(Probe p, float share, float3 position, float3 normal, float along)
{
    return share * stands_for(p, position, normal, along);
}
float slot_share(Probe p, uint2 pixel, float2 shift)
{
    float2 away = abs(float2(p.pixel & 0xFFFF, p.pixel >> 16) - float2(pixel) - shift * 0.5) * gi.inverse_spacing;
    return saturate(1 - away.x) * saturate(1 - away.y) + 0.001;
}
float nearness(float away, float reach) { return 0.01 + exp2(-square(away / reach)); }

void integrate_pixel<let switched : bool>(uint2 pixel)
{
    if (any(pixel >= gi.view.size)) return;
    float depth = gi.depth[pixel];
    if (depth <= 0)
    {
        gi.gathered_out[pixel] = 0;
        if (switched) gi.change_out[pixel] = 0;
        return;
    }
    float along = gi.view.distance(depth);
    float3 position = gi.view.position(pixel, along), normal = unpack_normal(gi.normal[pixel].x);
    float basis_scaled[9];
    sh_basis(normal, basis_scaled);
    for (uint i = 1; i < 4; ++i) basis_scaled[i] *= 2.0 / 3;
    for (uint i = 4; i < 9; ++i) basis_scaled[i] *= 0.25;

    // Looking up from a random place nearby turns the grid's pattern into noise, which the temporal filter removes.
    // Keep the original eight-pixel radius even on the wider grid so thin edges do not borrow light from farther away.
    float2 shift = 0;
    if ((gi.flags & 4) != 0) shift = (float2(gradient_noise(pixel, gi.frame), gradient_noise(pixel.yx + 71, gi.frame)) - 0.5) * kSpacing;
    float2 at = (float2(pixel) + shift - float2(gi.offset)) * gi.inverse_spacing, corner = floor(at), f = at - corner;
    float4 shares = float4((1 - f.x) * (1 - f.y), f.x * (1 - f.y), (1 - f.x) * f.y, f.x * f.y) + 0.001;
    uint2 tile = probe_tile(pixel, gi.spacing);
    uint list = (tile.y * gi.grid.x + tile.x) * (kTileSlots + 1), count = min(gi.tiles[list], kTileSlots);

    // First how far each probe stands for the pixel. Their light is read afterwards, and only of those that do: that is the larger part.
    float4 weights = 0, aways = 0;  // of the 4 of the grid. Those of the tile are looked at twice instead of being kept in an array
    uint4 numbers = 0;
    float weight = 0, change = 0, closeness = 0;
    float level = 0;       // of the water that parts one of them from the pixel,
    bool parted = false;   // if any does
    for (uint i = 0; i < 4; ++i)
    {
        int2 t = clamp(int2(corner) + int2(i & 1, i >> 1), 0, int2(gi.grid) - 1);
        uint number = t.y * gi.grid.x + t.x;
        Probe p = gi.probes[number];
        numbers[i] = number;
        if (!p.valid()) continue;
        float w = weight_of(p, shares[i], position, normal, along);
        if (p.parted(position)) { parted = true; level = p.level(); }
        weights[i] = w;
        aways[i] = length(p.position.xyz - position);
        weight += w;
        closeness += w / p.clear;
        if (switched) change += gi.agreed[number] * w;
    }
    for (uint i = 0; i < count; ++i)
    {
        uint number = gi.tiles[list + 1 + i];
        Probe p = gi.probes[number];
        float w = weight_of(p, slot_share(p, pixel, shift), position, normal, along);
        if (p.parted(position)) { parted = true; level = p.level(); }
        weight += w;
        closeness += w / p.clear;
        if (switched) change += gi.agreed[number] * w;
    }
    float3 e = 0;
    float total = 0, known = 0;  // the confidence tells the temporal filter how much this frame knows about the pixel
    if (weight > 1e-3)
    {
        // Where things are near, the nearest probes count most. How near, all probes around the pixel say together: if each spoke for
        // itself, those beside a wall would count less than those far from it, and their light would be lost.
        float reach = kNearShare * weight / max(closeness, 1e-9), least = 1e-5 * weight;
        for (uint i = 0; i < 4; ++i)
        {
            if (weights[i] <= least) continue;
            float w = weights[i] * nearness(aways[i], reach);
            e += irradiance_of(numbers[i], basis_scaled) * w;
            total += w;
        }
        for (uint i = 0; i < count; ++i)
        {
            uint number = gi.tiles[list + 1 + i];
            Probe p = gi.probes[number];
            float w = weight_of(p, slot_share(p, pixel, shift), position, normal, along);
            if (w <= least) continue;
            w *= nearness(length(p.position.xyz - position), reach);
            e += irradiance_of(number, basis_scaled) * w;
            total += w;
        }
        known = saturate(weight * 4);
    }
    else
    {
        // No probe stands for this pixel. The light of those around it is better than none.
        for (uint i = 0; i < 4 + count; ++i)
        {
            uint number = i < 4 ? numbers[i] : gi.tiles[list + 1 + i - 4];
            Probe p = gi.probes[number];
            if (!p.valid() || p.parted(position)) continue;
            float w = (i < 4 ? shares[i] : slot_share(p, pixel, shift)) / (1e-3 + length(p.position.xyz - position) / along);
            e += irradiance_of(number, basis_scaled) * w;
            total += w;
        }
        // Beside the sky or the image's edge there may be no probe at all. Then the wider neighbourhood is better than nothing.
        if (total == 0)
            for (int i = 0; i < 9; ++i)
            {
                int2 t = int2(tile) + int2(i % 3, i / 3) - 1;
                if (any(t < 0) || any(t >= int2(gi.grid))) continue;
                uint number = t.y * gi.grid.x + t.x;
                Probe p = gi.probes[number];
                if (!p.valid() || p.parted(position)) continue;
                float w = 1 / (1e-3 + length(p.position.xyz - position) / along);
                e += irradiance_of(number, basis_scaled) * w;
                total += w;
            }
        known = total > 0 ? 0.01 : 0;
    }
    e /= max(total, 1e-9);
    if (known < 1)
    {
        // Thin parts, such as a lintel far away, have no probe. The cell of their surface knows the light on them, without what
        // comes straight from the analytic lights.
        bool lit;
        uint cell = cell_at(gi.cache, gi.scene, position, normal, gi.cache.stamp_now(false), lit, normalize(gi.view.eye.xyz - position));
        // Its light may be that below the surface. Then the pixel keeps the little it has, and in other frames other probes stand for it.
        if (lit && parted && known > 0 && (gi.cache.point_of(cell, 0).y > level) != (position.y > level)) lit = false;
        if (lit)
        {
            float3 own = gi.cache.history[cell * kHistory + 1].rgb + gi.cache.history[cell * kHistory + 3].rgb;
            e = lerp(own, e, weight > 1e-3 ? known : 0);
            known = 1;
        }
    }
    gi.gathered_out[pixel] = float4(e, known);
    if (!switched) return;
    change = weight > 1e-3 ? change / weight : 0;
    if ((gi.flags & 128) != 0)
    {
        // A change once noticed counts for some more frames. Towards its end the difference is too small to notice, but if the
        // history grew long again right then, the rest of the old light would stay for half a second.
        int2 before = int2(round(float2(pixel) + gi.motion[pixel]));
        if (all(before >= 0) && all(before < int2(gi.view.size))) change = max(change, gi.old_change[before] - 1.0 / 12);
    }
    gi.change_out[pixel] = change;
}
[shader("compute")][numthreads(8, 8, 1)]
void integrate(uint2 pixel : SV_DispatchThreadID) { integrate_pixel<false>(pixel); }
// For the frames after a switch: also how far the light has changed here.
[shader("compute")][numthreads(8, 8, 1)]
void integrate_switched(uint2 pixel : SV_DispatchThreadID) { integrate_pixel<true>(pixel); }
