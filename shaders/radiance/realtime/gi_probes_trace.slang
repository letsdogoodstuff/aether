// Traces the probes' rays and notes what they hit. The light there is looked up later, once the cells they touched are lit.
// `trace_switched`, for the frames after a switch, also notes how much more the sky and surfaces that glow gave before it, see
// gi_probes_change. It is a program of its own because that costs every ray, by more than what it computes: all 64 must wait for each other.
// Work: 64 rays per probe.
import gi_math;
import gi_cache;
import gi;

ParameterBlock<Gi> gi;

groupshared float gs_gap[kRays];

void trace_map<let switched : bool>(uint group, uint t)
{
    uint at = group * kRays + t, ray = gi.rays[at];
    Hit3 hit = { kNoCell, 0, 0, kNoRay };
    float gap = 0;
    if (ray != ~0u)
    {
        Probe probe = gi.probes[group];
        uint texel = ray & 63, quarter = ray >> 7;
        // A tile's rays through one texel fill its solid angle evenly over the frames.
        uint seed = hash(group < gi.grid_count() ? group : probe.pixel, texel, quarter);
        float2 corner = float2(texel % kMap, texel / kMap);
        float size = 1;
        bool fine = (ray & 64) != 0;
        if (fine) { corner += float2(quarter & 1, quarter >> 1) * 0.5; size = 0.5; }
        // Inside its texel a ray is drawn in proportion to the cosine. The texel then holds the mean radiance weighted by the
        // cosine, and its product with the cosine's integral is right even where both vary inside the texel.
        float3 n = unpack_normal(probe.normal);
        float4 cosines;
        for (uint i = 0; i < 4; ++i) cosines[i] = max(dot(n, oct_decode((corner + float2(i & 1, i >> 1) * size) / kMap)), 0);
        float3 direction = oct_decode((corner + sample_bilinear(cosines, sobol(gi.frame, seed)) * size) / kMap);
        // A texel at the horizon reaches below it, where only the probe's own surface is. Mirrored, those rays still tell about
        // the light at the horizon. `project` counts only the part of the texel above.
        direction -= n * (2 * min(dot(direction, n), 0));
        float3 origin = leave_surface(probe.position.xyz, n, probe.position.w);
        uint glow;
        hit = trace_light(gi, origin, direction, fine ? 0.22 : 0.44, probe.aims != 0, switched, glow);
        if (switched)
        {
            float3 more = 0;
            if (hit.distance >= kFar)
            {
                uint2 place = min(uint2(oct_encode(unpack_normal(hit.albedo)) * kMap), kMap - 1);
                uint sky = kMaxGlows + place.y * kMap + place.x;
                more = unpack_rgb9e5(gi.glows[sky]) - unpack_rgb9e5(gi.glows[sky + kRays]);
            }
            else if (glow != 0 && glow != kFixedGlow)
            {
                uint material = (glow & 0xFFFF) - 1;
                more = glow_share(glow) * (unpack_rgb9e5(gi.glows[material]) - unpack_rgb9e5(pack_rgb9e5(gi.scene.materials[material].emissive.rgb)));
            }
            gap = luminance(more) * dot(cosines, 0.25) * size * size * (4.0 / kRays);
        }
    }
    gi.hits[at] = hit;
    if (!switched) return;
    gs_gap[t] = gap;
    GroupMemoryBarrierWithGroupSync();
    if (t != 0) return;
    for (uint i = 1; i < kRays; ++i) gap += gs_gap[i];
    gi.gaps[group] = gap;
}
[shader("compute")][numthreads(8, 8, 1)]
void trace(uint group : SV_GroupID, uint t : SV_GroupIndex) { trace_map<false>(group, t); }
[shader("compute")][numthreads(8, 8, 1)]
void trace_switched(uint group : SV_GroupID, uint t : SV_GroupIndex) { trace_map<true>(group, t); }
