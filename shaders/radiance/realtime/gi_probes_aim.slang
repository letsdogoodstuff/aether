// Sends rays of each screen probe straight to emitters. A lamp's globe of 40 cm fills a hundredth of a map texel at 5 m: the
// probe's own rays find it once in dozens of frames, and the light on the ground turns into clouds. Here kAimTries points on
// emitters are picked from the scene's list, and kAimed of them kept by the light they would give (resampling, Talbot 2005). Rays found by
// chance count for the rest, see aimed_share in gi.slang: near a large panel they are the better ones.
//
// The first ray is drawn as if nothing hid a lamp. The second is drawn only among lamps that the probe's own rays saw nothing in
// front of, so a strong lamp behind a wall takes one ray at most from those that light the place. What a ray brings is divided by
// the chances of both together (balance heuristic, Veach 1997): the mean is right even where the probe's rays were wrong, and a
// lamp that was wrongly taken for hidden counts at most twice as much as it would without the second draw.
// Work: kAimTries samples and kAimed rays per probe that aims, see `worth_aiming` in gi_probes_place.
import gi_math;
import gi;
import rt_scene;
import rt_lights;
import aether.trace;

ParameterBlock<Gi> gi;

RtEmissiveSample candidate(float3 origin, uint seed, uint k)
{
    uint index = gi.frame * kAimTries + k;
    return rt_sample_emissive(gi.scene, origin, float4(sobol(index, hash(seed, 12)), sobol(index, hash(seed, 13))));
}

float share(RtEmissiveSample e) { return aimed_share(e.sample.density, abs(dot(e.normal, e.sample.direction)), e.extent / e.sample.distance); }

[shader("compute")][numthreads(64, 1, 1)]
void aim(uint i : SV_DispatchThreadID)
{
    if (i >= gi.probe_counters[kProbeAims]) return;
    uint number = gi.aiming[i];
    Probe probe = gi.probes[number];
    for (uint j = 0; j < kAimed; ++j) gi.aimed[number * kAimed + j] = 0;
    float3 n = unpack_normal(probe.normal), origin = leave_surface(probe.position.xyz, n, probe.position.w);
    uint seed = number < gi.grid_count() ? number : probe.pixel;

    float2 upto[kAimTries];  // sums of the weights: of all, of those that seem free
    float2 all = 0;
    for (uint k = 0; k < kAimTries; ++k)
    {
        RtEmissiveSample e = candidate(origin, seed, k);
        float cosine = dot(n, e.sample.direction);
        if (e.sample.density > 0 && cosine > 0)
        {
            // Surfaces around the probe face other ways too, so a flat angle does not rule a lamp out.
            float weight = luminance(e.sample.light) * share(e) * max(cosine, 0.05);
            // Where the probe's own rays met something much nearer, the lamp is probably behind it.
            uint2 texel = min(uint2(oct_encode(e.sample.direction) * kMap), kMap - 1);
            float met = unpack_half4(gi.filtered[number * kRays + texel.y * kMap + texel.x]).w;
            all += float2(weight, met >= 0 && met < 0.8 * e.sample.distance ? 0 : weight);
        }
        upto[k] = all;
    }
    if (all.x <= 0) return;

    float draw = to_unit(hash(seed, gi.frame, 14));
    for (uint j = 0; j < kAimed; ++j)
    {
        uint by = all.y > 0 ? j : 0;  // nothing seems free: both among all
        float target = frac(draw + float(j) / float(kAimed)) * all[by];
        uint k = 0;
        while (k + 1 < kAimTries && upto[k][by] <= target) ++k;
        float2 weight = upto[k] - (k > 0 ? upto[k - 1] : 0);
        if (weight[by] <= 0) continue;
        float chance = weight.x / all.x + (all.y > 0 ? weight.y / all.y : weight.x / all.x);  // of being kept, by either ray
        RtEmissiveSample e = candidate(origin, seed, k);
        float3 to = rt_offset(e.position, e.normal, e.extent) - origin;  // just before the triangle itself
        float away = length(to);
        // The lamp's own far side counts as hidden even if it casts no shadow, so the ray must see what the eye sees.
        Ray ray = { origin, 0, to / max(away, 1e-20), away };
        RtHit met = rt_closest(gi.scene, ray);
        // A closed lamp stops the rays to its own far side. That says nothing about whether the lamp is hidden, so such a ray counts
        // as not sent (its light is none). Any other obstacle is remembered, see add_aimed in gi_probes_filter.
        if (met.valid() && rt_surface(gi.scene, met, to / max(away, 1e-20)).first_emissive != kRtNone) continue;
        float3 light = e.sample.light * (share(e) / (chance * float(kAimTries)));
        if (!met.valid()) light *= rt_through_water(gi.scene, ray, false);
        float most = max(light.r, max(light.g, light.b));
        if (most > 0) gi.aimed[number * kAimed + j] = uint4(pack_rgb9e5(light / most * 100), asuint(most / 100), asuint(met.valid() ? -away : away), pack_normal(to / max(away, 1e-20)));
    }
}
