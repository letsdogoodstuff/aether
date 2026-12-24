// Radiance mode: puts the light that global illumination gathered onto the surfaces. It takes the place of ambient.slang.
import common;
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
    Texture2D<float4> gathered;  // irradiance / pi in nits, from everything but the lights of the direct pass
    Texture2D<float2> brdf_table;
    SamplerState clamped;
    WTexture2D<float4> target;   // times exposure
    Texture2D<float4> reflected;  // mean radiance in the lobe of the reflection, without highlights of the lights. Only for bounced_and_reflected
}
ParameterBlock<Params> params;

void put(uint2 pixel, constexpr bool traced)
{
    if (any(pixel >= params.frame.size)) return;
    float depth = params.depth.Load(int3(pixel, 0));
    if (depth <= 0)
    {
        params.target.Store(pixel, float4(0, 0, 0, 1));
        return;
    }
    float2 at = params.frame.sample_point(pixel);
    float3 rm = params.surface.Load(int3(pixel, 0)).xyz;
    float3 n = unpack_normal(params.normal.Load(int3(pixel, 0)).x), v = normalize(-params.frame.view_direction(at));
    Surface s = make_surface(params.frame.position(at, params.frame.distance(depth)), n, v, params.albedo.Load(int3(pixel, 0)).rgb, rm.y, rm.x, params.brdf_table, params.clamped);
    float3 around = params.gathered.Load(int3(pixel, 0)).rgb * rm.z;
    float3 reflected;
    if (traced)
    {
        // Cavities of the material that no ray sees hide a part of the lobe, as in ambient.slang (Lagarde and de Rousiers 2014, listing 26).
        reflected = params.reflected.Load(int3(pixel, 0)).rgb * saturate(pow(s.n_dot_v + rm.z, exp2(-16 * s.alpha - 1)) - 1 + rm.z);
    }
    else
    {
        // A rough surface reflects about the mean of what is around it, which is known; a smooth one reflects the sky, even indoors.
        float3 mirrored = params.sky.kind == kSkyNone ? float3(0) : reflected_sky(params.sky, params.panorama, params.map, params.clamped, params.state, reflect(-v, n), s.roughness);
        reflected = lerp(mirrored, around, smoothstep(0.3, 0.6, s.roughness));
    }
    float3 light = s.diffuse * around + s.reflectance * reflected;
    params.target.Store(pixel, float4(min(light * params.frame.exposure, 65000), 1));
}

[shader("compute")][numthreads(8, 8, 1)]
void bounced(uint3 id : SV_DispatchThreadID) { put(id.xy, false); }

[shader("compute")][numthreads(8, 8, 1)]
void bounced_and_reflected(uint3 id : SV_DispatchThreadID) { put(id.xy, true); }
