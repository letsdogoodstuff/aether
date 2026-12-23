// Turns ray hits into the probes' radiance maps, reading the light of the cells that were hit.
import gi_math;
import gi_cache;
import gi;

ParameterBlock<Gi> gi;

groupshared float4 gs_radiance[kRays];  // w: hit distance or kNoRay
groupshared uint gs_ray[kRays];
groupshared float gs_weight[kRays];
groupshared float2 gs_clear[kRays];  // share of the ray in what the probe sees, the same by the distance

[shader("compute")][numthreads(8, 8, 1)]
void resolve(uint group : SV_GroupID, uint t : SV_GroupIndex)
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
    GroupMemoryBarrierWithGroupSync();
    if (t == 0)
    {
        for (uint i = 1; i < kRays; ++i) clear += gs_clear[i];
        gi.probes[group].clear = clear.y > 0 ? min(clear.x / clear.y, kFar) : kFar;
    }

    float3 sum = 0;
    float count = 0, nearest = kFar;
    for (uint i = 0; i < kRays; ++i)
        if (gs_ray[i] == t && gs_radiance[i].w != kNoRay)
        {
            count += gs_weight[i];
            sum += gs_radiance[i].rgb * gs_weight[i];
            nearest = min(nearest, gs_radiance[i].w);
        }
    gi.radiance[at] = pack_half4(count > 0 ? float4(sum / count, nearest) : float4(0, 0, 0, kNoRay));
}
