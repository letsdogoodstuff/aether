// Light of the sky on every surface, dimmed by nearby geometry and, where rays can be traced, by how open the place is to the
// sky. This is an approximation and not global illumination. Without rays it lights closed rooms too.
import common;
import atmosphere;
import brdf;
import sky;
import openness_view;
import occlusion_view;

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
    Texture2D<uint> occlusion;
    Texture2D<float2> brdf_table;
    SamplerState clamped;
    WTexture2D<float4> target;  // times exposure
    Texture2D<float4> openness;  // of openness.slang
    uint turn;                   // that it used
    uint flags;                  // 1: openness is there, 2: occlusion is, 4: and keeps its negative values, to be averaged
    Texture2D<float4> clear;     // the sky without clouds and the haze near the ground, which below the horizon shows sunlit ground
}
ParameterBlock<Params> params;

// What a surface reflects, where nothing looks for the ground it stands on. The visible sky has haze below the horizon, which is right
// between far things but turns gold on a floor green; so rays that go down find level ground. The step is as wide as the surface is rough.
float3 reflected(float3 r, float roughness)
{
    float3 seen = reflected_sky(params.sky, params.panorama, params.map, params.clamped, params.state, r, roughness);
    float down = smoothstep(-0.4 * roughness, 0.1 + 0.4 * roughness, -r.y);
    if (params.sky.kind != kSkyAtmosphere || params.sky.low.x <= 0 || down <= 0) return seen;
    return lerp(seen, clear_sky(params.sky, params.clear, params.clamped, params.state[0].rgb, float3(0, -1, 0)), down);
}

[shader("compute")][numthreads(8, 8, 1)]
void ambient(uint3 id : SV_DispatchThreadID)
{
    uint2 pixel = id.xy;
    if (any(pixel >= params.frame.size)) return;
    float depth = params.depth.Load(int3(pixel, 0));
    if (depth <= 0 || params.sky.kind == kSkyNone)
    {
        params.target.Store(pixel, float4(0, 0, 0, 1));
        return;
    }
    float along = params.frame.distance(depth);
    float2 at = params.frame.sample_point(pixel);
    float3 rm = params.surface.Load(int3(pixel, 0)).xyz;
    uint packed = params.normal.Load(int3(pixel, 0)).x;
    float3 n = unpack_normal(packed), v = normalize(-params.frame.view_direction(at));
    Surface s = make_surface(params.frame.position(at, along), n, v, params.albedo.Load(int3(pixel, 0)).rgb, rm.y, rm.x, params.brdf_table, params.clamped);
    float open = 1;
    if ((params.flags & 2) != 0) open = unpack_open(params.occlusion.Load(int3(pixel, 0))).open;
    if ((params.flags & 4) == 0) open = saturate(open);
    open *= rm.z;
    // A reflection sees a narrower part of the surroundings than the hemisphere the occlusion was measured over. The formula is a fit for the eye,
    // not derived from anything: S. Lagarde and C. de Rousiers, "Moving Frostbite to Physically Based Rendering" (SIGGRAPH 2014), listing 26.
    float open_reflection = saturate(pow(max(s.n_dot_v + open, 0), exp2(-16 * s.alpha - 1)) - 1 + open);
    if ((params.flags & 1) != 0)
    {
        float far = openness_at(params.openness, params.frame, params.turn, pixel, s.position, along, n, packed);
        open *= far;
        open_reflection *= far;
    }
    float3 light = s.diffuse * sky_irradiance(params.state, n) * open + s.reflectance * reflected(reflect(-v, n), s.roughness) * open_reflection;
    params.target.Store(pixel, float4(min(light * params.frame.exposure, 65000), open));
}
