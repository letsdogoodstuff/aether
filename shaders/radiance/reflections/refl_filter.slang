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
    // A mirror needs no filter, but rough surfaces seen in it do: a single ray went on from there.
    bool sharp = p.roughness <= kSharp, scattered = (refl.traced_ray[pixel].y >> 16 & kRayRough) != 0;
    if ((sharp && !scattered) || (refl.flags & kUseFilter) == 0) { refl.result_out[pixel] = float4(own.rgb, 1); return; }
    float4 trend = refl.trend[pixel];
    // The deviation of the average: of single frames, less the more frames are in it.
    float noise = trend.y / sqrt(max(own.w, 1)), brightness = luminance(own.rgb), relative = noise / max(brightness, 1e-4);
    float blurred = lobe_blur(refl, p, trend.z);
    float radius = (sharp ? 3 : min(0.6 * blurred, 20)) * saturate(relative * 10);
    float3 sum = own.rgb;
    float weight = 1;
    if (radius >= 1)
    {
        float turn = 2 * kPi * gradient_noise(pixel, refl.frame + 17);
        static const uint kTaps = 8;
        for (uint i = 0; i < kTaps; ++i)
        {
            float reach = radius * sqrt((i + 0.5) / kTaps), angle = turn + i * 2.39996323;
            int2 q = int2(pixel) + int2(round(float2(cos(angle), sin(angle)) * reach));
            if (any(q < 0) || any(q >= int2(refl.size))) continue;
            Near n = Near(refl.packed[q]);
            if (n.along <= 0 || (sharp && (refl.traced_ray[q].y >> 16 & kRayRough) == 0) || (n.roughness >= kProbesOnly && is_soft(refl, q))) continue;
            float3 position = refl.view.eye.xyz + refl.view.across(float2(q) + 0.5 + refl.jitter, refl.size) * n.along;
            float off = abs(dot(position - p.position, p.normal)) / (0.005 * p.along);
            float4 v = refl.history[q];
            float w = exp2(-off * off) * square(saturate(dot(n.normal, p.normal) * 10 - 9)) * saturate(1 - abs(n.roughness - p.roughness) * 8);
            // The noisier of the two decides, so that both take from each other alike: else rare bright pixels only lose light.
            float there = luminance(v.rgb), tolerance = 2.5 * max(noise, refl.trend[q].y / sqrt(max(v.w, 1))) + 0.01 * max(brightness, there);
            w *= exp2(-square((there - brightness) / tolerance)) * saturate(v.w / max(own.w, 1));
            sum += v.rgb * w;
            weight += w;
        }
    }
    refl.result_out[pixel] = float4(sum / weight, 1);
}
