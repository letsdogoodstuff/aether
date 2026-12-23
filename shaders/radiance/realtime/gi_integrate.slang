// Light at every pixel: interpolates the probes around it and evaluates their harmonics for its normal. Work: full resolution, 4
// probes of the grid and at most kTileSlots adaptive ones; for the few pixels they do not stand for, a cell of the cache.
import gi_math;
import gi_cache;
import gi;

ParameterBlock<Gi> gi;

struct Near { float3 light; float weight, away; }  // a probe that stands for the pixel

float3 irradiance_of(uint number, float basis_scaled[9])
{
    uint4 a = gi.harmonics[number * 4], b = gi.harmonics[number * 4 + 1], c = gi.harmonics[number * 4 + 2], d = gi.harmonics[number * 4 + 3];
    uint h[14] = { a.x, a.y, a.z, a.w, b.x, b.y, b.z, b.w, c.x, c.y, c.z, c.w, d.x, d.y };
    float3 e = 0;
    for (uint i = 0; i < 27; ++i) e[i % 3] += f16tof32((i & 1) != 0 ? h[i / 2] >> 16 : h[i / 2] & 0xFFFF) * basis_scaled[i / 3];
    e += float3(f16tof32(d.y >> 16), f16tof32(d.z & 0xFFFF), f16tof32(d.z >> 16));
    return max(e, 0);
}

[shader("compute")][numthreads(8, 8, 1)]
void integrate(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= gi.view.size)) return;
    float depth = gi.depth[pixel];
    if (depth <= 0) { gi.gathered_out[pixel] = 0; gi.change_out[pixel] = 0; return; }
    float along = gi.view.distance(depth);
    float3 position = gi.view.position(pixel, along), normal = unpack_normal(gi.normal[pixel].x);
    float basis_scaled[9];
    sh_basis(normal, basis_scaled);
    for (uint i = 1; i < 4; ++i) basis_scaled[i] *= 2.0 / 3;
    for (uint i = 4; i < 9; ++i) basis_scaled[i] *= 0.25;

    // Looking up from a random place nearby turns the grid's pattern into noise, which the temporal filter removes.
    float2 shift = 0;
    if ((gi.flags & 4) != 0) shift = (float2(gradient_noise(pixel, gi.frame), gradient_noise(pixel.yx + 71, gi.frame)) - 0.5) * kSpacing;
    float2 at = (float2(pixel) + shift - float2(gi.offset)) / kSpacing, corner = floor(at), f = at - corner;
    Near nears[4 + kTileSlots];
    uint found = 0;
    float3 sum = 0, any_sum = 0;
    float weight = 0, any_weight = 0, change = 0, closeness = 0;
    bool recent = (gi.flags & 32) != 0;
    for (uint i = 0; i < 4; ++i)
    {
        int2 step = int2(i & 1, i >> 1), tile = clamp(int2(corner) + step, 0, int2(gi.grid) - 1);
        uint number = tile.y * gi.grid.x + tile.x;
        Probe p = gi.probes[number];
        if (!p.valid()) continue;
        float2 w2 = lerp(1 - f, f, float2(step));
        float w = w2.x * w2.y + 0.001, same = similarity(p.position.xyz, unpack_normal(p.normal), position, normal, along);
        float3 e = irradiance_of(number, basis_scaled);
        Near one = { e, w * same, length(p.position.xyz - position) };
        nears[found++] = one;
        weight += w * same;
        closeness += w * same / p.clear;
        if (recent) change += gi.agreed[number] * (w * same);
        float near = w / (1e-3 + one.away / along);  // for pixels no probe stands for
        any_sum += e * near;
        any_weight += near;
    }
    uint2 tile = pixel / kSpacing;
    uint list = (tile.y * gi.grid.x + tile.x) * (kTileSlots + 1), count = min(gi.tiles[list], kTileSlots);
    for (uint i = 0; i < count; ++i)
    {
        uint number = gi.tiles[list + 1 + i];
        Probe p = gi.probes[number];
        float2 away = abs(float2(p.pixel & 0xFFFF, p.pixel >> 16) - float2(pixel) - shift * 0.5) / kSpacing;
        float w = saturate(1 - away.x) * saturate(1 - away.y) + 0.001, same = similarity(p.position.xyz, unpack_normal(p.normal), position, normal, along);
        float3 e = irradiance_of(number, basis_scaled);
        Near one = { e, w * same, length(p.position.xyz - position) };
        nears[found++] = one;
        weight += w * same;
        closeness += w * same / p.clear;
        if (recent) change += gi.agreed[number] * (w * same);
        float near = w / (1e-3 + one.away / along);
        any_sum += e * near;
        any_weight += near;
    }
    // Beside the sky or the image's edge there may be no probe at all. Then the wider neighbourhood is better than nothing.
    if (any_weight == 0)
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x)
            {
                int2 t = int2(tile) + int2(x, y);
                if (any(t < 0) || any(t >= int2(gi.grid))) continue;
                uint number = t.y * gi.grid.x + t.x;
                Probe p = gi.probes[number];
                if (!p.valid()) continue;
                float near = 1 / (1e-3 + length(p.position.xyz - position) / along);
                any_sum += irradiance_of(number, basis_scaled) * near;
                any_weight += near;
            }
    // Where things are near, the nearest probes count most. How near, all probes around the pixel say together: if each spoke for
    // itself, those beside a wall would count less than those far from it, and their light would be lost.
    float reach = kNearShare * weight / max(closeness, 1e-9), total = 0;
    for (uint i = 0; i < found; ++i)
    {
        float w = nears[i].weight * (0.01 + exp2(-square(nears[i].away / reach)));
        sum += nears[i].light * w;
        total += w;
    }
    // The confidence tells the temporal filter how much this frame knows about the pixel.
    float3 e = weight > 1e-3 ? sum / total : any_sum / max(any_weight, 1e-6);
    float known = weight > 1e-3 ? saturate(weight * 4) : any_weight > 0 ? 0.01 : 0;
    if (known < 1)
    {
        // Thin parts, such as a lintel far away, have no probe. The cell of their surface knows the light on them, without what
        // comes straight from the analytic lights.
        bool lit;
        uint cell = cell_at(gi.cache, gi.scene, position, normal, gi.cache.stamp_now(false), lit, normalize(gi.view.eye.xyz - position));
        if (lit)
        {
            float3 own = gi.cache.history[cell * kHistory + 1].rgb + gi.cache.history[cell * kHistory + 3].rgb;
            e = lerp(own, e, weight > 1e-3 ? known : 0);
            known = 1;
        }
    }
    change = weight > 1e-3 ? change / weight : 0;
    if (recent && gi.reset == 0)
    {
        // A change once noticed counts for some more frames. Towards its end the difference is too small to notice, but if the
        // history grew long again right then, the rest of the old light would stay for half a second.
        int2 before = int2(round(float2(pixel) + gi.motion[pixel]));
        if (all(before >= 0) && all(before < int2(gi.view.size))) change = max(change, gi.old_change[before] - 1.0 / 12);
    }
    gi.change_out[pixel] = change;
    gi.gathered_out[pixel] = float4(e, known);
}
