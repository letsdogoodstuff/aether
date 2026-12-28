// Directions, spherical harmonics, sampling and noise for the realtime GI passes. No resources.
module gi_math;

public static const float kPi = 3.14159265358979;

public float square(float v) { return v * v; }
public float luminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
float sign_of(float v) { return v < 0 ? -1.0 : 1.0; }

// The motion buffer gives a position in the old picture but no depth. Normally
// we project a stationary surface. A rider and the surface can also translate
// together. Test that second projection only where the first misses by several
// pixels, and require agreement with the measured motion within one pixel.
// Multiplying a direction (w=0) removes translation but keeps any turn of the
// head. The usual depth, normal and material tests still apply at the old tap.
public float history_depth(float3 world_fixed, float2 measured, float3 from_eye, float4x4 previous_clip, uint2 size)
{
    if (all(abs(world_fixed.xy - measured) <= 2)) return world_fixed.z;
    float4 c = mul(float4(from_eye, 0), previous_clip);
    float2 carried = (float2(c.x, -c.y) / max(c.w, 1e-6) * 0.5 + 0.5) * float2(size);
    return c.w > 1e-6 && all(abs(carried - measured) < 1) ? c.w : world_fixed.z;
}

// ---- Do two points lie on the same surface? The widths and how they were chosen: docs/architecture/radiance.md, "Same surface".

// 1 at no distance, 0.56 at half the width, 0 from the width on, without a kink at either end (Tukey's biweight; Beaton and Tukey 1974).
public float fade(float distance, float width) { return square(saturate(1 - square(distance / width))); }
// The same curve over the straight line between two unit normals: 0 where their cosine is `least`. Written out, the roots cancel.
public float facing_alike(float cosine, float least) { return square(saturate((cosine - least) / (1 - least))); }

// ---- Octahedral map with equal areas (Clarberg 2008): every texel covers the same solid angle, so a plain mean over
// texels is an integral over directions, and a uniform point in a texel is a uniform direction in its solid angle.

public float3 oct_decode(float2 p)  // [0,1]^2
{
    float2 s = p * 2 - 1, a = abs(s);
    float inside = 1 - (a.x + a.y);
    float r = 1 - abs(inside);
    float phi = (r == 0 ? 1.0 : (a.y - a.x) / r + 1) * (kPi / 4);
    float across = r * sqrt(max(0.0, 2 - r * r));
    return float3(sign_of(s.x) * cos(phi) * across, sign_of(s.y) * sin(phi) * across, sign_of(inside) * (1 - r * r));
}
public float2 oct_encode(float3 d)  // unit vector
{
    float2 a = abs(d.xy);
    float r = sqrt(max(0.0, 1 - abs(d.z)));
    float turn = a.x == 0 && a.y == 0 ? 0.0 : atan2(a.y, a.x) * (2 / kPi);
    float2 p = float2(r - turn * r, turn * r);
    if (d.z < 0) p = 1 - p.yx;
    return float2(sign_of(d.x) * p.x, sign_of(d.y) * p.y) * 0.5 + 0.5;
}
// The texel that continues the map beyond an edge, for coordinates up to one map size outside.
public int2 oct_wrap(int2 t, int size)
{
    if (t.x < 0 || t.x >= size) t = int2(t.x < 0 ? -1 - t.x : 2 * size - 1 - t.x, size - 1 - t.y);
    if (t.y < 0 || t.y >= size) t = int2(size - 1 - t.x, t.y < 0 ? -1 - t.y : 2 * size - 1 - t.y);
    return t;
}

// Unit vector in 32 bits, by the ordinary octahedral map; the format of the G-buffer (shaders/common.slang).
public uint pack_normal(float3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    float2 e = n.xy;
    if (n.z < 0) e = (1 - abs(n.yx)) * float2(sign_of(n.x), sign_of(n.y));
    uint2 q = uint2(int2(round(clamp(e, -1, 1) * 32767.0)) + 32768);
    return q.x | q.y << 16;
}
public float3 unpack_normal(uint v)
{
    float2 e = (float2(v & 0xFFFF, v >> 16) - 32768.0) / 32767.0;
    float3 n = float3(e, 1 - abs(e.x) - abs(e.y));
    float t = saturate(-n.z);
    n.xy += float2(n.x >= 0 ? -t : t, n.y >= 0 ? -t : t);
    return normalize(n);
}

