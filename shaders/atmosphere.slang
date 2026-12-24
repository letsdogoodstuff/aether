// Earth's atmosphere: Rayleigh and Mie scattering and ozone, with the profiles of Bruneton and Neyret (2008, 2017) and
// the multiple-scattering approximation of Hillaire (EGSR 2020). Lengths are kilometres.
//
// The coefficients of clean air are the published ones, for 680, 550 and 440 nm (Hillaire 2020, table 1:
// https://sebh.github.io/publications/egsr2020.pdf), taken as red, green and blue. That is a choice of looks: Unreal documents the
// same, and its orange evenings are the aim. The spectra integrated to linear Rec. 709 would be 7.182, 13.736 and 32.225 for the air and
// 2.488, 1.794 and 0 for ozone; a sun 4 degrees up is then a third less red and rather yellow. tests/render/sky_reference.py has both.
//
// Haze scatters mostly forwards, and light that it only turns a little is not lost to the beam. The part g^2 of what it
// scatters counts as not scattered (Joseph, Wiscombe and Weinman 1976), while light scattered once keeps its exact pattern
// (Nakajima and Tanaka 1988). tests/render/sky_photons.py follows photons through the same air: this sky is 6 % off on
// average (root mean square), against 12 % without, which had up to a third too little blue near the horizon.
module atmosphere;
import common;

public static const float kGround = 6360, kTop = 6460;
// The sky is that seen from 100 m up. On a perfectly flat ground the horizon would be only 5 km away and quite sharp;
// real land, with hills and trees, is seen as far as here, and fades into the haze.
public static const float kEyeHeight = 0.1;
// Pale ground, as in Unreal's default sky, whose editor shows 170 of 255 in sRGB. Over dry grass and soil (0.20, 0.18, 0.14) the sky is 0.25 to 0.29 stops darker.
public static const float3 kGroundAlbedo = float3(0.402, 0.402, 0.402);
public static const float3 kRayleigh = float3(5.802e-3, 13.558e-3, 33.1e-3);
// Haze falls with wavelength to the power 1.3: extinction at the same three wavelengths, per that at 550 nm. How much there is, per km
// at the ground, is `haze` in what follows, from SkyLight.visual_range. At 54 km that is an optical depth of 0.07, and the sky gives
// level ground 0.155, 0.171 and 0.219 of the sun's light with the sun at 90, 60 and 40 degrees (tests/render/sky_test.cpp).
// The IES clear sky, an average of measured ones, has 0.158, 0.176 and 0.224. The default, 215 km, is an optical depth of 0.0053,
// close to clean air, which gives about half as much light from the sky.
public static const float3 kHaze = float3(0.759, 1, 1.337);
static const float kMieAlbedo = 0.92, kMieG = 0.76;
static const float3 kOzone = float3(0.650e-3, 1.881e-3, 0.085e-3);

static const float kForward = kMieG * kMieG;  // the share that counts as not scattered

public struct Medium
{
    public float3 rayleigh, mie;  // light scattered once
    public float3 again;          // what scatters light in all directions alike, for light that arrives from everywhere
    public float3 extinction;     // without what haze scatters forwards. Things seen through the air lose all of it: air.slang
    public float3 forward;        // the rest of it
}
public Medium medium(float height, float haze)
{
    height = max(height, 0);
    float r = exp(-height / 8), m = haze * exp(-height / 1.2), o = max(0, 1 - abs(height - 25) / 15);
    Medium x;
    x.rayleigh = kRayleigh * r;
    x.mie = kMieAlbedo * kHaze * m;
    x.again = x.rayleigh + x.mie * (1 - kForward);
    x.forward = x.mie * kForward;
    x.extinction = x.rayleigh + kHaze * m - x.forward + kOzone * o;
    return x;
}
public float rayleigh_phase(float c) { return 3 / (16 * kPi) * (1 + c * c); }
public float mie_phase(float c)
{
    float g = kMieG, g2 = g * g;
    return 3 / (8 * kPi) * (1 - g2) * (1 + c * c) / ((2 + g2) * pow(max(1 + g2 - 2 * g * c, 1e-4), 1.5));
}

