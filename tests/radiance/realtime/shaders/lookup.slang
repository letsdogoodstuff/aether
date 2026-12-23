// Reads the GI's light at what rays from a point see: through gi_lookup, and the way the GI itself does. For lookup_test.cpp.
import gi;
import gi_cache;
import gi_lookup;
import gi_math;
import rt_scene;

struct Params
{
    RtScene scene;
    GiLookup lookup;
    Cache cache;       // the same one: GiLookup keeps its own private
    float4 eye, forward, right, up;
    uint2 size, full;  // rays, and pixels of the G-buffer
    float jitter;      // cells
    uint pad;
    RWStructuredBuffer<float4> output;  // 4 per ray
}
ParameterBlock<Params> params;

struct Seen { RtSurface surface; float3 direction; uint2 pixel; uint at; bool valid; };
Seen look(uint2 id)
{
    Seen o;
    o.pixel = (id * 2 + 1) * params.full / (params.size * 2);
    float2 p = (float2(o.pixel) + 0.5) / float2(params.full) * 2 - 1;
    o.direction = normalize(params.forward.xyz + params.right.xyz * p.x - params.up.xyz * p.y);
    o.at = (id.y * params.size.x + id.x) * 4;
    RtHit hit = rt_closest(params.scene, { params.eye.xyz, 0, o.direction, 1e5 });
    o.valid = hit.valid();
    if (o.valid) o.surface = rt_surface(params.scene, hit, o.direction);
    return o;
}

[shader("compute")][numthreads(8, 8, 1)]
void lookup(uint2 id : SV_DispatchThreadID)
{
    if (any(id >= params.size)) return;
    Seen s = look(id);
    if (!s.valid) { for (uint i = 0; i < 4; ++i) params.output[s.at + i] = -1; return; }
    float3 direct, bounce;
    float2 u = sobol(id.y * params.size.x + id.x, 7);
    bool known = gi_irradiance(params.lookup, params.scene, s.surface, (u - 0.5) * params.jitter, direct, bounce);
    params.output[s.at] = float4(direct, known ? 1 : 0);
    params.output[s.at + 1] = float4(bounce, 0);

    // The probes: the mean over directions drawn by the cosine is irradiance / pi.
    float3 n = s.surface.geometric_normal, sum = 0;
    float along = dot(s.surface.position - params.eye.xyz, params.forward.xyz), count = 0;
    for (uint i = 0; i < 256; ++i)
    {
        uint probe = gi_probe_near(params.lookup, s.pixel, s.surface.position, n, along, (float(i) + 0.5) / 256);
        if (probe == kNoProbe) continue;
        float4 v = gi_probe_radiance(params.lookup, probe, sample_cosine(n, sobol(i, hash(id.x, id.y))));
        if (v.w < 0) continue;
        sum += v.rgb;
        count += 1;
    }
    params.output[s.at + 2] = float4(sum / max(count, 1), count);
}

[shader("compute")][numthreads(8, 8, 1)]
void own(uint2 id : SV_DispatchThreadID)
{
    if (any(id >= params.size)) return;
    Seen s = look(id);
    if (!s.valid) return;
    Gi gi;
    gi.scene = params.scene;
    gi.cache = params.cache;
    Hit3 hit = trace_light(gi, params.eye.xyz, s.direction, 0.5, false);
    float3 irradiance = 0;
    bool known = (hit.cell & kUnlit) == 0 && gi.cache.read(hit.cell, irradiance);
    params.output[s.at + 3] = float4(irradiance, known ? 1 : 0);
}
