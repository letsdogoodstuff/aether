// What rays see of the sky, and how its light is sampled.
import rt_scene;
import rt_lights;

struct Seen
{
    float4 sky;      // w: rt_sky_density
    float4 sampled;  // rt_sample_sky: light, w: density
}
struct Params
{
    RtScene scene;
    StructuredBuffer<float4> directions;
    RWStructuredBuffer<Seen> seen;
    uint count;
    uint pad0, pad1, pad2;
}
ParameterBlock<Params> params;

[shader("compute")][numthreads(64, 1, 1)]
void sky(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= params.count) return;
    const float3 up = float3(0, 1, 0), d = params.directions[id.x].xyz;
    // Half a step aside, so that no sample is exactly on a pole, which has no area.
    RtLightSample s = rt_sample_sky(params.scene, up, frac(float4(0.17, 0.37, 0.61, 0.83) * (float(id.x) + 0.5)));
    params.seen[id.x] = { float4(rt_sky(params.scene, d), rt_sky_density(params.scene, up, d)), float4(s.light, s.density) };
}
