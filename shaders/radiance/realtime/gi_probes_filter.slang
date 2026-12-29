// Shares radiance between neighbouring probes, texel by texel: a 3x3 filter here does what 48x48 pixels would do later. A
// neighbour counts if the point it hit lies in nearly the same direction from here. Its hit is first moved as near as our own,
// so that light found far away does not cover an occluder close to us. Where things are near, only near probes share. Work: 8 neighbours for 64 texels per probe.
// To filter among probes, before pixels, and to compare the hit's direction are ideas of Wright's talk at SIGGRAPH 2021, see `similarity` in gi.slang.
import gi_math;
import rt_scene;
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
    int2 tile = grid ? int2(group % gi.grid.x, group / gi.grid.x) : int2(probe_tile(pixel, gi.spacing));
    float3 n = unpack_normal(probe.normal), d = oct_decode((float2(t % kMap, t / kMap) + 0.5) / kMap);
    float3 sum = own.w >= 0 ? own.rgb : 0;
    float weight = own.w != kNoRay ? 1 : 0, distance = own.w, sky = sky_share(gi.radiance[at]);  // of the same rays as the light
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            int2 other = tile + int2(x, y);
            if ((grid && x == 0 && y == 0) || any(other < 0) || any(other >= int2(gi.grid))) continue;
            uint number = other.y * gi.grid.x + other.x;
            Probe q = gi.probes[number];
            if (!q.valid() || probe.parted(q.position.xyz) || q.parted(probe.position.xyz)) continue;
            uint2 texel = gi.radiance[number * kRays + t];
            float4 v = unpack_half4(texel);
            if (v.w == kNoRay) continue;
            // Two probes may be far apart on one wall, so only the distance from our plane counts.
            float off = dot(q.position.xyz - probe.position.xyz, n);
            float facing = dot(unpack_normal(q.normal), n);
            float reach = own.w >= 0 ? min(v.w, own.w) : v.w;
            float3 seen = q.position.xyz + d * reach - probe.position.xyz;
            float turn = acos(clamp(dot(seen, d) / max(length(seen), 1e-6), -1, 1));
            float apart = length(q.position.xyz - probe.position.xyz) / (kNearShare * min(probe.clear, q.clear));
            float w = fade(off, kSharedPlane * probe.position.w) * saturate(1 - turn / 0.2) * saturate(facing * 2) * saturate(2 - apart);
            sum += v.rgb * w;
            sky += sky_share(texel) * w;
            weight += w;
            if (own.w < 0 && w > 0) distance = distance < 0 ? v.w : min(distance, v.w);
        }
    uint2 light = pack_half4(weight > 1e-4 ? float4(sum / weight, distance) : float4(0, 0, 0, own.w));
    gi.filtered[at] = gi.scene.sky_diffuse != 1 && weight > 1e-4 && distance >= 0 ? with_sky(light, sky / weight, to_unit(hash(group, t, gi.frame + 0x5000))) : light;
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

static const float kSolid = 4 * kPi / kRays;