// ---- Spherical harmonics up to band 2 (9 coefficients per channel)

public struct Sh3
{
    public float3 c[9];
    public __init() { for (int i = 0; i < 9; ++i) c[i] = 0; }
}
public void sh_basis(float3 d, out float y[9])
{
    y[0] = 0.282094792;
    y[1] = 0.488602512 * d.y;
    y[2] = 0.488602512 * d.z;
    y[3] = 0.488602512 * d.x;
    y[4] = 1.092548431 * d.x * d.y;
    y[5] = 1.092548431 * d.y * d.z;
    y[6] = 0.315391565 * (3 * d.z * d.z - 1);
    y[7] = 1.092548431 * d.x * d.z;
    y[8] = 0.546274215 * (d.x * d.x - d.y * d.y);
}
// Adds `radiance` arriving from direction d over `solid_angle`.
public void sh_add(inout Sh3 sh, float3 d, float3 radiance, float solid_angle)
{
    float y[9];
    sh_basis(d, y);
    float3 v = radiance * solid_angle;
    for (int i = 0; i < 9; ++i) sh.c[i] += v * y[i];
}
// Irradiance divided by pi, for a surface facing n: what a white diffuse surface sends out. Convolution with the clamped
// cosine scales the bands by 1, 2/3 and 1/4 (Ramamoorthi and Hanrahan 2001).
public float3 sh_irradiance(Sh3 sh, float3 n)
{
    float y[9];
    sh_basis(n, y);
    float3 e = sh.c[0] * y[0];
    for (int i = 1; i < 4; ++i) e += sh.c[i] * (y[i] * (2.0 / 3));
    for (int i = 4; i < 9; ++i) e += sh.c[i] * (y[i] * 0.25);
    return max(e, 0);
}

// ---- Noise

// The output permutation of PCG (O'Neill 2014; pcg-c, MIT or Apache-2.0), as a hash.
public uint hash(uint v)
{
    v = v * 747796405u + 2891336453u;
    v = (v >> (v >> 28) + 4 ^ v) * 277803737u;
    return v >> 22 ^ v;
}
public uint hash(uint a, uint b) { return hash(a + hash(b)); }
public uint hash(uint a, uint b, uint c) { return hash(a + hash(b + hash(c))); }
public float to_unit(uint v) { return float(v >> 8) / 16777216.0; }  // [0,1)

// The R2 sequence (Roberts 2018) in 32-bit fixed point, exact for any index.
public float2 r2(uint index, uint2 start = uint2(0)) { uint2 v = start + index * uint2(3242174889u, 2447445414u); return float2(to_unit(v.x), to_unit(v.y)); }

