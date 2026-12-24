// Radiance mode: the light that global illumination and reflections gathered, as a surface sends it on to the eye.
module bounced_light;
import common;
import brdf;

// What is at a pixel, for both.
public Surface surface_at(Frame frame, uint2 pixel, float depth, uint normal, float3 albedo, float3 rm, Texture2D<float2> brdf_table, SamplerState clamped)
{
    float2 at = frame.sample_point(pixel);
    float3 v = normalize(-frame.view_direction(at));
    return make_surface(frame.position(at, frame.distance(depth)), unpack_normal(normal), v, albedo, rm.y, rm.x, brdf_table, clamped);
}
// around: irradiance / pi in nits, times the material's occlusion. reflected: mean radiance in the lobe of the reflection.
public float3 bounced_light(Surface s, float3 around, float3 reflected, float exposure) { return min((s.diffuse * around + s.reflectance * reflected) * exposure, 65000); }
// Cavities of the material that no ray sees hide a part of the lobe, as in ambient.slang (Lagarde and de Rousiers 2014, listing 26).
public float open_share(Surface s, float occlusion) { return saturate(pow(s.n_dot_v + occlusion, exp2(-16 * s.alpha - 1)) - 1 + occlusion); }
