// Traces the probes' rays and notes what they hit. The light there is looked up later, once the cells they touched are lit.
// Work: 64 rays per probe.
import gi_math;
import gi_cache;
import gi;

ParameterBlock<Gi> gi;

[shader("compute")][numthreads(8, 8, 1)]
void trace(uint group : SV_GroupID, uint t : SV_GroupIndex)
{
    uint at = group * kRays + t, ray = gi.rays[at];
    Hit3 hit = { kNoCell, 0, 0, kNoRay };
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
        hit = trace_light(gi, origin, direction, fine ? 0.22 : 0.44, true);
    }
    gi.hits[at] = hit;
}
