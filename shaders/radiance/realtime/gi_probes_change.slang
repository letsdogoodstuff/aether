// Finds out where on the screen a change of a light, the sky or a material matters. Runs only for a few frames after one, see
// RealtimeGi::record.
//
// Every ray of a probe tells how much light it brings now and how much the same place gave before: a cell remembers what it held when
// it lost its weight after the switch, and what a material emitted and the sky gave is kept too. Comparing the probe's light with what
// the image remembers there would need no memory, but the two come from different rays: at night, with few small lamps, their noise
// looks like a change of light all over the picture, and every switch of any lamp made all of it restless for as long as this pass runs.
//
// Probes ask their neighbours on the same surface; what they agree on is smooth over the image. If every pixel decided for itself,
// neighbours would forget the old light at different times and the change would run over the walls in patches.
// Work: 25 neighbours per probe.
import gi_math;
import gi;
import rt_scene;
import rt_lights;

ParameterBlock<Gi> gi;

// First the sky by texels of a probe's map, then what every material emits; the latter only while no light has changed lately.
[shader("compute")][numthreads(64, 1, 1)]
void remember(uint i : SV_DispatchThreadID)
{
    if (i >= kRays)
    {
        if (i - kRays < gi.glow_count) gi.glows[i - kRays] = pack_rgb9e5(gi.scene.materials[i - kRays].emissive.rgb);
        return;
    }
    float3 sky = 0;
    for (uint k = 0; k < 16; ++k) sky += rt_sky_diffuse(gi.scene, oct_decode((float2(i % kMap, i / kMap) + (float2(k % 4, k / 4) + 0.5) / 4) / kMap)) / 16;
    uint now = pack_rgb9e5(sky);
    if (!gi.switched_lately() || gi.reset != 0) gi.glows[kMaxGlows + i] = now;
    gi.glows[kMaxGlows + kRays + i] = now;
}

[shader("compute")][numthreads(64, 1, 1)]
void agree(uint number : SV_DispatchThreadID)
{
    if (number >= gi.probe_counters[kProbeArgs]) return;
    Probe p = gi.probes[number];
    if (!p.valid()) { gi.agreed[number] = 0; return; }
    bool grid = number < gi.grid_count();
    int2 tile = grid ? int2(number % gi.grid.x, number / gi.grid.x) : int2(probe_tile(uint2(p.pixel & 0xFFFF, p.pixel >> 16), gi.spacing));
    float3 n = unpack_normal(p.normal);
    float now = 0, gap = 0;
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
            // Narrower than where rays are shared: this pass matters only after a change of light, and the sweep behind kSharedPlane saw standing pictures only.
            w = fade(dot(q.position.xyz - p.position.xyz, n), kChangePlane * p.position.w) * square(saturate(dot(unpack_normal(q.normal), n))) * exp2(-0.25 * float(dot(step, step)));
        }
        if (w < 0.01) continue;
        now += luminance(unpack_rgb9e5(gi.harmonics[other * 4 + 3].w)) * w;
        gap += gi.gaps[other] * w;
    }
    // From a change of 4% on, in full from 15%.
    now = max(now, 1e-6);
    gi.agreed[number] = smoothstep(0.06, 0.2, abs(log2(now / max(now + gap, 0.01 * now))));
}