// Adds the light of the rays aimed at emitters (gi_probes_aim). Two rays alone are noisy, so a probe also takes those of the 8
// probes around it, by the rules of `filter`, asked from both sides: what one probe gives another it does not count itself.
// Light comes from the neighbours' rays, but whether it arrives here the probe's own rays know better, where they went to nearly
// the same place. So shadows of small lamps stay sharp; those of large ones are soft anyway. Probes that do not aim have the light of
// emitters in their maps, so they take no part. Work: at most 18 rays per probe.
void add_aimed(uint number, float3 n, inout Sh3 sh, inout float3 exact)
{
    Probe probe = gi.probes[number];
    if (!probe.aims()) return;
    float3 from = leave_surface(probe.position.xyz, n, probe.position.w);
    bool grid = number < gi.grid_count();
    int2 tile = grid ? int2(number % gi.grid.x, number / gi.grid.x) : int2(probe_tile(uint2(probe.pixel & 0xFFFF, probe.pixel >> 16), gi.spacing));
    uint others[10], count = 1;
    float4 around[10];  // where they are from here; how far they lie in our plane and face our way
    others[0] = number;
    around[0] = float4(0, 0, 0, 1);
    if ((gi.flags & 2) != 0)
        for (int i = 0; i < 9; ++i)
        {
            int2 t = tile + int2(i % 3, i / 3) - 1;
            if ((grid && i == 4) || any(t < 0) || any(t >= int2(gi.grid))) continue;
            Probe q = gi.probes[t.y * gi.grid.x + t.x];
            if (!q.aims() || probe.parted(q.position.xyz) || q.parted(probe.position.xyz)) continue;
            float3 to = q.position.xyz - probe.position.xyz, m = unpack_normal(q.normal);
            float off = max(abs(dot(to, n)) / probe.position.w, abs(dot(to, m)) / q.position.w);
            float w = fade(off, kSharedPlane) * saturate(dot(n, m) * 2);
            if (w < 0.01) continue;
            others[count] = t.y * gi.grid.x + t.x;
            around[count++] = float4(to, w);
        }
    for (uint i = 0; i < count * kAimed; ++i)
    {
        uint by = i / kAimed;
        uint4 ray = gi.aimed[others[by] * kAimed + i % kAimed];
        if (ray.x == 0) continue;
        float3 light = unpack_rgb9e5(ray.x) * asfloat(ray.y), d = unpack_normal(ray.w);
        float away = abs(asfloat(ray.z)), arrives = asfloat(ray.z) > 0 ? 1 : 0;
        if (by > 0)
        {
            // The same point on the emitter, seen from here.
            Probe q = gi.probes[others[by]];
            float far = away;
            float3 to = leave_surface(q.position.xyz, unpack_normal(q.normal), q.position.w) + d * far - from;
            away = max(length(to), 1e-4);
            light *= far * far / (away * away);
            d = to / away;
            if (dot(n, d) <= 0) continue;
            float2 own = 0;  // rays of ours to that place: those that arrived, all
            for (uint j = 0; j < kAimed; ++j)
            {
                uint4 mine = gi.aimed[number * kAimed + j];
                if (mine.x == 0) continue;
                float near = saturate(2 - length(unpack_normal(mine.w) - d) / 0.08);
                own += float2(asfloat(mine.z) > 0 ? near : 0, near);
            }
            if (own.y > 0) arrives = lerp(arrives, own.x / own.y, saturate(own.y));
        }
        if (arrives <= 0) continue;
        // All probes that share this ray count it by the same weights, which add up to 1. Something close by in its direction may
        // hide the emitter from here, but not from there, so the turn is judged at what our map met.
        uint2 texel = min(uint2(oct_encode(d) * kMap), kMap - 1);
        uint at = number * kRays + texel.y * kMap + texel.x;
        float4 v = unpack_half4(gi.filtered[at]);
        float reach = v.w >= 0 ? min(v.w, away) : away, part = 0, all = 0;
        for (uint k = 0; k < count; ++k)
        {
            float w = around[k].w * (k == 0 ? 1 : saturate(1 - atan2(length(cross(around[k].xyz, d)), max(reach, 1e-6)) / 0.2));
            all += w;
            if (k == by) part = w;
        }
        if (part <= 0) continue;
        light *= arrives * part / all;
        sh_add(sh, d, light, 1);
        exact += light * (max(dot(n, d), 0) / kPi);
        // Whoever reads the map (reflections, the next frame's guide) must find this light in it, too.
        if (v.w != kNoRay) gi.filtered[at] = pack_half4(float4(v.rgb + light / kSolid, v.w));
    }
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
    float3 n = unpack_normal(gi.probes[number].normal), exact = 0;
    Sh3 sh;
    uint2 cut = 0;  // texels that the horizon runs through, a bit for each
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
        else if (up > -kTexelReach) cut[t / 32] |= 1u << (t % 32);
    }
    // Each probe goes through its own list, so that those that run together are all busy: texel by texel, nearly every one lies on the
    // horizon of some probe among them, and all wait for it.
    while (any(cut != 0))
    {
        uint word = cut.x != 0 ? 0 : 1, t = word * 32 + firstbitlow(cut[word]);
        cut[word] &= cut[word] - 1;
        float2 corner = float2(t % kMap, t / kMap);
        float shares[9] = {}, facing = 0;
        for (uint i = 0; i < 16; ++i)
        {
            float3 d = oct_decode((corner + (float2(i % 4, i / 4) + 0.5) / 4) / kMap);
            float up16 = dot(n, d), part = saturate(0.5 + up16 / 0.11), y[9];  // 0.11: the size of a sixteenth
            sh_basis(d, y);
            for (uint k = 0; k < 9; ++k) shares[k] += y[k] * part;
            facing += max(up16, 0) * part;
        }
        float3 light = unpack_half4(gi.filtered[number * kRays + t]).rgb * (kSolid / 16);
        for (uint k = 0; k < 9; ++k) sh.c[k] += light * shares[k];
        exact += light * (facing / kPi);
    }
    if ((gi.flags & 64) != 0) add_aimed(number, n, sh, exact);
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
