// The light on matt specks. Each is a small matt ball: too small to have a lit and a dark side in the picture, but it shows more of
// its lit side to an eye that has the light behind it.
import aether.trace;
import rt_scene;
import light_through;
import common;
import sky;
import lights;
import glass_light;
import light_at_point;
import specks;

struct Params
{
    RtScene scene;
    Frame frame;
    Sky sky;
    StructuredBuffer<Emitter> emitters;
    StructuredBuffer<Light> lights;
    StructuredBuffer<float4> state;
    Texture2DArray<float4> around;  // see glass_light.slang
    SamplerState clamped;
    RWStructuredBuffer<float4> lit;
    uint emitter;
    uint count;
    uint flags;  // 1: `around` holds the light, 2: `around` holds the openness, 4: shadows are traced
    uint pad;
    float2 range;  // of its slices
    uint pad1, pad2;
}
ParameterBlock<Params> params;

float visible(float3 from, float3 way)
{
    float distance = length(way);
    Ray ray = { from, 0, way / distance, distance * 0.999 };
    if ((params.scene.flags & 4) == 0) return rt_any_opaque(params.scene, ray) ? 0 : 1;
    return light_through(params.scene, ray);
}

[shader("compute")][numthreads(64, 1, 1)]
void light_specks(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= params.count) return;
    Emitter e = params.emitters[params.emitter];
    Speck s = e.speck(id.x);
    float3 light = 0;
    if (s.alive())
    {
        Frame frame = params.frame;
        float3 p = e.position(s, s.age), eye = frame.orthographic() ? -frame.forward.xyz : normalize(frame.eye.xyz - p);
        for (uint i = 0; i < frame.light_count; ++i)
        {
            Light lamp = params.lights[i];
            Arriving l = arriving(lamp, p, sample_2d(uint2(s.number, e.seed), i, 0));  // the same point as long as it lives
            float away = acos(clamp(dot(l.direction, eye), -1, 1));
            float3 sent = l.light * ((sin(away) + (kPi - away) * cos(away)) * 2 / (3 * kPi * kPi));  // of a matt ball
            // Not asked for what hardly shows.
            if (luminance(sent) * frame.exposure < 1e-5) continue;
            if (lamp.casts_shadows != 0 && (params.flags & 4) != 0) sent *= visible(p, l.way);
            light += sent;
        }
        float4 clip = mul(float4(p, 1), frame.clip_from_world_still);
        float2 uv = clip.xy / max(clip.w, 1e-6) * float2(0.5, -0.5) + 0.5;
        float along = dot(p - frame.eye.xyz, frame.forward.xyz);
        if ((params.flags & 1) != 0)
        {
            Around a = light_around(params.around, params.clamped, uv, along, params.range);
            light += max(float3(a.red.x, a.green.x, a.blue.x) + 4.0 / 9 * float3(dot(a.red.yzw, eye), dot(a.green.yzw, eye), dot(a.blue.yzw, eye)), 0);
        }
        else if (params.sky.kind != kSkyNone)
        {
            float open = (params.flags & 2) != 0 ? grid_value(params.around, params.clamped, uv, slice_at(along, params.range), kOpen).x : 1;
            light += sky_irradiance(params.state, eye) * open;
        }
        light *= e.color.rgb;
    }
    params.lit[e.first + id.x] = float4(light, 1);
}
