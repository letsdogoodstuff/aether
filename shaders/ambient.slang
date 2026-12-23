// Light of the sky on every surface, dimmed only by nearby geometry. This is an approximation without bounces: it is not
// global illumination, and it lights closed rooms too.
import common;
import atmosphere;
import brdf;
import sky;

struct Params
{
    Frame frame;
    Sky sky;
    StructuredBuffer<float4> state;
    Texture2D<float4> panorama;
    Texture2DArray<float4> map;
    Texture2D<float> depth;
    Texture2D<uint2> normal;
    Texture2D<float4> albedo;
    Texture2D<float4> surface;
    Texture2D<float> occlusion;
    Texture2D<float2> brdf_table;
    SamplerState clamped;
    WTexture2D<float4> target;  // times exposure
}
ParameterBlock<Params> params;

[shader("compute")][numthreads(8, 8, 1)]
void ambient(uint3 id : SV_DispatchThreadID)
{
    uint2 pixel = id.xy;
    if (any(pixel >= params.frame.size)) return;
    float depth = params.depth.Load(int3(pixel, 0));
    if (depth <= 0 || params.sky.kind == kSkyNone)
    {
        params.target.Store(pixel, float4(0, 0, 0, params.occlusion.Load(int3(pixel, 0))));
        return;
    }
    float2 at = params.frame.sample_point(pixel), rm = params.surface.Load(int3(pixel, 0)).xy;
    float3 n = unpack_normal(params.normal.Load(int3(pixel, 0)).x), v = normalize(-params.frame.view_direction(at));
    Surface s = make_surface(params.frame.position(at, params.frame.distance(depth)), n, v, params.albedo.Load(int3(pixel, 0)).rgb, rm.y, rm.x, params.brdf_table, params.clamped);
    float open = params.occlusion.Load(int3(pixel, 0));
    // A reflection sees a narrower part of the surroundings than the hemisphere the occlusion was measured over.
    float open_reflection = saturate(pow(s.n_dot_v + open, exp2(-16 * s.alpha - 1)) - 1 + open);
    float3 light = s.diffuse * sky_irradiance(params.state, n) * open + s.reflectance * reflected_sky(params.sky, params.panorama, params.map, params.clamped, params.state, reflect(-v, n), s.roughness) * open_reflection;
    params.target.Store(pixel, float4(min(light * params.frame.exposure, 65000), open));
}
