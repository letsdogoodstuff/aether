// Water is lit by few cells of the cache and mirrors by one ray, and no filter for opaque surfaces sees it. So it remembers both, at its
// own place in the picture before. That place is found by the motion of the surface, and what is there counts if it is about as far away.
// Rays are saved by it too: what shades the light inside the water is not asked at every pixel in every picture.
// Threads next to each other wait for the slowest of them, so a pass that skips pixels gives each thread several, and one ray.
module water_memory;
import common;

// A distance to 1 or 2 % and a number of pictures, up to 60, in 15 bits, so that they also fit a half float.
public uint pack_age(float along, float count) { return uint(clamp(count, 1, 60) + 1) << 9 | uint(clamp((log2(max(along, 1e-3)) + 4) * 32, 0, 511)); }
public float age_of(uint v) { return max(float(v >> 9), 1) - 1; }
public float distance_from(uint v) { return exp2((float(v & 511) + 0.5) / 32 - 4); }
// A color with one exponent for all three. Rounded up or down by chance, as what a picture adds is less than a step.
public uint pack_light(float3 light, float u)
{
    float most = max(max(light.r, light.g), max(light.b, 1e-6));
    int e = clamp(int(floor(log2(most))) + 1, -14, 17);  // most < 2^e, so up to 130000 nits
    uint3 v = uint3(min(floor(max(light, 0) * exp2(float(9 - e)) + u), 511));
    return v.x | v.y << 9 | v.z << 18 | uint(e + 14) << 27;
}
public float3 unpack_light(uint v) { return float3(v & 511, v >> 9 & 511, v >> 18 & 511) * exp2(float(int(v >> 27) - 14 - 9)); }
// A direction to half a degree.
public uint pack_slope(float3 n)
{
    uint v = pack_normal(n);
    return (v & 0xFFFF) >> 8 | v >> 24 << 8;
}
public float3 unpack_slope(uint v) { return unpack_normal((v & 0xFF) << 8 | 0x80 | (v >> 8 & 0xFF) << 24 | 0x800000); }

// In Layer.matt, beside the share of the light.
public static const uint kShare = (1u << 30) - 1, kIsWater = 1u << 30;
public static const uint kCarries = 1u << 31;  // the motion in Layer.nearest is that of what flows there, and not of the surface, which stands still
// The motion of the surface at a pixel. `matt`, `motion`: as they are in the layer.
public float2 surface_motion(Frame frame, uint2 pixel, float3 position, uint matt, uint motion)
{
    if ((matt & kCarries) == 0) return unpack_motion(motion);
    float4 clip = mul(float4(position, 1), frame.previous_clip_from_world);
    return (clip.xy / max(clip.w, 1e-6) * float2(0.5, -0.5) + 0.5) * float2(frame.size) - 0.5 - frame.jitter - float2(pixel);
}

public struct Kept { public float3 light; public float count, weight; }
// Where the surface at a pixel was in the picture before, and how far away. False if that is not known.
public struct Then { public float2 at; public float along, slack; }
public bool then(Frame frame, uint2 pixel, float2 motion, float3 position, float n_dot_v, out Then t)
{
    float4 clip = mul(float4(position, 1), frame.previous_clip_from_world);
    t.at = float2(pixel) + motion;
    t.along = clip.w > 1e-6 ? frame.distance(clip.z / clip.w) : 0;
    t.slack = (0.03 + 0.03 / max(n_dot_v, 0.05)) * t.along;  // as far as neighbours on a surface seen at that angle can be apart
    return clip.w > 1e-6;
}
public Kept recall_light(Texture2D<float4> old, uint2 size, Then t)
{
    Kept o = {};
    float2 corner = floor(t.at), f = t.at - corner;
    for (uint i = 0; i < 4; ++i)
    {
        int2 step = int2(i & 1, i >> 1), q = int2(corner) + step;
        if (any(q < 0) || any(q >= int2(size))) continue;
        float2 w2 = lerp(1 - f, f, float2(step));
        float w = w2.x * w2.y;
        float4 v = old.Load(int3(q, 0));
        uint age = f32tof16(v.a);
        if (w < 1e-3 || age_of(age) <= 0 || abs(distance_from(age) - t.along) > t.slack) continue;
        o.light += v.rgb * w;
        o.count += age_of(age) * w;
        o.weight += w;
    }
    if (o.weight > 0) { o.light /= o.weight; o.count /= o.weight; }
    return o;
}
// Whether something nearer was in front of it then.
public bool was_covered(Texture2D<float4> old, uint2 size, Then t)
{
    int2 q = int2(round(t.at));
    if (any(q < 0) || any(q >= int2(size))) return false;
    uint age = f32tof16(old.Load(int3(q, 0)).a);
    return age_of(age) > 0 && distance_from(age) < t.along - 2 * t.slack;
}
// As it is remembered. Between two neighbouring half floats by chance, as what a picture adds is less than a step.
public float4 keep_light(float3 light, float along, float count, float u)
{
    float3 step = asfloat(max(asuint(light) & 0x7F800000, 0x38800000)) / 1024;
    return float4(floor(light / step + u) * step, f16tof32(pack_age(along, count)));
}
// Which pixel of a square of four has its turn.
public uint2 turn_of_four(uint frame)
{
    static const uint2 order[4] = { uint2(0, 0), uint2(1, 1), uint2(1, 0), uint2(0, 1) };
    return order[frame & 3];
}
// The number of a ray for sample_2d, for what is asked by turns, once in four pictures. Every fourth number of that sequence is almost the
// same (0.02 apart), so the light would waver slowly for hundreds of pictures. These follow each other, and differ for pixels that ask in
// every picture at first.
public uint number_by_turns(uint frame) { return (frame >> 2) + (frame & 3) * 1021; }
public static const float kLitEnough = 4;  // so many rays are remembered of what sun and lamps send into the water; more in half shadows, see lamps_in_water
public float2 unpack_motion(uint v) { return float2(f16tof32(v & 0xFFFF), f16tof32(v >> 16)); }
