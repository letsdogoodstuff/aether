// The light that the air sends towards the eye, for a grid over the view: see air.slang.
import common;
import atmosphere;
import sky;
import air;

struct Params
{
    Frame frame;
    Sky sky;
    Air air;
    Texture2D<float4> transmittance;
    Texture2D<float4> scattering;
    StructuredBuffer<float4> state;  // see sky_light.slang
    SamplerState clamped;
    WTexture2DArray<float4> target;  // stored values
}
ParameterBlock<Params> params;

[shader("compute")][numthreads(8, 8, 1)]
void aerial(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= kAirSide)) return;
    Air air = params.air;
    float3 d = normalize(params.frame.view_direction(id.xy / float(kAirSide - 1) * params.frame.size)), to_sun = params.sky.sun.xyz;
    bool computed = params.sky.kind == kSkyAtmosphere;
    float c = dot(d, to_sun), phase_r = rayleigh_phase(c), phase_m = mie_phase(c), peak = mie_peak(c);
    // Per lux above the air, as the panorama.
    float3 lux = computed ? params.sky.light.rgb * params.sky.scale.rgb : float3(0);
    // Fog lies near the ground: the sun reaches it as it reaches surfaces, and so does the light of the sky.
    float3 around = params.sky.kind == kSkyUniform ? params.sky.scale.rgb
                  : computed ? lux * scattering_at(params.scattering, params.clamped, to_sun.y, kEyeHeight) : float3(0);
    float3 from_fog = air.fog_color.rgb * (air.own() ? params.state[kSkyOnGround].rgb : air.sun.rgb * phase_m + around);
    params.target.Store(uint3(id.xy, kAirSlices), float4(min(from_fog * params.frame.exposure, 65000), 1));

    float3 start = float3(0, kGround + kEyeHeight, 0), sent = 0, passed = 1, weight = 0;
    float3 beam = 1;  // what haze scatters forwards takes from the peak on its way to the eye
    const uint steps = 2;  // to a slice
    float before = 0;
    for (uint i = 0; i < kAirSlices; ++i)
    {
        for (uint k = 0; k < steps; ++k)
        {
            float x = (i + (k + 1.0) / steps) / kAirSlices, next = kAirFar * x * x, dt = next - before, t = before + dt / 2;
            before = next;
            float3 p = start + d * t;
            float r = max(length(p), kGround), mu = dot(p, to_sun) / r;
            Medium m = medium(r - kGround, air.sun.w);
            float3 light = 0, extinction = 0, forward = 0;
            if (computed && air.fog_color.w > 0)
            {
                float3 sun, sun_whole;
                sun_transmittance_parts(params.transmittance, params.clamped, r, mu, sun, sun_whole);
                light = lux * (sun * (m.rayleigh * phase_r + m.mie * (phase_m - peak)) + sun_whole * beam * m.mie * peak
                               + m.again * scattering_at(params.scattering, params.clamped, mu, r - kGround)) * air.fog_color.w;
                extinction = m.extinction * air.fog_color.w;
                forward = m.forward * air.fog_color.w;
            }
            float fog = air.own() ? (fog_depth(air, d.y, next) - fog_depth(air, d.y, next - dt)) / dt : air.fog.x * density(air.fog.z + d.y * t, air.fog.y);
            light += from_fog * fog;
            extinction += fog;
            float3 passes = exp(-extinction * dt), stopped = passed * (1 - passes);
            sent += light / max(extinction, 1e-9) * stopped;
            weight += stopped;
            passed *= passes;
            beam *= exp(-forward * dt);
        }
        params.target.Store(uint3(id.xy, i), float4(min(sent / max(weight, 1e-9) * params.frame.exposure, 65000), 1));
    }
}
