"""Makes shaders/blue_noise.slang: two masks of 64 x 64 numbers in which neighbours are far apart (void and cluster, R. Ulichney 1993, on a torus).
Usage: tools/blue_noise.py > shaders/blue_noise.slang     About five seconds; the same file every time."""
import math, random

SIZE, WIDTH, REACH = 64, 1.5, 9  # WIDTH: standard deviation of the bell that says how crowded a place is; beyond REACH it is nothing
BELL = [(dy, dx, math.exp(-(dx * dx + dy * dy) / (2 * WIDTH * WIDTH))) for dy in range(-REACH, REACH + 1) for dx in range(-REACH, REACH + 1)]


def mask(seed):
    crowd, taken = [0.0] * SIZE ** 2, [False] * SIZE ** 2

    def put(p, sign):
        y, x = divmod(p, SIZE)
        for dy, dx, much in BELL:
            crowd[(y + dy) % SIZE * SIZE + (x + dx) % SIZE] += sign * much
        taken[p] = sign > 0

    def fullest():
        return max((p for p in range(SIZE ** 2) if taken[p]), key=crowd.__getitem__)

    def emptiest():
        return min((p for p in range(SIZE ** 2) if not taken[p]), key=crowd.__getitem__)

    for p in random.Random(seed).sample(range(SIZE ** 2), SIZE ** 2 // 10):
        put(p, 1)
    while True:  # until the first tenth lies evenly
        p = fullest()
        put(p, -1)
        q = emptiest()
        put(q, 1)
        if p == q:
            break
    rank, first = [0] * SIZE ** 2, [p for p in range(SIZE ** 2) if taken[p]]
    for k in range(len(first) - 1, -1, -1):
        p = fullest()
        put(p, -1)
        rank[p] = k
    for p in first:
        put(p, 1)
    for k in range(len(first), SIZE ** 2):
        p = emptiest()
        put(p, 1)
        rank[p] = k
    assert sorted(rank) == list(range(SIZE ** 2))
    return rank


a, b = mask(2), mask(3)
both = [f"0x{x | y << 12:06x}" for x, y in zip(a, b)]
rows = ",\n".join("    " + ", ".join(both[i:i + 16]) for i in range(0, len(both), 16))
print(f"""// Random numbers that differ most between neighbours. Made by tools/blue_noise.py; change that, not this.
module blue_noise;
import common;

// Two masks, 64 x 64, in the lower and the upper 12 bits.
static const uint kMasks[4096] = {{
{rows}
}};

// As sample_2d, and over frames the same sequence, but any few pixels side by side have numbers that are spread evenly, without a pattern that
// repeats every few pixels. So their mean is nearly right in every single picture, and what is left is grain as fine as a pixel, which
// anti-aliasing takes away. For what is asked once per pixel. Each `dimension` reads another part of the masks.
public float2 blue_2d(uint2 pixel, uint dimension, uint frame)
{{
    uint h = hash(dimension);
    uint2 at = pixel + uint2(h, h >> 6) & 63;
    uint both = kMasks[at.y * 64 + at.x];
    uint2 v = (uint2(both, both >> 12) << 20 | 0x80000) + frame * uint2(3242174889u, 2447445414u);
    return float2(v >> 8) / 16777216.0;
}}""")
