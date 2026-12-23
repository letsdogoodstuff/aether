// Finds out where on the screen a change of a light, the sky or a material matters. Runs only for a few frames after one, see
// RealtimeGi::record. Every probe compares the light it gathers with what the image remembers at its place. One probe is too noisy
// to tell, so probes ask their neighbours on the same surface; what they agree on is smooth over the image. If every pixel decided
// for itself, neighbours would forget the old light at different times and the change would run over the walls in patches.
// Work: 9 pixels of history per probe, then 25 neighbours.
import gi_math;
import gi;

ParameterBlock<Gi> gi;

[shader("compute")][numthreads(64, 1, 1)]
void compare(uint number : SV_DispatchThreadID)
{
    if (number >= gi.probe_counters[kProbeArgs]) return;
    Probe p = gi.probes[number];
    float old = 0, weight = 0;
    if (p.valid() && gi.reset == 0)
    {
        uint2 pixel = uint2(p.pixel & 0xFFFF, p.pixel >> 16);
        int2 at = int2(round(float2(pixel) + gi.motion[pixel]));
        float3 n = unpack_normal(p.normal);
        float expected = gi.view.previous_pixel(p.position.xyz).z, slant = max(0.1, abs(dot(n, normalize(p.position.xyz - gi.view.eye.xyz))));
        for (int i = 0; i < 9; ++i)
        {
            int2 q = at + (int2(i % 3, i / 3) - 1) * 2;
            if (any(q < 0) || any(q >= int2(gi.view.size))) continue;
            uint2 surface = gi.old_surface[q];
            if (abs(asfloat(surface.x) - expected) > 0.02 * expected / slant || dot(unpack_normal(surface.y), n) < 0.9) continue;
            float4 h = gi.history[q];
            if (h.w < 1) continue;
            old += luminance(h.rgb);
            weight += 1;
        }
    }
    gi.changes[number] = float2(luminance(unpack_rgb9e5(gi.harmonics[number * 4 + 3].w)), weight > 0 ? old / weight : -1);
}

[shader("compute")][numthreads(64, 1, 1)]
void agree(uint number : SV_DispatchThreadID)
{
    if (number >= gi.probe_counters[kProbeArgs]) return;
    Probe p = gi.probes[number];
    if (!p.valid()) { gi.agreed[number] = 0; return; }
    bool grid = number < gi.grid_count();
    int2 tile = grid ? int2(number % gi.grid.x, number / gi.grid.x) : int2(uint2(p.pixel & 0xFFFF, p.pixel >> 16) / kSpacing);
    float3 n = unpack_normal(p.normal);
    float2 sum = 0;  // light now, remembered light
    float weight = 0;
    for (int i = grid ? 0 : -1; i < 25; ++i)
    {
        uint other = number;
        float w = 1;
        if (i >= 0)
        {
            int2 step = int2(i % 5, i / 5) - 2, t = tile + step;
            if (any(t < 0) || any(t >= int2(gi.grid))) continue;
            other = t.y * gi.grid.x + t.x;
            Probe q = gi.probes[other];
            if (!q.valid()) continue;
            float off = abs(dot(q.position.xyz - p.position.xyz, n)) / (0.03 * p.position.w);
            w = exp2(-off * off) * square(saturate(dot(unpack_normal(q.normal), n))) * exp2(-0.25 * float(dot(step, step)));
        }
        float2 seen = gi.changes[other];
        if (seen.y < 0 || w < 0.01) continue;
        sum += seen * w;
        weight += w;
    }
    // From a change of 4% on, in full from 15%.
    sum += 1e-4 * weight;
    gi.agreed[number] = weight > 0 ? smoothstep(0.06, 0.2, abs(log2(sum.x / sum.y))) : 0;
}
