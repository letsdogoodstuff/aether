// The atmosphere's tables, for a sun that delivers 1 lux above the air.
import common;
import atmosphere;

struct Params
{
    float4 sun;  // direction towards it. w: factor on the panorama
    float4 haze;  // x: see atmosphere.slang
    Texture2D<float4> transmittance;
    Texture2D<float4> scattering;
    SamplerState clamped;
    WTexture2D<float4> target;
    uint first_row;  // of the panorama, which may be made in parts
}
ParameterBlock<Params> params;

[shader("compute")][numthreads(8, 8, 1)]
void transmittance(uint3 id : SV_DispatchThreadID)
{
    float r, mu;
    transmittance_point(id.xy / (kTransmittanceSize - 1), r, mu);
    const uint steps = 64;
    float dt = to_top(r, mu) / steps;
    float3 depth = 0;
    float forward = 0;
    for (uint i = 0; i < steps; ++i)
    {
        float t = (i + 0.5) * dt;
        Medium m = medium(sqrt(r * r + t * t + 2 * r * mu * t) - kGround, params.haze.x);
        depth += m.extinction * dt;
        forward += m.forward.y * dt;
    }
    params.target.Store(id.xy, stored_transmittance(depth, forward));
}

struct March { float3 light; float3 transfer; float3 transmittance; }

// Light scattered towards the eye along a ray in the plane of the sun. With `isotropic`, the phase function is uniform
// and `transfer` counts the light that would scatter again.
March march(float r, float3 direction, float3 sun, uint steps, bool isotropic)
{
    March o = { float3(0), float3(0), float3(1) };
    float ground = to_ground(r, direction.y);
    float end = ground >= 0 ? ground : to_top(r, direction.y);
    float c = dot(direction, sun);
    float phase_r = rayleigh_phase(c), peak = mie_peak(c), rest = mie_phase(c) - peak;
    float before = 0;
    float3 whole = 1;  // the transmittance of the way so far with all that haze scatters
    for (uint i = 0; i < steps; ++i)
    {
        // Short steps near the eye, where the air is dense.
        float x = (i + 1.0) / steps, next = end * x * x, dt = next - before, t = before + dt * 0.5;
        before = next;
        float3 p = float3(0, r, 0) + direction * t;
        float height = length(p);
        Medium m = medium(height - kGround, params.haze.x);
        float mu = dot(p, sun) / height;
        float3 light, light_whole;
        sun_transmittance_parts(params.transmittance, params.clamped, height, mu, light, light_whole);
        float3 scattered = light * (isotropic ? m.again / (4 * kPi) : m.rayleigh * phase_r + m.mie * rest);
        if (!isotropic)
            scattered += m.again * scattering_at(params.scattering, params.clamped, mu, height - kGround);
        float3 passed = exp(-m.extinction * dt), gathered = (1 - passed) / max(m.extinction, 1e-9);
        o.light += o.transmittance * scattered * gathered;
        o.transfer += o.transmittance * m.again * gathered;
        o.transmittance *= passed;
        if (!isotropic)
        {
            float3 all = m.extinction + m.forward, passed_all = exp(-all * dt);
            o.light += whole * light_whole * m.mie * peak * (1 - passed_all) / max(all, 1e-9);
            whole *= passed_all;
        }
    }
    if (ground >= 0)
    {
        float3 p = normalize(float3(0, r, 0) + direction * ground);
        float mu = dot(p, sun);
        float3 light = sun_transmittance(params.transmittance, params.clamped, kGround + 1e-3, mu);
        o.light += o.transmittance * kGroundAlbedo / kPi * saturate(mu) * light;
        if (!isotropic) o.light += o.transmittance * kGroundAlbedo * scattering_at(params.scattering, params.clamped, mu, 0);
    }
    return o;
}

[shader("compute")][numthreads(8, 8, 1)]
void scattering(uint3 id : SV_DispatchThreadID)
{
    float2 uv = id.xy / (kScatteringSize - 1);
    float side_of = clamp(uv.x * 2 - 1, -1, 1), mu = side_of * abs(side_of), r = kGround + clamp(uv.y * (kTop - kGround), 0.01, kTop - kGround - 0.01);
    float3 sun = float3(sqrt(max(1 - mu * mu, 0)), mu, 0);
    const uint side = 8;
    float3 light = 0, transfer = 0;
    for (uint i = 0; i < side * side; ++i)
    {
        float z = 1 - 2 * (i / side + 0.5) / side, phi = 2 * kPi * (i % side + 0.5) / side, s = sqrt(1 - z * z);
        March m = march(r, float3(s * cos(phi), z, s * sin(phi)), sun, 24, true);
        light += m.light / (side * side);
        transfer += m.transfer / (side * side);
    }
    params.target.Store(id.xy, float4(sqrt(sqrt(light / (1 - transfer))), 1));
}

[shader("compute")][numthreads(8, 8, 1)]
void panorama(uint3 id : SV_DispatchThreadID)
{
    float azimuth, elevation;
    id.y += params.first_row;
    panorama_direction(id.xy / (kPanoramaSize - 1), azimuth, elevation);
    float3 sun = float3(length(params.sun.xz), params.sun.y, 0);
    float3 direction = float3(cos(elevation) * cos(azimuth), sin(elevation), cos(elevation) * sin(azimuth));
    March m = march(kGround + kEyeHeight, direction, sun, 48, false);
    params.target.Store(id.xy, float4(m.light * params.sun.w, 1));
}
