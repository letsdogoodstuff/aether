// The built-in texture asset:tiles: ground in tiles of 1 m, with a stronger line every 10 m, as a factor on the base colour.
//
// It is laid out in metres of the world, not by the UVs of the mesh, so tiles are 1 m on ground of any size and go on from one
// piece of ground to the next; lines run at whole metres. It is computed rather than stored: sharp from close by, and far away
// each pixel gets the mean over one and a half times what it covers, or lines would crawl while the camera moves. Its own mean
// is 1 (within 0.1 %), so rays, which see the base colour alone, see the same ground.
module tiles;
import common;

static const float kJoint = 0.005, kLine = 0.011;  // half the width of joints and of every tenth one, m
static const float kShade = 0.5;                   // of both
static const float kTone = 0.065;                  // how much lighter or darker single tiles are, at most

// The share of `wide` around x that lies within `reach` of a whole number; from a whole step on, the share of all.
float4 covered(float4 x, float4 wide, float4 reach)
{
    return clamp(reach + wide / 2 - abs(x - floor(x + 0.5)), 0, min(2 * reach, wide)) / min(wide, 1);
}

// p: metres on the ground. wide: how much of it a pixel covers.
float tiles(float2 p, float2 wide)
{
    wide = max(wide * 1.5, 1e-4);
    float4 c = covered(float4(p, p / 10), float4(wide, wide / 10), float4(kJoint.xx, kLine.xx / 10));
    float2 clear = 1 - max(c.xy, c.zw);

    // The tones of the four tiles that a pixel can touch. Over many tiles they cancel out.
    static const uint2 kStep = uint2(0x9E3779B1, 0x85EBCA77);
    float2 last = floor(p + wide / 2), share = saturate((p + wide / 2 - last) / wide), fades = saturate(1.5 - wide);
    uint2 b = uint2(int2(last)) * kStep, a = b - kStep;
    float4 tones = float4(((uint4(a.x, b.x, a.x, b.x) ^ uint4(a.y, a.y, b.y, b.y)) * 0xC2B2AE3D) >> 24) / 127.5 - 1;
    float2 rows = lerp(tones.xz, tones.yw, share.x);
    float tone = lerp(rows.x, rows.y, share.y) * fades.x * fades.y;

    static const float kClear = 1 - 2 * (0.9 * kJoint + 0.1 * kLine), kMean = kShade + (1 - kShade) * kClear * kClear;
    return (kShade + (1 - kShade + kTone * tone) * clear.x * clear.y) / kMean;
}

// For any surface: seen along the axis that it faces most. dx, dy: how `world` changes to the neighbouring pixels.
public float tiles_on(float3 world, float3 normal, float3 dx, float3 dy)
{
    float3 n = abs(normal), wide = abs(dx) + abs(dy);
    bool flat = n.y >= max(n.x, n.z), side = n.x >= n.z;
    return tiles(flat ? world.xz : side ? world.zy : world.xy, flat ? wide.xz : side ? wide.zy : wide.xy);
}
