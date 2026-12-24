// The surface model: GGX with height-correlated Smith masking for reflection, compensated for multiple scattering,
// over a Lambert base that receives what reflection leaves. White surfaces return all light.
//
// Lobe, masking and the compensation 1 + f0 (1/r - 1) are written after the documentation of Filament (https://google.github.io/filament/
// Filament.md.html, "Specular BRDF" and "Energy loss in specular reflectance"), which names E. Heitz (JCGT 2014) for the masking. The split of
// the table is that of B. Karis, see brdf_table.slang. Visible normals are drawn as in J. Dupuy and A. Benyoub, "Sampling Visible GGX Normals
// with Spherical Caps" (HPG 2023, https://arxiv.org/abs/2306.05044).
module brdf;
import common;

public static const uint kTableSize = 64;
public static const float kMinRoughness = 0.045;  // below it the highlight of a point light is thinner than float allows

public struct Surface
{
    public float3 position;
    public float3 normal;
    public float3 view;       // towards the eye
    public float n_dot_v;
    public float roughness;   // perceptual
    public float alpha;       // roughness squared
    public float turns;       // how far the normal turns within the pixel, on the scale of alpha squared; for the highlight of direct light
    public float3 f0;
    public float3 compensation;  // multiplies single-scattering reflection
    public float3 reflectance;   // directional albedo of the reflection, compensated
    public float3 diffuse;       // albedo of the base layer
}

// How `turns` is stored, in 8 bits: small values need the finer steps. The limit, reached by balls of 6 pixels radius, is a core as wide as
// that of roughness 0.38, so that normal maps do not turn matt.
static const float kTurnsMost = 0.02;
public float pack_turns(float turns) { return sqrt(sqrt(saturate(turns / kTurnsMost))); }
public float unpack_turns(float stored) { return stored * stored * stored * stored * kTurnsMost; }

// `table` holds the scale and bias of f0 for the directional albedo of single scattering.
public Surface make_surface(float3 position, float3 normal, float3 view, float3 base_color, float metallic, float roughness, Texture2D<float2> table, SamplerState clamped, float dielectric = 0.04)
{
    Surface s;
    s.position = position;
    s.normal = normal;
    s.view = view;
    s.n_dot_v = clamp(dot(normal, view), 1e-3, 1);
    s.roughness = max(roughness, kMinRoughness);
    s.alpha = s.roughness * s.roughness;
    s.turns = 0;
    s.f0 = lerp(float3(dielectric), base_color, metallic);
    float2 ab = table.SampleLevel(clamped, (float2(s.n_dot_v, s.roughness) * (kTableSize - 1) + 0.5) / kTableSize, 0);
    s.compensation = 1 + s.f0 * (1 / max(ab.x + ab.y, 1e-3) - 1);
    s.reflectance = min((s.f0 * ab.x + ab.y) * s.compensation, 1);
    s.diffuse = base_color * (1 - metallic) * (1 - s.reflectance);
    return s;
}

public float ggx_d(float3 n, float3 h, float alpha2)
{
    // sin^2 from the cross product keeps precision near the peak.
    float3 c = cross(n, h);
    float n_dot_h = dot(n, h);
    float k = dot(c, c) + n_dot_h * n_dot_h * alpha2;
    return alpha2 / (kPi * k * k);
}
// GGX as a pixel sees it in which the normal turns by `turns`: what lies in a core as wide as the pixel is spread evenly over it, by a
// Gaussian in the slope, and the rest stays. Were all of it made wider, its long tails would turn the sun on a small ball from a point
// into a patch. The light in the core is 1 - x e^x E1(x) for x = alpha2 / turns; E1 after Abramowitz and Stegun, 5.1.53 and 5.1.54.
float ggx_in_pixel(float3 n, float3 h, float alpha2, float turns)
{
    float d = ggx_d(n, h, alpha2);
    if (turns <= 0) return d;
    float3 c = cross(n, h);
    float n_dot_h = dot(n, h), cos2 = n_dot_h * n_dot_h, core = exp(-dot(c, c) / (cos2 * turns)), x = alpha2 / turns;
    float inside = x < 1 ? 1 - x * exp(x) * (-log(x) - 0.57721566 + x * (0.99999193 + x * (-0.24991055 + x * (0.05519968 + x * (-0.00976004 + x * 0.00107857)))))
                         : (0.995924 * x + 1.430913) / (x * x + 3.330657 * x + 1.681534);
    return d * (1 - core) + inside * core / (kPi * turns * cos2 * cos2);
}
// Smith masking and shadowing divided by 4 n.l n.v.
public float smith_v(float n_dot_v, float n_dot_l, float alpha2)
{
    float a = n_dot_l * sqrt(n_dot_v * n_dot_v * (1 - alpha2) + alpha2);
    float b = n_dot_v * sqrt(n_dot_l * n_dot_l * (1 - alpha2) + alpha2);
    return 0.5 / (a + b);
}
public float smith_g1(float n_dot_x, float alpha2) { return 2 * n_dot_x / (n_dot_x + sqrt(alpha2 + (1 - alpha2) * n_dot_x * n_dot_x)); }
public float3 fresnel(float3 f0, float v_dot_h)
{
    float x = 1 - saturate(v_dot_h), x2 = x * x;
    return f0 + (1 - f0) * (x2 * x2 * x);
}

// Reflection for one light direction, without the cosine. `turns`: see Surface. `widen` is added to alpha squared for lights with an extent;
// the lobe stays normalised, so the energy does not change. Widening the lobe by the light is the "specular D modification" in B. Karis, "Real
// Shading in Unreal Engine 4" (SIGGRAPH 2013 course notes, equation 10), which adds radius / (2 distance) to alpha. Here the squares are added:
// for a disk of angular radius r, alpha^2 + r^2 / 4 is exactly the peak of the mean over it where one looks from straight above.
// Known limit: from the side the disk is wider among the half vectors across the plane of view and light, so the highlight of a lamp that is large
// beside the lobe is too narrow and too bright, 1.4 to 1.9 times at 60 degrees and 2 to 4 times at 75.
public float3 specular(Surface s, float3 l, float widen = 0, float turns = 0)
{
    float n_dot_l = dot(s.normal, l);
    if (n_dot_l <= 0) return 0;
    float3 h = normalize(s.view + l);
    float a2 = s.alpha * s.alpha;
    return fresnel(s.f0, dot(s.view, h)) * (ggx_in_pixel(s.normal, h, min(a2 + widen, 1), turns) * smith_v(s.n_dot_v, n_dot_l, a2)) * s.compensation;
}
public float3 evaluate(Surface s, float3 l) { return s.diffuse / kPi + specular(s, l); }

// A half vector distributed as the normals visible from `v`; both in the tangent frame.
public float3 sample_visible_normal(float3 v, float alpha, float2 u)
{
    float3 vh = normalize(float3(alpha * v.xy, v.z));
    float phi = 2 * kPi * u.x;
    float z = (1 - u.y) * (1 + vh.z) - vh.z;  // on the spherical cap that `v` sees
    float r = sqrt(saturate(1 - z * z));
    float3 h = float3(r * cos(phi), r * sin(phi), z) + vh;
    return normalize(float3(alpha * h.xy, max(h.z, 1e-6)));
}
// Density of the reflected direction for a half vector from sample_visible_normal.
public float visible_normal_pdf(float n_dot_v, float d, float alpha2) { return smith_g1(n_dot_v, alpha2) * d / (4 * n_dot_v); }
