// The surface model: GGX with height-correlated Smith masking for reflection, compensated for multiple scattering,
// over a Lambert base that receives what reflection leaves. White surfaces return all light.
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
    public float3 f0;
    public float3 compensation;  // multiplies single-scattering reflection
    public float3 reflectance;   // directional albedo of the reflection, compensated
    public float3 diffuse;       // albedo of the base layer
}

// `table` holds the scale and bias of f0 for the directional albedo of single scattering.
public Surface make_surface(float3 position, float3 normal, float3 view, float3 base_color, float metallic, float roughness, Texture2D<float2> table, SamplerState clamped)
{
    Surface s;
    s.position = position;
    s.normal = normal;
    s.view = view;
    s.n_dot_v = clamp(dot(normal, view), 1e-3, 1);
    s.roughness = max(roughness, kMinRoughness);
    s.alpha = s.roughness * s.roughness;
    s.f0 = lerp(float3(0.04), base_color, metallic);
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

// Reflection for one light direction, without the cosine. `widen` is added to alpha squared for lights with an extent;
// the lobe stays normalised, so the energy does not change.
public float3 specular(Surface s, float3 l, float widen = 0)
{
    float n_dot_l = dot(s.normal, l);
    if (n_dot_l <= 0) return 0;
    float3 h = normalize(s.view + l);
    float a2 = s.alpha * s.alpha;
    return fresnel(s.f0, dot(s.view, h)) * (ggx_d(s.normal, h, min(a2 + widen, 1)) * smith_v(s.n_dot_v, n_dot_l, a2)) * s.compensation;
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
