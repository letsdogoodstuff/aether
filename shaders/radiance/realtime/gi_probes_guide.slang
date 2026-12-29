// Decides where each probe's 64 rays go. Every texel of its direction map is rated by how much the surfaces around the probe
// reflect from there times the light that came from there in the last frame. Rays are taken from texels below the probe's
// surface, three at a time, and given to the best texel, which is then sampled in quarters. Only the surface term may take a
// ray away: light can appear anywhere. Work: one group per probe.
import gi_math;
import gi;

ParameterBlock<Gi> gi;

groupshared float4 gs_normals[16];  // w: weight
groupshared float gs_surface[kRays], gs_light[kRays], gs_rating[kRays];
groupshared uint gs_near[4];
groupshared float gs_near_weight[4];

static const float kLeast = 0.02;  // rating of any texel above the surface

[shader("compute")][numthreads(8, 8, 1)]
void guide(uint group : SV_GroupID, uint t : SV_GroupIndex)
{
    Probe probe = gi.probes[group];
    float3 n = unpack_normal(probe.normal);
    uint first_ray = group * kRays;
    if (!probe.valid())
    {
        gi.rays[first_ray + t] = ~0u;
        return;
    }

    if (t < 16)
    {
        int2 pixel = int2(probe.pixel & 0xFFFF, probe.pixel >> 16) + (int2(t % 4, t / 4) * 2 - 3) * int(gi.spacing / 4);
        float4 v = 0;
        if (all(pixel >= 0) && all(pixel < int2(gi.view.size)))
        {
            float depth = gi.depth[pixel];
            if (depth > 0)
            {
                float along = gi.view.distance(depth);
                float3 m = unpack_normal(gi.normal[pixel].x), p = gi.view.position(uint2(pixel), along);
                v = float4(m, fade(dot(p - probe.position.xyz, n), kSharedPlane * probe.position.w) * saturate(dot(m, n) * 2));
            }
        }
        gs_normals[t] = v;
    }
    // The four probes of the last frame around this point, which know the light here.
    if (t < 4)
    {
        gs_near_weight[t] = 0;
        gs_near[t] = 0;
        float3 before = gi.view.previous_pixel(probe.position.xyz);
        if (gi.reset == 0 && (gi.flags & 1) != 0 && before.z > 0)
        {
            int2 tile = int2(floor((before.xy - 0.5 - float2(gi.previous_offset)) * gi.inverse_spacing)) + int2(t & 1, t >> 1);
            if (all(tile >= 0) && all(tile < int2(gi.grid)))
            {
                uint at = tile.y * gi.grid.x + tile.x;
                Probe q = gi.previous_probes[at];
                gs_near[t] = at;
                // Points of another depth know other light. It only chooses rays: the mean does not depend on it.
                gs_near_weight[t] = q.valid() ? fade(length(q.position.xyz - probe.position.xyz), 3 * kSharedPlane * probe.position.w) : 0;
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();

    float3 d = oct_decode((float2(t % kMap, t / kMap) + 0.5) / kMap);
    // The texel is about 25 degrees wide, so directions up to that far below a surface may still count.
    float surface = saturate((dot(n, d) + 0.2) / 1.2), weight = 1, highest = -1;
    for (uint i = 0; i < 4; ++i) highest = max(highest, dot(n, oct_decode((float2(t % kMap, t / kMap) + float2(i & 1, i >> 1)) / kMap)));
    for (uint i = 0; i < 16; ++i)
    {
        surface += gs_normals[i].w * saturate((dot(gs_normals[i].xyz, d) + 0.2) / 1.2);
        weight += gs_normals[i].w;
    }
    gs_surface[t] = highest <= 0 ? 0 : max(surface / weight, kLeast);  // the probe stands for the light above its own surface
    float light = 0, light_weight = 0;
    for (uint i = 0; i < 4; ++i)
        if (gs_near_weight[i] > 0)
        {
            light += gs_near_weight[i] * luminance(unpack_half4(gi.previous_radiance[gs_near[i] * kRays + t]).rgb);
            light_weight += gs_near_weight[i];
        }
    gs_light[t] = light_weight > 0.01 ? light / light_weight : 0;
    GroupMemoryBarrierWithGroupSync();

    float mean = 0;
    for (uint i = 0; i < kRays; ++i) mean += gs_light[i] / kRays;
    // A tenth of the mean everywhere keeps looking at dark directions. Texels below the surface sort first.
    float rating = gs_surface[t] == 0 ? -1.0 : gs_surface[t] * (mean > 0 ? gs_light[t] / mean + 0.1 : 1);
    gs_rating[t] = rating;
    GroupMemoryBarrierWithGroupSync();

    uint rank = 0, below = 0;
    for (uint i = 0; i < kRays; ++i)
    {
        rank += gs_rating[i] < rating || (gs_rating[i] == rating && i < t) ? 1 : 0;
        below += gs_rating[i] < 0 ? 1 : 0;
    }
    uint moved = below / 3;
    if (rank < moved * 3) return;
    if (rank < kRays - moved) gi.rays[first_ray + rank - moved * 3] = t;
    else for (uint q = 0; q < 4; ++q) gi.rays[first_ray + kRays - moved * 4 + (rank - (kRays - moved)) * 4 + q] = t | 64 | q << 7;
}
