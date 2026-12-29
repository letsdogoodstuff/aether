// Shows any buffer of the GI passes as an image. `shown` counts as RealtimeView in realtime.h; `scale` multiplies radiance.
import gi_math;
import gi_cache;
import gi;

ParameterBlock<Gi> gi;

float3 heat(float v)  // blue, green, yellow, red
{
    v = saturate(v) * 3;
    return saturate(float3(v - 1, v < 2 ? v : 3 - v, 1 - v));
}
float3 random_color(uint v) { v = hash(v); return float3(v & 255, v >> 8 & 255, v >> 16 & 255) / 255.0; }

[shader("compute")][numthreads(8, 8, 1)]
void show(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= gi.view.size)) return;
    float depth = gi.depth[pixel], along = gi.view.distance(depth);
    float3 position = gi.view.position(pixel, along), normal = unpack_normal(gi.normal[pixel].x);
    uint2 tile = probe_tile(pixel, gi.spacing);
    uint number = min(tile.y, gi.grid.y - 1) * gi.grid.x + tile.x;
    // Keep the 8x8 direction map inside the probe, including partial tiles at the image edges.
    uint2 local = pixel - tile * gi.spacing;
    uint2 map_uv = gi.spacing == kWideSpacing ? local / (kWideSpacing / kMap) : local / (kSpacing / kMap);
    uint texel = map_uv.y * kMap + map_uv.x;
    float3 color = 0;
    switch (gi.shown)
    {
    case 1: color = gi.history[pixel].rgb * gi.scale; break;
    case 2: color = gi.gathered[pixel].rgb * gi.scale; break;
    case 3: color = heat(gi.history[pixel].w / gi.max_history); break;
    case 4: color = depth <= 0 ? 0 : frac(along); break;
    case 5: color = depth <= 0 ? 0 : normal * 0.5 + 0.5; break;
    case 6: color = gi.albedo[pixel].rgb; break;
    case 7: color = unpack_half4(gi.radiance[number * kRays + texel]).rgb * gi.scale; break;
    case 8: color = unpack_half4(gi.filtered[number * kRays + texel]).rgb * gi.scale; break;
    case 9:  // hit distance; magenta: no ray
    {
        float t = unpack_half4(gi.radiance[number * kRays + texel]).w;
        color = t < 0 ? float3(1, 0, 1) : heat(log2(1 + t) / 5);
        break;
    }
    case 10:  // rays per texel
    {
        uint n = 0;
        for (uint i = 0; i < kRays; ++i) if ((gi.rays[number * kRays + i] & 63) == texel) ++n;
        color = heat(n / 4.0);
        break;
    }
    case 11:  // the grid's probes white, adaptive ones red
    {
        color = depth <= 0 ? 0 : (normal * 0.5 + 0.5) * 0.4;
        Probe p = gi.probes[number];
        if (p.valid() && all(abs(int2(p.pixel & 0xFFFF, p.pixel >> 16) - int2(pixel)) <= 1)) color = 1;
        uint count = min(gi.tiles[number * (kTileSlots + 1)], kTileSlots);
        for (uint i = 0; i < count; ++i)
        {
            Probe a = gi.probes[gi.tiles[number * (kTileSlots + 1) + 1 + i]];
            if (all(abs(int2(a.pixel & 0xFFFF, a.pixel >> 16) - int2(pixel)) <= 1)) color = float3(1, 0.1, 0);
        }
        break;
    }
    case 12: case 13: case 14: case 15:  // the cache at the visible surface: light, cells, updates, split levels
    {
        if (depth <= 0) break;
        uint cell = gi.cache.locate(position, normal, false);
        if (cell == kNoCell) { color = float3(0.2, 0, 0.2); break; }
        float3 e;
        bool lit = gi.cache.read(cell, e);
        if (gi.shown == 12) color = lit ? e * gi.scale : float3(1, 0, 1);
        else if (gi.shown == 13) color = random_color(cell);
        else if (gi.shown == 14) color = heat(gi.cache.history[cell * kHistory + 1].w / 64);
        else color = heat(Cache.level_of(gi.cache.keys[cell]) / 6.0);
        break;
    }
    case 16: if ((gi.flags & 32) != 0) color = heat(gi.change[pixel]) * saturate(gi.change[pixel] * 100); break;
    }
    gi.view_out[pixel] = float4(color, 1);
}
