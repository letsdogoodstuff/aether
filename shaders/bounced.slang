// Radiance mode: puts the light that global illumination gathered onto the surfaces. It takes the place of ambient.slang. Only where that light is
// needed as an image, such as below water; else resolve.slang does the same while it puts the frame together.
import common;
import brdf;
import bounced_light;
import sky;

struct Params
{
    Frame frame;
    uint4 style;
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
    float3 rm = params.surface.Load(int3(pixel, 0)).xyz;
    Surface s = surface_at(params.frame, pixel, depth, params.normal.Load(int3(pixel, 0)).x, params.albedo.Load(int3(pixel, 0)).rgb, rm, params.brdf_table, params.clamped);
    float3 around = params.gathered.Load(int3(pixel, 0)).rgb * rm.z;
    float3 reflected;
    if (traced) reflected = params.reflected.Load(int3(pixel, 0)).rgb * open_share(s, rm.z);
    else if (params.style.y != 0) reflected = around;  // the room, including under glass
    else
    {
        // A rough surface reflects about the mean of what is around it, which is known; a smooth one reflects the sky, even indoors.
        float3 mirrored = params.sky.kind == kSkyNone ? float3(0) : reflected_sky(params.sky, params.panorama, params.map, params.clamped, params.state, reflect(-s.view, s.normal), s.roughness);
        reflected = lerp(mirrored, around, smoothstep(0.3, 0.6, s.roughness));
    }
    params.target.Store(pixel, float4(bounced_light(s, around, reflected, params.frame.exposure), 1));
}

[shader("compute")][numthreads(8, 8, 1)]
void bounced(uint3 id : SV_DispatchThreadID) { put(id.xy, false); }

[shader("compute")][numthreads(8, 8, 1)]
void bounced_and_reflected(uint3 id : SV_DispatchThreadID) { put(id.xy, true); }
