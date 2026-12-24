// Turns ray hits into the probes' radiance maps, reading the light of the cells that were hit. `resolve_switched`, for the frames
// after a switch, also asks what those cells held before it, see gi_probes_change.
import gi_math;
import gi_cache;
import gi;

ParameterBlock<Gi> gi;

groupshared float4 gs_radiance[kRays];  // w: hit distance or kNoRay
groupshared uint gs_ray[kRays];
groupshared float gs_weight[kRays];
groupshared float gs_gap[kRays];
groupshared float2 gs_clear[kRays];  // share of the ray in what the probe sees, the same by the distance

void resolve_map<let switched : bool>(uint group, uint t)
{
    uint at = group * kRays + t;
    Hit3 hit = gi.hits[at];
    float3 radiance = 0;
    bool known = hit.distance >= 0 && shade(gi, hit, radiance);
    // Without a lit cell only the emission is certain. Leaving the ray out is less wrong than calling it dark.
    if (hit.distance >= 0 && !known)
    {
        InterlockedAdd(gi.probe_counters[kProbeMissing], 1);
        known = hit.emitted != 0;
    }
    gs_radiance[t] = float4(radiance, known ? hit.distance : kNoRay);
    uint ray = gi.rays[at];
    gs_ray[t] = ray == ~0u ? ~0u : ray & 63;
    // The quarters of a texel count by the cosine, like the directions inside each.
    bool fine = (ray & 64) != 0;
    float2 middle = float2((ray & 63) % kMap, (ray & 63) / kMap) + (fine ? 0.25 + float2(ray >> 7 & 1, ray >> 8 & 1) * 0.5 : 0.5);
    float up = dot(unpack_normal(gi.probes[group].normal), oct_decode(middle / kMap));
    gs_weight[t] = fine ? max(up, 0.01) : 1;
    float2 clear = ray != ~0u && hit.distance >= 0 ? max(up, 0) * (fine ? 0.25 : 1) * float2(1, 1 / max(hit.distance, 1e-3)) : 0;
    gs_clear[t] = clear;
    float gap = 0;
    if (switched && known && hit.cell != kNoCell)
    {
        // A cell that was lit since the switch knows what it held before. The same ray, twice: no noise of its own.
        uint cell = hit.cell & ~kUnlit;
        uint2 held = gi.held[cell];
        float3 light;
        if (held.x >= gi.switched && gi.cache.read(cell, light))
            gap = luminance(unpack_unorm10(hit.albedo) * (unpack_rgb9e5(held.y) - light)) * max(up, 0) * (fine ? 0.25 : 1) * (4.0 / kRays);
    }
    if (switched) gs_gap[t] = gap;
    GroupMemoryBarrierWithGroupSync();
    if (t == 0)
    {
        for (uint i = 1; i < kRays; ++i) clear += gs_clear[i];
        if (switched)
        {
            for (uint i = 1; i < kRays; ++i) gap += gs_gap[i];
            gi.gaps[group] += gap;  // to that of what glows, see gi_probes_trace
        }
        gi.probes[group].clear = clear.y > 0 ? min(clear.x / clear.y, kFar) : kFar;
    }

    float3 sum = 0;
    float count = 0, sky = 0, nearest = kFar;
    for (uint i = 0; i < kRays; ++i)
        if (gs_ray[i] == t && gs_radiance[i].w != kNoRay)
        {
            count += gs_weight[i];
            sky += gs_radiance[i].w >= kFar ? gs_weight[i] : 0;
            sum += gs_radiance[i].rgb * gs_weight[i];
            nearest = min(nearest, gs_radiance[i].w);
        }
    uint2 texel = pack_half4(count > 0 ? float4(sum / count, nearest) : float4(0, 0, 0, kNoRay));
    gi.radiance[at] = gi.scene.sky_diffuse != 1 && count > 0 ? with_sky(texel, sky / count, to_unit(hash(group, t, gi.frame))) : texel;
}
[shader("compute")][numthreads(8, 8, 1)]
void resolve(uint group : SV_GroupID, uint t : SV_GroupIndex) { resolve_map<false>(group, t); }
[shader("compute")][numthreads(8, 8, 1)]
void resolve_switched(uint group : SV_GroupID, uint t : SV_GroupIndex) { resolve_map<true>(group, t); }
