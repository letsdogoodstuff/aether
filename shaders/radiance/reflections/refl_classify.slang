// Lists the pixels that trace a reflection ray in this frame, tile by tile, so that neighbouring rays run together, and the tiles
// that the passes after it have to visit.
import gi_math;
import refl;
import brdf;

ParameterBlock<Refl> refl;
groupshared uint gs_count;
groupshared uint gs_first;
groupshared uint gs_kinds;  // of its pixels, 1: served by rays, 2: rough metal, 4: sky, 8: other rough surfaces

[shader("compute")][numthreads(1, 1, 1)]
void begin()
{
    for (uint i = 0; i < kCounters; ++i) refl.counters[i] = 0;
    refl.counters[kCountArgs + 1] = refl.counters[kCountArgs + 2] = 1;
    refl.counters[kCountRayTiles + 1] = refl.counters[kCountRayTiles + 2] = 1;
    refl.counters[kCountRoughTiles + 1] = refl.counters[kCountRoughTiles + 2] = 1;
    refl.counters[kCountOnwardArgs + 1] = refl.counters[kCountOnwardArgs + 2] = 1;
    refl.counters[kCountSoftTiles + 1] = refl.counters[kCountSoftTiles + 2] = 1;
}

[shader("compute")][numthreads(8, 8, 1)]
void classify(uint2 pixel : SV_DispatchThreadID, uint index : SV_GroupIndex, uint2 tile : SV_GroupID)
{
    if (index == 0) gs_count = gs_kinds = 0;
    GroupMemoryBarrierWithGroupSync();
    bool inside = all(pixel < refl.size);
    float2 rm = inside ? refl.surface[pixel].xy : 0;
    float depth = inside ? refl.depth[pixel] : 0, roughness = max(rm.x, kMinRoughness);
    if (inside) refl.packed_out[pixel] = depth > 0 ? pack_near(refl.view.distance(depth), roughness, refl.normal[pixel].x) : 0;
    bool served = inside && depth > 0 && ray_share(refl, roughness) > 0, wanted = served && traces(refl, pixel, roughness);
    uint place = 0;
    if (inside) InterlockedOr(gs_kinds, served ? 1 : depth <= 0 ? 4 : rm.y > 0.05 ? 2 : 8);
    if (wanted) InterlockedAdd(gs_count, 1, place);
    GroupMemoryBarrierWithGroupSync();
    if (index == 0)
    {
        uint first = 0;
        if (gs_count > 0) InterlockedAdd(refl.counters[kCountRays], gs_count, first);
        gs_first = first;
        uint at;
        if ((gs_kinds & 1) != 0)
        {
            InterlockedAdd(refl.counters[kCountRayTiles], 1, at);
            refl.tiles[at] = tile.x | tile.y << 16;
        }
        uint place_of_tile = tile.y * ((refl.size.x + 7) / 8) + tile.x, kind = gs_kinds == 4 ? kTileSky : (gs_kinds & 3) == 0 ? kTileSoft : kTileMixed;
        bool cleared = kind == kTileSky && refl.reset == 0 && refl.old_kinds[place_of_tile] == kTileSky;  // still, from before
        refl.kinds[place_of_tile] = kind;
        if (kind == kTileSoft)
        {
            InterlockedAdd(refl.counters[kCountSoftTiles + 3], 1, at);
            refl.tiles[refl.tile_count * 2 + at] = tile.x | tile.y << 16;
        }
        else if ((gs_kinds & ~1u) != 0 && !cleared)
        {
            InterlockedAdd(refl.counters[kCountRoughTiles], 1, at);
            refl.tiles[refl.tile_count + at] = tile.x | tile.y << 16;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (wanted && gs_first + place < refl.max_rays) refl.rays[gs_first + place] = pixel.x | pixel.y << 16;
}

// Once: the table of shaders/brdf_table.slang.
[shader("compute")][numthreads(8, 8, 1)]
void tabulate(uint2 id : SV_DispatchThreadID)
{
    float n_dot_v = max(id.x / float(kTableSize - 1), 1e-3), roughness = max(id.y / float(kTableSize - 1), kMinRoughness);
    float alpha = roughness * roughness, alpha2 = alpha * alpha;
    float3 v = float3(sqrt(1 - n_dot_v * n_dot_v), 0, n_dot_v);
    static const uint kCount = 2048;
    float2 sum = 0;
    for (uint i = 0; i < kCount; ++i)
    {
        float3 h = sample_visible_normal(v, alpha, r2(i)), l = reflect(-v, h);
        if (l.z <= 0) continue;
        float g2_g1 = 4 * n_dot_v * l.z * smith_v(n_dot_v, l.z, alpha2) / smith_g1(n_dot_v, alpha2);
        float x = 1 - saturate(dot(v, h)), f = x * x * x * x * x;
        sum += float2(1 - f, f) * g2_g1;
    }
    refl.table_out[id] = sum / kCount;
}

[shader("compute")][numthreads(1, 1, 1)]
void finish()
{
    refl.counters[kCountArgs] = (min(refl.counters[kCountRays], refl.max_rays) + 63) / 64;
    refl.counters[kCountSoftTiles] = (refl.counters[kCountSoftTiles + 3] + 1) / 2;
}
