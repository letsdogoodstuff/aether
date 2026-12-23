// Shares radiance between neighbouring probes, texel by texel: a 3x3 filter here does what 48x48 pixels would do later. A
// neighbour counts if the point it hit lies in nearly the same direction from here. Its hit is first moved as near as our own,
// so that light found far away does not cover an occluder close to us. Work: 8 neighbours for 64 texels per probe.
import gi_math;
import gi;

ParameterBlock<Gi> gi;

[shader("compute")][numthreads(8, 8, 1)]
void filter(uint group : SV_GroupID, uint t : SV_GroupIndex)
{
    Probe probe = gi.probes[group];
    uint at = group * kRays + t;
    float4 own = unpack_half4(gi.radiance[at]);
    if (!probe.valid() || (gi.flags & 2) == 0) { gi.filtered[at] = gi.radiance[at]; return; }
    bool grid = group < gi.grid_count();
    uint2 pixel = uint2(probe.pixel & 0xFFFF, probe.pixel >> 16);
    int2 tile = grid ? int2(group % gi.grid.x, group / gi.grid.x) : int2(pixel / kSpacing);
    float3 n = unpack_normal(probe.normal), d = oct_decode((float2(t % kMap, t / kMap) + 0.5) / kMap);
    float3 sum = own.w >= 0 ? own.rgb : 0;
    float weight = own.w != kNoRay ? 1 : 0, distance = own.w;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            int2 other = tile + int2(x, y);
            if ((grid && x == 0 && y == 0) || any(other < 0) || any(other >= int2(gi.grid))) continue;
            uint number = other.y * gi.grid.x + other.x;
            Probe q = gi.probes[number];
            if (!q.valid()) continue;
            float4 v = unpack_half4(gi.radiance[number * kRays + t]);
            if (v.w == kNoRay) continue;
            // Two probes may be far apart on one wall, so only the distance from our plane counts.
            float off = abs(dot(q.position.xyz - probe.position.xyz, n)) / (0.05 * probe.position.w);
            float facing = dot(unpack_normal(q.normal), n);
            float reach = own.w >= 0 ? min(v.w, own.w) : v.w;
            float3 seen = q.position.xyz + d * reach - probe.position.xyz;
            float turn = acos(clamp(dot(seen, d) / max(length(seen), 1e-6), -1, 1));
            float w = exp2(-off * off) * saturate(1 - turn / 0.2) * saturate(facing * 2);
            sum += v.rgb * w;
            weight += w;
            if (own.w < 0 && w > 0) distance = distance < 0 ? v.w : min(distance, v.w);
        }
    gi.filtered[at] = pack_half4(weight > 1e-4 ? float4(sum / weight, distance) : float4(0, 0, 0, own.w));
}

// Once: the harmonics averaged over each texel. Their value at its centre would count directional light 2% too high.
[shader("compute")][numthreads(64, 1, 1)]
void tabulate(uint t : SV_DispatchThreadID)
{
    static const uint kSide = 16;
    float sum[9] = {};
    for (uint i = 0; i < kSide * kSide; ++i)
    {
        float y[9];
        sh_basis(oct_decode((float2(t % kMap, t / kMap) + (float2(i % kSide, i / kSide) + 0.5) / kSide) / kMap), y);
        for (uint k = 0; k < 9; ++k) sum[k] += y[k] / (kSide * kSide);
    }
    for (uint k = 0; k < 9; ++k) gi.texel_basis[t * 9 + k] = sum[k];
}

// Only light from above the probe's surface counts. Texels at the horizon are cut there.
//
// Nine harmonics miss irradiance by some percent. Most pixels face the same way as their probe, and for that one normal the
// cosine integral over the texels is exact. So the difference is stored too, and the harmonics only have to describe how
// irradiance changes when the normal turns away from the probe's.
[shader("compute")][numthreads(64, 1, 1)]
void project(uint number : SV_DispatchThreadID)
{
    if (number >= gi.probe_counters[kProbeArgs]) return;
    static const float kSolid = 4 * kPi / kRays;
    float3 n = unpack_normal(gi.probes[number].normal), exact = 0;
    Sh3 sh;
    for (uint t = 0; t < kRays; ++t)
    {
        float4 v = unpack_half4(gi.filtered[number * kRays + t]);
        if (v.w == kNoRay) continue;
        float2 corner = float2(t % kMap, t / kMap);
        float up = dot(n, oct_decode((corner + 0.5) / kMap));
        if (up > kTexelReach)
        {
            for (uint k = 0; k < 9; ++k) sh.c[k] += v.rgb * (gi.texel_basis[t * 9 + k] * kSolid);
            float3 mean = float3(gi.texel_basis[t * 9 + 3], gi.texel_basis[t * 9 + 1], gi.texel_basis[t * 9 + 2]) / 0.488602512;  // of its directions
            exact += v.rgb * (dot(n, mean) * kSolid / kPi);
        }
        else for (uint i = 0; i < 16; ++i)
        {
            float3 d = oct_decode((corner + (float2(i % 4, i / 4) + 0.5) / 4) / kMap);
            float up16 = dot(n, d), part = kSolid / 16 * saturate(0.5 + up16 / 0.11);  // 0.11: the size of a sixteenth
            sh_add(sh, d, v.rgb, part);
            exact += v.rgb * (max(up16, 0) * part / kPi);
        }
    }
    float3 correction = exact - sh_irradiance(sh, n);
    uint h[14];
    for (uint i = 0; i < 14; ++i)
    {
        uint a = i * 2, b = a + 1;
        h[i] = f32tof16(clamp(sh.c[a / 3][a % 3], -65504.0, 65504.0)) | (b < 27 ? f32tof16(clamp(sh.c[b / 3][b % 3], -65504.0, 65504.0)) << 16 : 0);
    }
    gi.harmonics[number * 4] = uint4(h[0], h[1], h[2], h[3]);
    gi.harmonics[number * 4 + 1] = uint4(h[4], h[5], h[6], h[7]);
    gi.harmonics[number * 4 + 2] = uint4(h[8], h[9], h[10], h[11]);
    gi.harmonics[number * 4 + 3] = uint4(h[12], h[13] | f32tof16(correction.x) << 16, f32tof16(correction.y) | f32tof16(correction.z) << 16, pack_rgb9e5(max(exact, 0)));
}
