// What the renderer will provide later: the G-buffer, here by primary rays, and direct light from analytic lights. In the formats
// of shaders/gbuffer.slang, so that swapping in the real passes changes no GI shader.
import gi_math;
import rt_scene;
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
    uint samples;      // of `direct`, added to what is there
    uint pad0, pad1;
    RWTexture2D<float> depth;
    RWTexture2D<uint2> normal;
    RWTexture2D<float4> albedo;
    RWTexture2D<float4> surface;
    RWTexture2D<float4> emissive;
    RWTexture2D<float2> motion;
    RWTexture2D<float4> light;       // reflected analytic light, nits. w: samples
}
ParameterBlock<Params> params;

float2 screen(float3 world, float4x4 clip)
{
    float4 c = mul(float4(world, 1), clip);
    return (float2(c.x, -c.y) / c.w * 0.5 + 0.5) * float2(params.size);
}

[shader("compute")][numthreads(8, 8, 1)]
void surfaces(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= params.size)) return;
    float2 p = (float2(pixel) + 0.5 + params.jitter) / float2(params.size) * 2 - 1;
    float3 across = params.forward.xyz + params.right.xyz * p.x - params.up.xyz * p.y;
    float3 d = normalize(across);
    float n = params.forward.w, f = params.right.w;
    RtHit hit = rt_closest(params.scene, { params.eye.xyz, n, d, f });
    if (!hit.valid())
    {
        params.depth[pixel] = 0;
        params.normal[pixel] = 0;
        params.albedo[pixel] = 0;
        params.surface[pixel] = 0;
        params.emissive[pixel] = float4(rt_sky(params.scene, d), 1);
        // The sky moves with the camera's rotation only.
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

// Albedo of the diffuse base under the reflection, as the engine's surface model has it. Integrated here because the lab has no table.
float3 diffuse_layer(uint2 pixel, float3 normal, float3 view)
{
    float4 m = params.surface[pixel];
    float n_dot_v = clamp(dot(normal, view), 1e-3, 1), alpha = square(max(m.x, kMinRoughness)), alpha2 = alpha * alpha;
    float3 v = float3(sqrt(1 - n_dot_v * n_dot_v), 0, n_dot_v);
    float2 ab = 0;
    for (uint i = 0; i < 128; ++i)
    {
        float3 h = sample_visible_normal(v, alpha, r2(i)), l = reflect(-v, h);
        if (l.z <= 0) continue;
        float g = 4 * n_dot_v * l.z * smith_v(n_dot_v, l.z, alpha2) / smith_g1(n_dot_v, alpha2), f = pow(1 - saturate(dot(v, h)), 5);
        ab += float2(1 - f, f) * g / 128;
    }
    float reflectance = min((0.04 * ab.x + ab.y) * (1 + 0.04 * (1 / max(ab.x + ab.y, 1e-3) - 1)), 1);
    return params.albedo[pixel].rgb * (1 - m.y) * (1 - m.z * reflectance);
}
[shader("compute")][numthreads(8, 8, 1)]
void layer(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= params.size)) return;
    float depth = params.depth[pixel];
    float2 p = (float2(pixel) + 0.5 + params.jitter) / float2(params.size) * 2 - 1;
    float3 view = -normalize(params.forward.xyz + params.right.xyz * p.x - params.up.xyz * p.y);
    params.light[pixel] = depth <= 0 ? 0 : float4(diffuse_layer(pixel, unpack_normal(params.normal[pixel].x), view), 1);
}

// One shadow ray per light and sample, spread over the light's size.
[shader("compute")][numthreads(8, 8, 1)]
void direct(uint2 pixel : SV_DispatchThreadID)
{
    if (any(pixel >= params.size)) return;
    float depth = params.depth[pixel];
    if (depth <= 0) { params.light[pixel] = 0; return; }
    float2 p = (float2(pixel) + 0.5 + params.jitter) / float2(params.size) * 2 - 1;
    float n = params.forward.w, f = params.right.w, along = n * f / (n + depth * (f - n));
    float3 position = params.eye.xyz + (params.forward.xyz + params.right.xyz * p.x - params.up.xyz * p.y) * along;
    float3 normal = unpack_normal(params.normal[pixel].x);
    float3 origin = position + normal * (0.0005 + 0.0005 * along);
    float3 sum = 0;
    for (uint k = 0; k < params.scene.light_count; ++k)
    {
        RtLight light = params.scene.lights[k];
        for (uint i = 0; i < params.samples; ++i)
        {
            float2 u = sobol(params.frame * params.samples + i, hash(pixel.x, pixel.y, k));
            float3 to;
            float3 e;
            float reach = 1e5;
            if (light.type == kRtDirectional)
            {
                to = sample_cone(-light.direction.xyz, cos(light.direction.w), u);
                e = light.color.rgb;
            }
            else
            {
                float3 target = light.position.xyz;
                if (light.type == kRtRect) target += light.right.xyz * (u.x * 2 - 1) + light.up.xyz * (u.y * 2 - 1);
                to = target - position;
                float away = length(to);
                to /= away;
                reach = away * 0.999;
                e = light.color.rgb / (away * away);
                if (light.type == kRtRect) e *= max(-dot(to, light.direction.xyz), 0) * 4 * length(light.right.xyz) * length(light.up.xyz);
                if (light.type == kRtSpot) e *= square(saturate((dot(-to, light.direction.xyz) - light.right.w) * light.up.w));
                if (light.position.w > 0) e *= square(saturate(1 - square(square(away / light.position.w))));
            }
            float facing = dot(normal, to);
            if (facing <= 0 || rt_any(params.scene, { origin, 0, to, reach })) continue;
            sum += e * facing / kPi / params.samples;
        }
    }
    params.light[pixel] = float4(sum * diffuse_layer(pixel, normal, normalize(params.eye.xyz - position)), 1);
}
