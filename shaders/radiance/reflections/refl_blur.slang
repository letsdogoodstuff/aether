// Softens the map of each screen probe a little for the lookups of rough surfaces; see gather_probes. Work: per probe 64 x 9
// products.
import gi_math;
import gi_lookup;
import rt_scene;
import refl;

ParameterBlock<Refl> refl;
groupshared float4 gs_map[kMapTexels];

float2 centre(uint texel) { return (float2(texel % kMapSide, texel / kMapSide) + 0.5) / kMapSide; }

// Once: for each texel of a blurred map the texels around it and their weights. All texels cover the same solid angle.
[shader("compute")][numthreads(64, 1, 1)]
void weigh(uint to : SV_DispatchThreadID)
{
    float3 axis = oct_decode(centre(to));
    float last = 2;  // cosine of the texel found before
    uint before = ~0u;
    for (uint k = 0; k < kTaps; ++k)
    {
        // The nearest one that is farther than the one before; the number decides between equals.
        float best = -2;
        uint found = 0;
        for (uint i = 0; i < kMapTexels; ++i)
        {
            float cosine = dot(axis, oct_decode(centre(i)));
            bool later = cosine < last || (cosine == last && i > before);
            if (later && cosine > best) { best = cosine; found = i; }
        }
        last = best;
        before = found;
        refl.kernel[to * kTaps + k] = found | f32tof16(exp(-0.5 * square(acos(clamp(best, -1.0, 1.0)) / kBlur))) << 16;
    }
}

[shader("compute")][numthreads(64, 1, 1)]
void blur(uint probe : SV_GroupID, uint texel : SV_GroupIndex)
{
    float sky;
    float4 seen = gi_probe_radiance(refl.gi, probe, oct_decode(centre(texel)), sky);
    // The probes hold the sky as matte surfaces take it (rt_sky_diffuse), and a reflection shows all of it. What is missing is added by the share
    // of the sky in the texel, in another direction every frame. Dividing would also raise the light of what stands before it.
    if (refl.scene.sky_diffuse != 1 && sky > 0)
    {
        float3 there = oct_decode((float2(texel % kMapSide, texel / kMapSide) + points(refl.frame, hash(probe, texel, 14))) / kMapSide);
        seen.rgb = max(seen.rgb + (1 - refl.scene.sky_diffuse) * sky * rt_sky(refl.scene, gi_probe_ray(refl.gi, probe, there)), 0);
    }
    gs_map[texel] = seen;
    GroupMemoryBarrierWithGroupSync();
    float4 sum = 0;
    float weight = 0;
    for (uint k = 0; k < kTaps; ++k)
    {
        uint tap = refl.kernel[texel * kTaps + k];
        float4 v = gs_map[tap & 0xFFFF];
        if (v.w < 0) continue;  // the probe did not look there, below its horizon
        float w = f16tof32(tap >> 16);
        sum += float4(v.rgb, 1 / max(v.w, 0.01)) * w;
        weight += w;
    }
    refl.blurred[probe * kMapTexels + texel] = pack_half4(weight > 0 ? sum / weight : float4(0, 0, 0, -1));
}
