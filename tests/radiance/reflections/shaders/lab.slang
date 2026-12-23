// What the renderer provides around the reflections: the G-buffer, here by primary rays, and the pass that puts light onto the
// surfaces. In the formats of shaders/gbuffer.slang. `compose` applies the result as the renderer's resolve pass does.
import gi_math;
import rt_scene;
import rt_lights;
import aether.trace;
import brdf;

struct Params
{
    RtScene scene;
    float4x4 clip_from_world;
    float4x4 previous_clip_from_world;
    float4 eye, forward, right, up;  // forward.w: near, right.w: far
    uint2 size;
    float2 jitter;
    uint frame;
    uint light_samples;  // of each analytic light in `compose`
    uint pad0, pad1;
    RWTexture2D<float> depth;
    RWTexture2D<uint2> normal;
    RWTexture2D<float4> albedo;
    RWTexture2D<float4> surface;   // roughness, metallic, and only for `compose`: specular
    RWTexture2D<float4> emissive;
    RWTexture2D<float2> motion;
    Texture2D<float4> gi;
    Texture2D<float4> reflections;
    Texture2D<float2> brdf_table;
    SamplerState clamped;
    RWStructuredBuffer<float4> sums;  // kLayers per pixel, one layer after the other
    uint2 pad2;
}
ParameterBlock<Params> params;

float2 screen(float3 world, float4x4 clip)
{
    float4 c = mul(float4(world, 1), clip);
    return (float2(c.x, -c.y) / c.w * 0.5 + 0.5) * float2(params.size);
}
float3 across(uint2 pixel)
{
    float2 p = (float2(pixel) + 0.5 + params.jitter) / float2(params.size) * 2 - 1;
    return params.forward.xyz + params.right.xyz * p.x - params.up.xyz * p.y;
}

[shader("compute")][numthreads(8, 8, 1)]
void surfaces(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= params.size)) return;
    float3 d = normalize(across(pixel));
    float n = params.forward.w, f = params.right.w;
    RtHit hit = rt_closest(params.scene, { params.eye.xyz, n, d, f });
    if (!hit.valid())
    {
        params.depth[pixel] = 0;
        params.normal[pixel] = 0;
        params.albedo[pixel] = 0;
        params.surface[pixel] = 0;
        params.emissive[pixel] = float4(rt_sky(params.scene, d), 1);
        params.motion[pixel] = screen(params.eye.xyz + d * 1e5, params.previous_clip_from_world) - screen(params.eye.xyz + d * 1e5, params.clip_from_world);
        return;
    }
    RtSurface s = rt_surface(params.scene, hit, d);
    RtHitMaterial m = rt_material(params.scene, s, hit.t * 2 * length(params.up.xyz) / params.size.y, abs(dot(s.geometric_normal, d)));
    float along = dot(s.position - params.eye.xyz, params.forward.xyz);
    params.depth[pixel] = n * (f - along) / (along * (f - n));
    params.normal[pixel] = uint2(pack_normal(s.normal), hit.instance + 1);
    params.albedo[pixel] = float4(m.base_color, 1);
    params.surface[pixel] = float4(m.roughness, m.metallic, m.specular, 0);
    params.emissive[pixel] = float4(min(m.emissive, 65000), 1);
    params.motion[pixel] = screen(s.previous_position, params.previous_clip_from_world) - screen(s.position, params.clip_from_world);
}

static const uint kSpecular = 0, kDiffuse = 1, kEmissive = 2, kLights = 3, kHighlights = 4, kReflectance = 5, kRadiance = 6;

[shader("compute")][numthreads(8, 8, 1)]
void compose(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= params.size)) return;
    uint at = pixel.y * params.size.x + pixel.x, layer = params.size.x * params.size.y;
    params.sums[at + layer * kEmissive] += float4(params.emissive[pixel].rgb, 1);
    float depth = params.depth[pixel];
    if (depth <= 0) return;
    float n = params.forward.w, f = params.right.w, along = n * f / (n + depth * (f - n));
    float3 to = across(pixel), position = params.eye.xyz + to * along;
    float4 rm = params.surface[pixel];
    Surface s = make_surface(position, unpack_normal(params.normal[pixel].x), -normalize(to), params.albedo[pixel].rgb, rm.y, rm.x, params.brdf_table, params.clamped);
    // The engine's materials always have specular 1. Scenes for comparison have some without a reflection.
    float scale = lerp(rm.z, 1, rm.y);
    float3 base = params.albedo[pixel].rgb * (1 - rm.y) * (1 - scale * s.reflectance);
    params.sums[at + layer * kSpecular] += float4(params.reflections[pixel].rgb * s.reflectance * scale, 1);
    params.sums[at + layer * kRadiance] += float4(params.reflections[pixel].rgb, 1);
    params.sums[at + layer * kDiffuse] += float4(params.gi[pixel].rgb * base, 1);
    params.sums[at + layer * kReflectance] += float4(s.reflectance * scale, rm.x);
    float3 origin = position + s.normal * (0.0005 + 0.0005 * along), diffuse = 0, highlight = 0;
    for (uint k = 0; k < params.scene.light_count && params.light_samples > 0; ++k)
        for (uint i = 0; i < params.light_samples; ++i)
        {
            RtLightSample l = rt_sample_light(params.scene.lights[k], origin, sobol(params.frame * params.light_samples + i, hash(pixel.x, pixel.y, k)));
            float cosine = dot(s.normal, l.direction);
            if (!l.valid() || cosine <= 0 || rt_any(params.scene, { origin, 0, l.direction, l.distance })) continue;
            float3 e = l.light * (cosine / params.light_samples);
            diffuse += e * base / kPi;
            highlight += e * specular(s, l.direction) * scale;
        }
    params.sums[at + layer * kLights] += float4(diffuse, 1);
    params.sums[at + layer * kHighlights] += float4(highlight, 1);
}
