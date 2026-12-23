// What the scene tables say about given rays.
import aether.trace;
import rt_scene;

struct Found
{
    float4 position;   // w: t
    float4 previous;   // w: uv_density
    float4 geometric;  // w: 1 if front
    float4 normal;
    float4 base_color;  // w: opacity
    float4 emissive;    // w: roughness
    float2 uv;
    float metallic;
    uint instance;
    uint geometry, primitive, any, opaque_primitive;
}
struct Params
{
    RtScene scene;
    StructuredBuffer<Ray> rays;
    RWStructuredBuffer<Found> found;
    uint count;
    float cone_width;
    uint2 pad;
}
ParameterBlock<Params> params;

[shader("compute")][numthreads(64, 1, 1)]
void probe(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= params.count) return;
    Ray ray = params.rays[id.x];
    RtHit hit = rt_closest(params.scene, ray);
    Found f = {};
    f.position.w = hit.t;
    f.any = rt_any(params.scene, ray) ? 1 : 0;
    RtHit solid = rt_closest_opaque(params.scene, ray);
    f.opaque_primitive = solid.valid() ? solid.primitive : kRtNone;
    if (hit.valid())
    {
        RtSurface s = rt_surface(params.scene, hit, ray.direction);
        RtHitMaterial m = rt_material(params.scene, s, params.cone_width);
        f.position.xyz = s.position;
        f.previous = float4(s.previous_position, s.uv_density);
        f.geometric = float4(s.geometric_normal, s.front ? 1 : 0);
        f.normal = float4(s.normal, 0);
        f.base_color = float4(m.base_color, m.opacity);
        f.emissive = float4(m.emissive, m.roughness);
        f.uv = s.uv;
        f.metallic = m.metallic;
        f.instance = hit.instance;
        f.geometry = hit.geometry;
        f.primitive = hit.primitive;
    }
    params.found[id.x] = f;
}