// Owen scrambling of a bit-reversed value: the hash of Laine and Karras 2011 with the constants of Vegdahl's library sobol_burley (src/parts.rs, MIT or Apache-2.0).
public uint owen_scramble(uint v, uint seed)
{
    v ^= v * 0x3d20adea;
    v += seed;
    v *= (seed >> 16) | 1;
    v ^= v * 0x05526c56;
    v ^= v * 0x53a22864;
    return v;
}
// Point `index` of a (0,2)-sequence: Sobol's first two dimensions with Owen scrambling and a shuffled order, so different
// seeds are independent. Every aligned run of 2^k points is stratified in all elementary intervals of size 2^-k.
public float2 sobol(uint index, uint seed)
{
    index = reversebits(owen_scramble(reversebits(index), hash(seed)));
    uint x = reversebits(index), y = 0;
    for (uint v = 0x80000000u, i = index; i != 0; i >>= 1, v ^= v >> 1) if ((i & 1) != 0) y ^= v;
    x = reversebits(owen_scramble(reversebits(x), hash(seed + 1)));
    y = reversebits(owen_scramble(reversebits(y), hash(seed + 2)));
    return float2(to_unit(x), to_unit(y));
}
// Interleaved gradient noise (Jimenez 2014): neighbouring pixels differ strongly, so a small blur removes it. The step of 5.588238 pixels per frame spreads
// its values evenly over time too (Alan Wolfe, blog.demofox.org, 1 January 2022).
public float gradient_noise(uint2 pixel, uint frame)
{
    float2 p = float2(pixel) + 5.588238 * float(frame & 63);
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

// ---- Sampling

// Any right-handed basis around a unit vector (Duff et al. 2017).
public void basis(float3 n, out float3 t, out float3 b)
{
    float s = sign_of(n.z);
    float a = -1 / (s + n.z), c = n.x * n.y * a;
    t = float3(1 + s * n.x * n.x * a, s * c, -s * n.x);
    b = float3(c, s + n.y * n.y * a, -n.y);
}
public float2 sample_disk(float2 u)
{
    float r = sqrt(u.x), phi = 2 * kPi * u.y;
    return r * float2(cos(phi), sin(phi));
}
public float3 sample_cosine(float3 n, float2 u)  // density cos / pi
{
    float3 t, b;
    basis(n, t, b);
    float2 d = sample_disk(u);
    return normalize(t * d.x + b * d.y + n * sqrt(max(0.0, 1 - u.x)));
}
public float3 sample_cone(float3 axis, float cos_angle, float2 u)  // uniform in solid angle
{
    float3 t, b;
    basis(axis, t, b);
    float c = 1 - u.x * (1 - cos_angle), s = sqrt(max(0.0, 1 - c * c)), phi = 2 * kPi * u.y;
    return normalize(t * (s * cos(phi)) + b * (s * sin(phi)) + axis * c);
}

// ---- Packing

// Three half floats and one more value.
public uint2 pack_half4(float4 v) { uint4 h = f32tof16(clamp(v, -65504.0, 65504.0)); return uint2(h.x | h.y << 16, h.z | h.w << 16); }
public float4 unpack_half4(uint2 v) { return float4(f16tof32(v.x & 0xFFFF), f16tof32(v.x >> 16), f16tof32(v.y & 0xFFFF), f16tof32(v.y >> 16)); }

// Shared-exponent color: 9 bits per channel, range 2^-24 to 65408.
// Rounds to a value a half float can hold, up or down by chance, so that the mean stays. A long running average in half floats
// stops short of its goal otherwise, once its steps are smaller than the format's. `u` in [0, 1).
public float3 round_to_half(float3 v, float u)
{
    float3 unit = exp2(max(floor(log2(max(v, 1e-8))), -14) - 10);
    return min(floor(v / unit + u) * unit, 65504);
}

// Turns u into a number distributed as the linear function from a at 0 to b at 1.
public float sample_linear(float a, float b, float u)
{
    float sum = a + b;
    return sum > 0 ? saturate(u * sum / max(a + sqrt(lerp(a * a, b * b, u)), 1e-20)) : u;
}
// Likewise in the unit square, for the bilinear function with these values at (0, 0), (1, 0), (0, 1) and (1, 1).
public float2 sample_bilinear(float4 v, float2 u)
{
    float y = sample_linear(v.x + v.y, v.z + v.w, u.y);
    return float2(sample_linear(lerp(v.x, v.z, y), lerp(v.y, v.w, y), u.x), y);
}

public uint pack_rgb9e5(float3 c)
{
    c = clamp(c, 0, 65408.0);
    float m = max(c.x, max(c.y, c.z));
    if (m < 5.9604645e-8) return 0;
    int e = max(-16, int(floor(log2(m)))) + 1;
    float scale = exp2(float(9 - e));
    if (uint(floor(m * scale + 0.5)) == 512) { scale *= 0.5; ++e; }
    uint3 q = uint3(floor(c * scale + 0.5));
    return q.x | q.y << 9 | q.z << 18 | uint(e + 15) << 27;
}
public float3 unpack_rgb9e5(uint v) { return float3(v & 511, v >> 9 & 511, v >> 18 & 511) * exp2(float(int(v >> 27) - 24)); }

// Three values of 0 to 1. Ten bits each, because an albedo's error grows by 1 / (1 - albedo) between bright walls.
public uint pack_unorm10(float3 v) { uint3 q = uint3(round(saturate(v) * 1023)); return q.x | q.y << 10 | q.z << 20; }
public float3 unpack_unorm10(uint v) { return float3(v & 1023, v >> 10 & 1023, v >> 20 & 1023) / 1023.0; }