// Distance from a point at radius r to a sphere, along a direction with cosine mu to the vertical; negative: no hit.
public float to_top(float r, float mu) { return -r * mu + sqrt(max(0, r * r * (mu * mu - 1) + kTop * kTop)); }
public float to_ground(float r, float mu)
{
    float d = r * r * (mu * mu - 1) + kGround * kGround;
    return mu < 0 && d >= 0 ? max(0, -r * mu - sqrt(d)) : -1;
}

// Transmittance to space, tabulated by horizon distance (Bruneton).
public float2 transmittance_uv(float r, float mu)
{
    float h = sqrt(kTop * kTop - kGround * kGround), rho = sqrt(max(0, r * r - kGround * kGround));
    float near = kTop - r, far = rho + h;
    return float2(saturate((to_top(r, mu) - near) / max(far - near, 1e-6)), saturate(rho / h));
}
public void transmittance_point(float2 uv, out float r, out float mu)
{
    float h = sqrt(kTop * kTop - kGround * kGround), rho = h * uv.y;
    r = sqrt(rho * rho + kGround * kGround);
    float near = kTop - r, far = rho + h, d = near + uv.x * (far - near);
    mu = d <= 0 ? 1 : clamp((h * h - rho * rho - d * d) / (2 * r * d), -1, 1);
}
public float2 texel_uv(float2 uv, float2 size) { return (uv * (size - 1) + 0.5) / size; }

public static const float2 kTransmittanceSize = float2(256, 64);
// Multiple scattering, by the sun's cosine, finer near the horizon, and height. It falls a millionfold in twilight, so its
// fourth root is stored: half floats hold that, and it is straighter between the samples.
public static const float2 kScatteringSize = float2(64, 32);
public float2 scattering_uv(float mu, float height) { return float2(0.5 + 0.5 * sign(mu) * sqrt(abs(mu)), saturate(height / (kTop - kGround))); }
public float3 scattering_at(Texture2D<float4> table, SamplerState clamped, float mu, float height)
{
    float3 root = table.SampleLevel(clamped, texel_uv(scattering_uv(mu, height), kScatteringSize), 0).rgb;
    return root * root * root * root;
}
// The narrow peak of haze's pattern around the sun: what is more than the wide pattern that scaling leaves. Light in it has to
// lose all that haze scatters, because what is scattered forwards again leaves the peak. Counting that as not scattered made
// the sky above a sun 2 degrees high up to half too bright.
public float mie_peak(float c)
{
    float g = kMieG / (1 + kMieG);
    return max(mie_phase(c) - (1 - kForward) * (1 - g * g) / (4 * kPi * pow(1 + g * g - 2 * g * c, 1.5)), 0);
}
// Alpha: what haze scatters forwards on the way, in green; the other channels follow from its power of the wavelength.
public float4 stored_transmittance(float3 depth, float forward) { return float4(exp(-depth), exp(-forward)); }
public void sun_transmittance_parts(Texture2D<float4> table, SamplerState clamped, float r, float mu, out float3 scaled, out float3 whole)
{
    scaled = whole = 0;
    if (to_ground(r, mu) >= 0) return;
    float4 t = table.SampleLevel(clamped, texel_uv(transmittance_uv(r, mu), kTransmittanceSize), 0);
    scaled = t.rgb;
    whole = t.rgb * pow(max(t.a, 1e-6), kHaze / kHaze.y);
}
public float3 sun_transmittance(Texture2D<float4> table, SamplerState clamped, float r, float mu)
{
    if (to_ground(r, mu) >= 0) return 0;
    return table.SampleLevel(clamped, texel_uv(transmittance_uv(r, mu), kTransmittanceSize), 0).rgb;
}

// The panorama of the sky: x is the angle from the sun's azimuth, y the elevation, finer near the horizon.
public static const float2 kPanoramaSize = float2(256, 512);
public float2 panorama_uv(float3 direction, float3 sun)
{
    float2 d = direction.xz, s = sun.xz;
    float dl = length(d), sl = length(s);
    float c = dl > 1e-6 && sl > 1e-6 ? clamp(dot(d, s) / (dl * sl), -1, 1) : 1;
    float e = asin(clamp(direction.y, -1, 1)) / (kPi / 2);
    return float2(acos(c) / kPi, 0.5 + 0.5 * sign(e) * sqrt(abs(e)));
}
public void panorama_direction(float2 uv, out float azimuth, out float elevation)
{
    azimuth = uv.x * kPi;
    float t = uv.y * 2 - 1;
    elevation = sign(t) * t * t * (kPi / 2);
}
