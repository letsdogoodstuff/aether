// Removes the noise that is left where the average is still young, or the lobe so wide that single rays differ much. Mirrors pass
// through unchanged.
import gi_math;
import refl;

ParameterBlock<Refl> refl;

[shader("compute")][numthreads(8, 8, 1)]
void filter(uint group : SV_GroupID, uint2 local : SV_GroupThreadID)
{
    uint2 pixel = tile_corner(refl.tiles[group]) + local;
    if (any(pixel >= refl.size)) return;
    Pixel p = read_pixel(refl, pixel);
    if (!p.valid() || ray_share(refl, p.roughness) <= 0) return;  // refl_rough does these
    float4 own = refl.history[pixel];
    // A rough second hit in a mirror already has its own filter.
    bool sharp = p.roughness <= kSharp, scattered = (refl.traced_ray[pixel].y >> 16 & kRayRough) != 0;
    // A polished surface may still spread a distant reflection over several pixels.
    // Leave an actual mirror alone. Below kSharp the samples at the first hit
    // are otherwise independent, so share only a small, fixed neighborhood.
    static const float kMirror = 0.055;
    bool polished = sharp ? !scattered : p.roughness < rays_only(refl);
    if ((polished && p.roughness <= kMirror) || (refl.flags & kUseFilter) == 0) { refl.result_out[pixel] = float4(own.rgb, 1); return; }
    float4 trend = refl.trend[pixel];
    // The deviation of the average: of single frames, less the more frames are in it.
    float noise = trend.y / sqrt(max(own.w, 1)), brightness = luminance(own.rgb), relative = noise / max(brightness, 1e-4);
    float blurred = lobe_blur(refl, p, trend.z);
    float local_radius = min(0.45 * blurred, 2.25) * smoothstep(kMirror, 0.085, p.roughness);
    float radius = sharp ? (polished ? local_radius : 3) : min(0.6 * blurred, 20);
    radius *= saturate(relative * 10);
    // The first bright ray after a change can have a low estimated deviation.
    if (polished) radius = max(radius, 0.8 * local_radius);
    float3 sum = own.rgb;
    float weight = 1;
    if (radius >= (polished ? 0.5 : 1))
    {
        float turn = 2 * kPi * gradient_noise(pixel, refl.frame + 17);
        static const uint kTaps = 8;
        for (uint i = 0; i < kTaps; ++i)
        {
            int2 q;
            // Keep the whole 3x3 footprint for a narrow lobe. As it widens,
            // keep the four direct neighbors and use the other four taps farther out.
            bool nearby = polished && (sharp || i < 4);
            if (nearby)
            {
                uint cell = sharp ? i + uint(i >= 4) : 2 * i + 1;  // skip the centre, whose sample is already in sum
                q = int2(pixel) + int2(cell % 3, cell / 3) - 1;
            }
            else
            {
                float reach = radius * sqrt((i + 0.5) / kTaps), angle = turn + i * 2.39996323;
                q = int2(pixel) + int2(round(float2(cos(angle), sin(angle)) * reach));
            }
            if (any(q < 0) || any(q >= int2(refl.size))) continue;
            Near n = Near(refl.packed[q]);
            if (n.along <= 0 || (n.roughness >= probes_only(refl) && is_soft(refl, q))) continue;
            if (polished && n.roughness <= kMirror) continue;
            if (sharp && scattered && (refl.traced_ray[q].y >> 16 & kRayRough) == 0) continue;
            float3 position = refl.view.eye.xyz + refl.view.across(float2(q) + 0.5 + refl.jitter, refl.size) * n.along;
            float4 v = refl.history[q];
            float w = fade(dot(position - p.position, p.normal), 0.01 * p.along) * facing_alike(dot(n.normal, p.normal), 0.9) * saturate(1 - abs(n.roughness - p.roughness) * 8);
            if (nearby)
            {
                // Reflection directions separate twice as fast as the normals.
                // Avoid mixing even small changes of slope across a puddle.
                float2 d = float2(q) - float2(pixel);
                w *= smoothstep(0.5, 1.35, radius) * exp2(-dot(d, d) / min(radius, 2.25)) * saturate(1 - 150 * (1 - dot(n.normal, p.normal)));
            }
            // The noisier of the two decides, so that both take from each other alike: else rare bright pixels only lose light.
            float there = luminance(v.rgb), tolerance = 2.5 * max(noise, refl.trend[q].y / sqrt(max(v.w, 1))) + 0.01 * max(brightness, there);
            // A one-pixel outlier may fall outside the estimated range of both samples.
            if (nearby) tolerance = max(tolerance, 0.86 * max(brightness, there));
            float age = v.w / max(own.w, 1);
            if (nearby) age += 0.5 * saturate(v.w);
            w *= exp2(-square((there - brightness) / max(tolerance, 1e-7))) * saturate(age);
            sum += v.rgb * w;
            weight += w;
        }
    }
    refl.result_out[pixel] = float4(sum / weight, 1);
}
