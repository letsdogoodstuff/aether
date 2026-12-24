// Directional albedo of the reflection by cosine (x) and roughness (y), as scale and bias of f0. That split is B. Karis's, "Real Shading in
// Unreal Engine 4" (SIGGRAPH 2013 course notes); the sum here is our own, over visible normals and the masking of brdf.slang.
import common;
import brdf;

struct Params { WTexture2D<float2> target; }
ParameterBlock<Params> params;

[shader("compute")][numthreads(8, 8, 1)]
void brdf_table(uint3 id : SV_DispatchThreadID)
{
    float n_dot_v = max(id.x / float(kTableSize - 1), 1e-3), roughness = max(id.y / float(kTableSize - 1), kMinRoughness);
    float alpha = roughness * roughness, alpha2 = alpha * alpha;
    float3 v = float3(sqrt(1 - n_dot_v * n_dot_v), 0, n_dot_v);
    const uint count = 2048;
    float2 sum = 0;
    for (uint i = 0; i < count; ++i)
    {
        float2 u = float2(frac(0.5 + i * 0.7548776662), frac(0.5 + i * 0.5698402910));
        float3 h = sample_visible_normal(v, alpha, u);
        float3 l = reflect(-v, h);
        if (l.z <= 0) continue;
        // Everything but masking of the light cancels: weight = F * G2 / G1.
        float g2_g1 = 4 * n_dot_v * l.z * smith_v(n_dot_v, l.z, alpha2) / smith_g1(n_dot_v, alpha2);
        float x = 1 - saturate(dot(v, h)), f = x * x * x * x * x;
        sum += float2(1 - f, f) * g2_g1;
    }
    params.target.Store(id.xy, sum / count);
}
