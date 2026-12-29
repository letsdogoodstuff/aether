// Direct light with shadow maps. Works on any GPU.
//
// A light with a size casts soft shadows: first find what blocks the way to several points of the light and how far
// along the way it is, then compare that many points around the resulting penumbra (percentage-closer soft shadows,
// Fernando 2005). The points change per pixel and frame, so averaged frames converge to a smooth penumbra.
import common;
import brdf;
import lights;
import direct_pass;
import shadow_views;

struct Params
{
    DirectInputs inputs;
    StructuredBuffer<ShadowView> views;
    Texture2DArray<float> sun_maps;
    Texture2DArray<float> local_maps;
    SamplerComparisonState compare;
    uint sun_views;      // they come first
    uint enabled;
}
ParameterBlock<Params> params;

static const uint kSearch = 8, kTaps = 8, kCascades = 4;

float2 disk(float2 u) { float phi = 2 * kPi * u.y, s, c; sincos(phi, s, c); return float2(c, s) * sqrt(u.x); }
// Evenly spread points, turned and shifted by the random start.
float2 spread(uint i, uint count, float2 start) { return frac(start + float2((i + 0.5) / count, i * 0.61803399)); }

float load(Texture2DArray<float> maps, float2 uv, uint layer)
{
    uint width, height, layers;
    maps.GetDimensions(width, height, layers);
    int2 at = clamp(int2(uv * float2(width, height)), 0, int2(width, height) - 1);
    return maps.Load(int4(at, layer, 0));
}

struct MapVisibility : IVisibility
{
    uint frame;

    bool costly() { return false; }  // a lookup: not worth the noise

    float visible(Light light, uint number, Surface s, Path path, uint2 pixel)
    {
        if (light.shadow == 0xFFFFFFFF || params.enabled == 0) return 1;
        float2 a = sample_2d(pixel, number + 0x20000, frame), b = sample_2d(pixel, number + 0x30000, frame);
        return light.type == kDirectional ? sun(light, s, a, b) : local(light, s, a, b);
    }

    float sun(Light light, Surface s, float2 a, float2 b)
    {
        float3 l = -light.direction.xyz;
        float spread_per_metre = tan(min(light.direction.w, 1.5));
        for (uint c = 0; c < kCascades; ++c)
        {
            ShadowView v = params.views[light.shadow + c];
            float cosine = dot(s.normal, l);
            float3 from = s.position + s.normal * (v.texel * 1.5 * sqrt(saturate(1 - cosine * cosine)));
            float4 clip = v.clip(from);
            // The border between cascades is dithered, so that averaging hides it.
            float edge = max(abs(clip.x), abs(clip.y));
            if (c + 1 < kCascades ? edge > lerp(0.88, 0.97, a.x) : edge > 0.99) continue;
            float2 uv = clip_to_uv(clip.xy);
            float2 to_uv = float2(v.right.w, -v.right.w);
            float depth_per_metre = v.up.w, bias = 1e-3 + 0.5 * v.texel;
            // How the surface's own height over the map changes, so that it does not shadow itself.
            float2 slope = -float2(dot(s.normal, v.right.xyz), dot(s.normal, v.up.xyz)) / max(cosine, 0.05);

            float height = 0;
            uint blockers = 0;
            float reach = min(60.0, 1 / depth_per_metre);
            for (uint i = 0; i < kSearch; ++i)
            {
                float t = (i + b.x) / kSearch, h = reach * t * t;
                float2 offset = disk(spread(i, kSearch, a)) * max(h * spread_per_metre, 2 * v.texel);
                float above = (load(params.sun_maps, uv + offset * to_uv, light.shadow + c) - clip.z) / depth_per_metre;
                if (above > max(dot(offset, slope), 0) + bias && above > h * 0.8 - 2 * v.texel) { height += above; ++blockers; }
            }
            if (blockers == 0) return 1;
            float radius = max(height / blockers * spread_per_metre, 1.25 * v.texel);
            float sum = 0;
            for (uint i = 0; i < kTaps; ++i)
            {
                float2 offset = disk(spread(i, kTaps, b)) * radius;
                float reference = clip.z + (max(dot(offset, slope), 0) + bias) * depth_per_metre;
                // Passes unless the map holds more, which is nearer to the sun.
                sum += params.sun_maps.SampleCmpLevelZero(params.compare, float3(uv + offset * to_uv, light.shadow + c), reference);
            }
            return sum / kTaps;
        }
        return 1;
    }

