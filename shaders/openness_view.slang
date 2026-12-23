// What openness.slang leaves for each tile of the image, and how a pixel reads it.
module openness_view;
import common;

public static const uint kTile = 8;  // pixels, as in renderer.cpp

// The pixel that stands for its tile changes from frame to frame.
public uint2 tile_offset(uint turn) { return (turn * uint2(3242174889u, 2447445414u) + 0x80000000u) >> 29; }

// Outdoors most rays leave within the steps allowed, but not all. What they would have met is lit as brightly as the sky
// there, by the sun too, so such a place counts as fully open.
static const float kOpen = 0.8;

public float4 pack_openness(float openness, float along, float3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    float2 e = n.z < 0 ? (1 - abs(n.yx)) * float2(n.x >= 0 ? 1 : -1, n.y >= 0 ? 1 : -1) : n.xy;
    return float4(saturate(openness / kOpen), min(along, 65000), e);
}

// From the four tiles around the pixel, as far as they are on the same surface. `packed_normal` as in the G-buffer.
public float openness_at(Texture2D<float4> tiles, Frame frame, uint turn, uint2 pixel, float3 position, float along, float3 n, uint packed_normal)
{
    int2 offset = int2(tile_offset(turn)), last = int2((frame.size + kTile - 1) / kTile) - 1;
    float2 at = float2(int2(pixel) - offset) / kTile, f = frac(at);
    int2 low = clamp(int2(floor(at)), 0, last), high = min(low + 1, last);
    float4 a = tiles.Load(int3(low, 0)), b = tiles.Load(int3(high.x, low.y, 0)), c = tiles.Load(int3(low.x, high.y, 0)), d = tiles.Load(int3(high, 0));
    float4 open = float4(a.x, b.x, c.x, d.x);
    if (all(open >= 1)) return 1;
    float4 there = float4(a.y, b.y, c.y, d.y);
    // Their distance from the pixel's plane. `slope`: along the view ray through each, per unit of distance.
    float4 x = (float2(low.x, high.x).xyxy * kTile + offset.x + 0.5 + frame.jitter.x) * (2.0 / frame.size.x) - 1;
    float4 y = 1 - (float2(low.y, high.y).xxyy * kTile + offset.y + 0.5 + frame.jitter.y) * (2.0 / frame.size.y);
    float4 across = dot(frame.right.xyz, n) * x + dot(frame.up.xyz, n) * y;
    float ahead = dot(frame.forward.xyz, n), start = dot(frame.eye.xyz - position, n);
    float4 off = frame.orthographic() ? start + there * ahead + across : start + there * (ahead + across);
    float2 e = (float2(packed_normal & 0xFFFF, packed_normal >> 16) - 32768.0) / 32767.0;
    float4 turned = abs(float4(a.z, b.z, c.z, d.z) - e.x) + abs(float4(a.w, b.w, c.w, d.w) - e.y);
    float4 w = float4(1 - f.x, f.x, 1 - f.x, f.x) * float4((1 - f.y).xx, f.yy) + 0.01;
    w = select(there > 0, w * saturate(1 - abs(off) / (along * 0.02)) * saturate(1.5 - 2 * turned) + 1e-4, 0);  // 0: sky
    float sum = dot(w, 1);
    return sum > 0 ? dot(w, open) / sum : 1;
}
