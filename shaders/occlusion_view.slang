// How the passes of occlusion.slang and those that use its result store it, in 32 bits.
module occlusion_view;

import common;

// One direction of search, whose part can be negative, and the normal there.
public struct Found { public float open; public float3 normal; }
public uint pack_found(float open, float3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    float2 e = n.xy;
    if (n.z < 0) e = (1 - abs(n.yx)) * float2(n.x >= 0 ? 1 : -1, n.y >= 0 ? 1 : -1);
    uint2 q = uint2(int2(round(clamp(e, -1, 1) * 1023.0)) + 1024);
    return uint(round(saturate((open + 1) / 2) * 1023)) | q.x << 10 | q.y << 21;
}
public Found unpack_found(uint v)
{
    float2 e = (float2(v >> 10 & 0x7FF, v >> 21) - 1024.0) / 1023.0;
    float3 n = float3(e, 1 - abs(e.x) - abs(e.y));
    float t = saturate(-n.z);
    n.xy += float2(n.x >= 0 ? -t : t, n.y >= 0 ? -t : t);
    return { (v & 0x3FF) * (2.0 / 1023) - 1, normalize(n) };
}

// The average so far, from -0.6: 14 bits. Frames in it, to 1/2: 6 bits. Distance to 0.3 %: 11 bits. Whether the surface
// moved by itself: 1 bit.
public struct Open { public float open; public float count; public float along; public bool moved; }
public uint pack_open(float open, float count, float along, bool moved = false)
{
    uint far = uint(clamp(log2(max(along, 1e-6)) * 128 + 512, 0, 2047));  // 0.06 m to 4 km
    return uint(round(saturate((open + 0.6) / 1.6) * 16383)) | uint(clamp(count * 2, 0, 63)) << 14 | far << 20 | (moved ? 1u << 31 : 0);
}
public Open unpack_open(uint v)
{
    return { (v & 0x3FFF) * (1.6 / 16383) - 0.6, (v >> 14 & 63) * 0.5, exp2(((v >> 20 & 0x7FF) + 0.5 - 512) / 128), v >> 31 != 0 };
}