    struct Seen { float2 uv; uint layer; float distance; ShadowView view; }  // distance along the view's axis
    Seen look(Light light, float3 from_light)
    {
        Seen o;
        uint view = light.shadow;
        if (params.views[view].kind == 2)
        {
            float3 a = abs(from_light);
            if (a.x >= a.y && a.x >= a.z) view += from_light.x > 0 ? 0 : 1;
            else if (a.y >= a.z) view += from_light.y > 0 ? 2 : 3;
            else view += from_light.z > 0 ? 4 : 5;
        }
        o.view = params.views[view];
        float4 clip = o.view.clip(light.position.xyz + from_light);
        o.uv = clip_to_uv(clip.xy / max(clip.w, 1e-6));
        o.distance = clip.w;
        o.layer = view - params.sun_views;
        return o;
    }

    float local(Light light, Surface s, float2 a, float2 b)
    {
        float3 to = light.position.xyz - s.position;
        float d = length(to);
        float3 l = to / d;
        float texel = params.views[light.shadow].texel * d;
        float cosine = dot(s.normal, l);
        float3 p = s.position + s.normal * (texel * 2 * sqrt(saturate(1 - cosine * cosine)) + 1e-3);
        to = light.position.xyz - p;
        float d2 = dot(to, to);
        float3 x = light.right.xyz, y = light.up.xyz;
        bool rect = rectangular_source(light);
        if (!rect) { basis(l, x, y); x *= light.direction.w; y *= light.direction.w; }
        float3 tx, ty;
        basis(l, tx, ty);

        // `s` below is the share of the way from the surface to the light.
        float along = 0;
        uint blockers = 0;
        for (uint i = 0; i < kSearch; ++i)
        {
            float2 u = spread(i, kSearch, a);
            float2 e = rect ? u * 2 - 1 : disk(u);
            float share = (i + b.x) / kSearch * 0.98;
            float3 at = p + (to + x * e.x + y * e.y) * share + (tx * e.x + ty * e.y) * (2 * texel * (1 - share));
            float3 w = at - light.position.xyz;
            Seen seen = look(light, w);
            uint width, height, layers;
            params.local_maps.GetDimensions(width, height, layers);
            int2 cell = clamp(int2(seen.uv * width), 0, int(width) - 1);
            float depth = params.local_maps.Load(int4(cell, seen.layer, 0));
            if (depth <= 0) continue;
            float n = seen.view.near, f = seen.view.far;
            float found = n * f / (n + depth * (f - n));
            // The point the map holds, at the centre of its texel: a slanted surface must not seem to block itself.
            float2 c = (float2(cell) + 0.5) / width * float2(2, -2) + float2(-1, 1);
            float3 across = seen.view.x.xyz * (c.x / dot(seen.view.x.xyz, seen.view.x.xyz)) + seen.view.y.xyz * (c.y / dot(seen.view.y.xyz, seen.view.y.xyz));
            float3 blocker = (seen.view.w.xyz + across) * found - (p - light.position.xyz);  // from the surface
            float reached = dot(blocker, to) / d2;
            // It hides the sample from the light, and lies above the surface itself.
            if (found < seen.distance + texel && dot(blocker, s.normal) > texel * 0.5 + 1e-3 && reached > 1e-4 && reached < 1) { along += reached; ++blockers; }
        }
        if (blockers == 0) return 1;
        float share = min(along / blockers, 0.95);
        float sum = 0;
        for (uint i = 0; i < kTaps; ++i)
        {
            float2 u = spread(i, kTaps, b);
            float2 e = rect ? u * 2 - 1 : disk(u);
            float3 at = p + (to + x * e.x + y * e.y) * share + (tx * e.x + ty * e.y) * (1.25 * texel * (1 - share));
            float3 w = at - light.position.xyz;
            Seen seen = look(light, w);
            // The nearest that counts as unblocked: the plane of the surface, or the surface's distance from the light.
            float3 from_light = p - light.position.xyz;
            float reach = d2 / max(dot(w, -to), 1e-6);
            float facing = dot(w, s.normal);
            if (facing < 0) reach = min(reach, dot(from_light, s.normal) / facing);
            float z = seen.distance * reach * (1 - 1e-3) - texel * 0.5;
            float n = seen.view.near, f = seen.view.far;
            z = clamp(z, n, f);
            sum += params.local_maps.SampleCmpLevelZero(params.compare, float3(seen.uv, seen.layer), n * (f - z) / (z * (f - n)));
        }
        return sum / kTaps;
    }
}

[shader("compute")][numthreads(8, 8, 1)]
void direct_maps(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= params.inputs.frame.size)) return;
    MapVisibility v;
    v.frame = params.inputs.frame.index;
    light_pixel(params.inputs, v, id.xy);
}
