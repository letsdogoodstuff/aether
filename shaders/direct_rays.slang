// Direct light with ray-traced shadows. Needs Capability::ray_query.
import aether.trace;
import rt_scene;
import common;
import brdf;
import lights;
import direct_pass;

struct Params { RtScene scene; DirectInputs inputs; }
ParameterBlock<Params> params;

// Leaves the surface along its normal, further away from the eye where positions are less exact.
Ray shadow_ray(Surface s, Path path)
{
    float offset = 1e-3 + 2e-4 * length(s.position - params.inputs.frame.eye.xyz);
    return { s.position + s.normal * offset, 0, path.direction, max(path.distance - 2 * offset, 0) };
}
struct SolidVisibility : IVisibility
{
    float visible(Light light, uint number, Surface s, Path path, uint2 pixel) { return rt_any_opaque(params.scene, shadow_ray(s, path)) ? 0 : 1; }
    bool costly() { return true; }
}
struct AlphaVisibility : IVisibility
{
    float visible(Light light, uint number, Surface s, Path path, uint2 pixel) { return rt_any(params.scene, shadow_ray(s, path)) ? 0 : 1; }
    bool costly() { return true; }
}

// Without anything transparent in the scene, which is faster.
[shader("compute")][numthreads(8, 8, 1)]
void direct_solid(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.inputs.frame.size)) return;
    SolidVisibility v;
    light_pixel(params.inputs, v, id.xy);
}
// Needs RtScene::intersection().
[shader("compute")][numthreads(8, 8, 1)]
void direct_alpha(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.inputs.frame.size)) return;
    AlphaVisibility v;
    light_pixel(params.inputs, v, id.xy);
}
