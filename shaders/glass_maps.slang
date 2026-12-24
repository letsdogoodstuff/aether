// Surfaces that let light through, with shadow maps. Works on any GPU. Their edges are as sharp as the maps, not as soft as
// those that direct_maps.slang draws on opaque surfaces.
import common;
import geometry;
import brdf;
import lights;
import glass_pass;
import shadow_views;

struct Params
{
    GlassInputs inputs;
    StructuredBuffer<ShadowView> views;
    Texture2DArray<float> sun_maps;
    Texture2DArray<float> local_maps;
    SamplerComparisonState compare;
    uint sun_views;  // they come first
    uint enabled;
}
ParameterBlock<Params> params;

static const uint kTaps = 4, kCascades = 4;

struct Maps : IVisibility
{
    bool costly() { return false; }

    float visible(Light light, uint number, Surface s, Path path, uint2 pixel)
    {
        if (light.shadow == 0xFFFFFFFF || params.enabled == 0) return 1;
        return light.type == kDirectional ? sun(light, s) : local(light, s);
    }
    float around(Texture2DArray<float> maps, float2 uv, float layer, float texel, float reference)
    {
        float sum = 0;
        for (uint i = 0; i < kTaps; ++i) sum += maps.SampleCmpLevelZero(params.compare, float3(uv + (float2(i & 1, i >> 1) - 0.5) * texel, layer), reference);
        return sum / kTaps;
    }
    float sun(Light light, Surface s)
    {
        for (uint c = 0; c < kCascades; ++c)
        {
            ShadowView v = params.views[light.shadow + c];
            float4 clip = v.clip(s.position + s.normal * (v.texel * 1.5));
            if (max(abs(clip.x), abs(clip.y)) > 0.97) continue;
            return around(params.sun_maps, clip_to_uv(clip.xy), light.shadow + c, v.texel * v.right.w, clip.z + (1e-3 + v.texel) * v.up.w);
        }
        return 1;
    }
    float local(Light light, Surface s)
    {
        uint view = light.shadow;
        float texel = params.views[view].texel * length(light.position.xyz - s.position);
        float3 p = s.position + s.normal * (texel * 2 + 1e-3), from_light = p - light.position.xyz;
        if (params.views[view].kind == 2)
        {
            float3 a = abs(from_light);
            if (a.x >= a.y && a.x >= a.z) view += from_light.x > 0 ? 0 : 1;
            else if (a.y >= a.z) view += from_light.y > 0 ? 2 : 3;
            else view += from_light.z > 0 ? 4 : 5;
        }
        ShadowView v = params.views[view];
        float4 clip = v.clip(p);
        float n = v.near, f = v.far, z = clamp(clip.w * (1 - 1e-3) - texel * 0.5, n, f);
        uint width, height, layers;
        params.local_maps.GetDimensions(width, height, layers);
        return around(params.local_maps, clip_to_uv(clip.xy / max(clip.w, 1e-6)), view - params.sun_views, 1.0 / width, n * (f - z) / (z * (f - n)));
    }
}

[shader("vertex")]
Tinted transform(uint vertex : SV_VertexID, uint number : SV_InstanceID, uint first : SV_StartInstanceLocation) { return place_tinted(params.inputs.geometry, vertex, first + number); }
// What is behind something opaque sends no rays: without this it is up to the driver, as the shader can discard.
[shader("fragment")][earlydepthstencil]
Layer glass(Tinted i) { Maps v; return draw_glass(params.inputs, i, v); }
