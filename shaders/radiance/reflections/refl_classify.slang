// Lists the pixels that trace a reflection ray in this frame, tile by tile, so that neighbouring rays run together, and the tiles
// that the passes after it have to visit.
import gi_math;
import refl;
import brdf;

ParameterBlock<Refl> refl;
groupshared uint gs_count;
groupshared uint gs_first;
groupshared uint gs_kinds;  // 1: some pixel wants rays, 2: some pixel does not

[shader("compute")][numthreads(1, 1, 1)]
void begin()
{
    for (uint i = 0; i < kCounters; ++i) refl.counters[i] = 0;
    refl.counters[kCountArgs + 1] = refl.counters[kCountArgs + 2] = 1;
    refl.counters[kCountRayTiles + 1] = refl.counters[kCountRayTiles + 2] = 1;
    refl.counters[kCountRoughTiles + 1] = refl.counters[kCountRoughTiles + 2] = 1;
    refl.counters[kCountOnwardArgs + 1] = refl.counters[kCountOnwardArgs + 2] = 1;
}

[shader("compute")][numthreads(8, 8, 1)]
void classify(uint2 pixel : SV_DispatchThreadID, uint index : SV_GroupIndex, uint2 tile : SV_GroupID)
{
    if (index == 0) gs_count = gs_kinds = 0;
    GroupMemoryBarrierWithGroupSync();
    float roughness = max(refl.surface[pixel].x, kMinRoughness);
    bool inside = all(pixel < refl.size);
    if (inside) refl.packed_out[pixel] = refl.depth[pixel] > 0 ? pack_near(refl.view.distance(refl.depth[pixel]), roughness, refl.normal[pixel].x) : 0;
    bool served = inside && refl.depth[pixel] > 0 && ray_share(refl, roughness) > 0, wanted = served && traces(refl, pixel, roughness);
    uint place = 0;
    if (inside) InterlockedOr(gs_kinds, served ? 1 : 2);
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
        if ((gs_kinds & 2) != 0)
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
void finish() { refl.counters[kCountArgs] = (min(refl.counters[kCountRays], refl.max_rays) + 63) / 64; }
