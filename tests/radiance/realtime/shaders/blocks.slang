// Runs the building blocks of gi_math over many inputs; blocks_test.cpp compares the results with known answers.
import gi;
import gi_math;

struct Params { RWStructuredBuffer<float4> result; uint count; uint seed; }
ParameterBlock<Params> params;

[shader("compute")][numthreads(64, 1, 1)]
void sizes(uint i : SV_DispatchThreadID)
{
    params.result[i] = i == 0 ? float4(kSpacing, kRays, kTileSlots, kAimed) : float4(kWideSpacing, kTileWords, 0, 0);
}

float3 random_direction(uint i)
{
    float2 u = float2(to_unit(hash(i, params.seed)), to_unit(hash(i, params.seed + 77)));
    float z = 1 - 2 * u.x, r = sqrt(max(0.0, 1 - z * z));
    return float3(r * cos(2 * kPi * u.y), r * sin(2 * kPi * u.y), z);
}

// x: distance after a round trip, y: largest coordinate outside [0,1], zw: the map coordinates.
[shader("compute")][numthreads(64, 1, 1)]
void octahedral(uint i : SV_DispatchThreadID)
{
    float3 d = random_direction(i);
    if (i < 8) d = normalize(float3(i & 1 ? 1 : -1, i & 2 ? 1 : -1, i & 4 ? 1 : -1));
    else if (i < 14) { d = 0; d[(i - 8) % 3] = i < 11 ? 1 : -1; }
    float2 p = oct_encode(d);
    params.result[i] = float4(length(oct_decode(p) - d), max(max(p.x, p.y) - 1, -min(p.x, p.y)), p);
}
[shader("compute")][numthreads(64, 1, 1)]
void octahedral_texels(uint i : SV_DispatchThreadID) { params.result[i] = float4(oct_decode((float2(i % 8, i / 8) + 0.5) / 8), 0); }

// Crossing an edge of the map must not jump: the middle of a texel's outer edge, and the same edge of the texel that
// oct_wrap names as its neighbour, are one direction. x: distance between the two, yz: the neighbour.
[shader("compute")][numthreads(64, 1, 1)]
void octahedral_edges(uint i : SV_DispatchThreadID)
{
    const int size = 16;
    int side = int(i / 16) % 4, at = int(i % 16);
    int2 inside = side == 0 ? int2(0, at) : side == 1 ? int2(size - 1, at) : side == 2 ? int2(at, 0) : int2(at, size - 1);
    int2 step = side == 0 ? int2(-1, 0) : side == 1 ? int2(1, 0) : side == 2 ? int2(0, -1) : int2(0, 1);
    int2 other = oct_wrap(inside + step, size);
    float3 a = oct_decode((float2(inside) + 0.5 + 0.5 * float2(step)) / size), b = oct_decode((float2(other) + 0.5 + 0.5 * float2(step)) / size);
    params.result[i] = float4(length(a - b), float2(other), 0);
}

[shader("compute")][numthreads(64, 1, 1)]
void normals(uint i : SV_DispatchThreadID)
{
    float3 d = random_direction(i);
    params.result[i] = float4(length(unpack_normal(pack_normal(d)) - d), 0, 0, 0);
}

// Environments whose irradiance is known. Projects each with an 8x8 map, as the probes do, and evaluates 64 normals.
// 0: constant 1. 1: 1 + 0.5 z. 2: hemisphere z > 0. 3: clamped cosine around +z. 4: y^2.
float environment(uint kind, float3 d)
{
    switch (kind)
    {
    case 0: return 1;
    case 1: return 1 + 0.5 * d.z;
    case 2: return d.z > 0 ? 1 : d.z == 0 ? 0.5 : 0;  // some quadrature points lie on the boundary
    case 3: return max(d.z, 0);
    default: return d.y * d.y;
    }
}
[shader("compute")][numthreads(64, 1, 1)]
void harmonics(uint i : SV_DispatchThreadID)
{
    uint kind = i / 64;
    Sh3 sh;
    for (uint t = 0; t < 64; ++t)
        for (uint s = 0; s < 64; ++s)
        {
            float3 d = oct_decode((float2(t % 8, t / 8) + (float2(s % 8, s / 8) + 0.5) / 8) / 8);
            sh_add(sh, d, environment(kind, d), 4 * kPi / 4096);
        }
    float3 n = random_direction(i % 64);
    params.result[i] = float4(n, sh_irradiance(sh, n).x);
}

[shader("compute")][numthreads(64, 1, 1)]
void noise(uint i : SV_DispatchThreadID) { params.result[i] = float4(sobol(i, params.seed), r2(i, uint2(hash(params.seed), hash(params.seed + 1)))); }

[shader("compute")][numthreads(64, 1, 1)]
void hemisphere(uint i : SV_DispatchThreadID)
{
    float3 n = random_direction(i / 1024);
    float3 d = sample_cosine(n, sobol(i % 1024, i / 1024));
    params.result[i] = float4(d, dot(n, d));
}

// x: largest relative error of half4, y: of rgb9e5 (against the largest channel), over ten orders of magnitude.
[shader("compute")][numthreads(64, 1, 1)]
void packing(uint i : SV_DispatchThreadID)
{
    float3 c = abs(random_direction(i)) * exp2(float(i % 28) - 12);
    float m = max(c.x, max(c.y, c.z));
    float3 a = abs(unpack_half4(pack_half4(float4(c, 1))).rgb - c) / m, b = abs(unpack_rgb9e5(pack_rgb9e5(c)) - c) / m;
    params.result[i] = float4(max(a.x, max(a.y, a.z)), max(b.x, max(b.y, b.z)), unpack_half4(pack_half4(float4(c, 1))).w, 0);
}

// Running averages with a weight of 1/24, stored in half floats after every step, from 0.98 of their goal. x: goal, y: average
// with round_to_half, z: with the hardware's rounding, both as means over the last 256 of 512 steps.
[shader("compute")][numthreads(64, 1, 1)]
void averages(uint i : SV_DispatchThreadID)
{
    float goal = 0.013 * exp2(float(i) * 0.31), a = goal * 0.98, b = a, sum_a = 0, sum_b = 0;
    for (uint k = 0; k < 512; ++k)
    {
        a = f16tof32(f32tof16(round_to_half(lerp(a, goal, 1.0 / 24), to_unit(hash(i, k))).x));
        b = f16tof32(f32tof16(lerp(b, goal, 1.0 / 24)));
        if (k >= 256) { sum_a += a / 256; sum_b += b / 256; }
    }
    params.result[i] = float4(goal, sum_a, sum_b, 0);
}

// Emission as links keep it, with the largest random number there is. Full emission must stay full, in all three colours.
[shader("compute")][numthreads(64, 1, 1)]
void glow(uint i : SV_DispatchThreadID)
{
    float3 full = float3(9000, 4000, 100) / float(i + 1);
    uint v = pack_glow(i, full, full, 16777215.0 / 16777216.0);
    params.result[i] = float4(v >> 16 & 31, v >> 21 & 63, v >> 27, v & 0xFFFF);
}
