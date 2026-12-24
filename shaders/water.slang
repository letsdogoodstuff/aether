// Water and its waves: how much light passes a stretch of it, and the slope of the surface in metres of the world.
module water;
import common;

public static const float kWaterF0 = 0.02;  // of a refractive index of 1.33
public static const float kFoam = 0.8;      // what foam sends back, of any color

// What passes a way through it. In the color that goes farthest, 2 % is left after clear_depth. What floats in the water sends all
// colors back alike, and the water itself takes some of them away. So the share that deep water sends back is what floats in it over
// both together, and a color goes less far by as much as deep water is darker in it. Shallows so are greener than deep blue water.
public float3 through_water(float3 deep, float clear_depth, float way)
{
    float3 share = deep / max(max(deep.r, max(deep.g, deep.b)), 1e-6);
    return exp(-3.912 / clear_depth * way / max(share, 0.05));
}

// How far along the way through the water the light comes from that it sends back itself, by chance `u`. It has passed the water twice.
public float depth_of_light(float clear_depth, float way, float u)
{
    float k = 2 * 3.912 / clear_depth;
    return min(-log(max(1 - u * (1 - exp(-k * way)), 1e-6)) / k, 0.95 * way);
}

// Waves of many lengths and directions, each with the speed that its length has in deep water. `height`: from trough to crest,
// about; the longest are kLength times as long. `across`: the size of the pixel in the world. What is too fine for it comes back
// as `rough`: the variance of the slopes that are left out.
static const float kLength = 25, kGravity = 9.81;
// After so many seconds every wave is where it was, so that `time` may start again and stays exact in games that run for days.
static const float kRepeats = 1024;  // as in renderer.cpp
static const uint kWaves = 14;
public float2 wave_slope(float2 at, float height, float time, float across, out float rough)
{
    float2 slope = 0;
    rough = 0;
    if (height <= 0) return slope;
    float length = height * kLength, steep = 0.085;
    float angle = 0.6;
    for (uint i = 0; i < kWaves; ++i)
    {
        float2 way = float2(cos(angle), sin(angle));
        float k = 2 * kPi / length;
        // A slow bend across the crests, so that they end somewhere and no pattern repeats.
        float bend = 1.7 * sin(dot(at, float2(-way.y, way.x)) * k * 0.23 + i * 2.1);
        float turns = round(sqrt(kGravity * k) * kRepeats / (2 * kPi)) / kRepeats;  // in a second
        float phase = dot(at, way) * k - 2 * kPi * frac(turns * time) + bend + i * 4.37;
        float seen = exp(-0.5 * square(k * across * 0.6));
        slope += way * (steep * seen * cos(phase));
        rough += steep * steep * 0.5 * (1 - seen * seen);
        length *= 0.77;
        steep *= 0.94;
        angle = 0.6 + 1.3 * sin(float(i + 1) * 2.4);  // most run roughly the same way
    }
    return slope;
}
float square(float v) { return v * v; }

// Value noise, 0 to 1, of cells of one unit.
float corner(int2 at)
{
    uint h = uint(at.x) * 0x9E3779B1 ^ uint(at.y) * 0x85EBCA77;
    h = (h ^ h >> 15) * 0x2C1B3C6D;
    return ((h ^ h >> 12) & 0xFFFF) / 65535.0;
}
float noise(float2 at)
{
    int2 cell = int2(floor(at));
    float2 f = at - floor(at);
    f = f * f * (3 - 2 * f);
    return lerp(lerp(corner(cell), corner(cell + int2(1, 0)), f.x), lerp(corner(cell + int2(0, 1)), corner(cell + int2(1, 1)), f.x), f.y);
}
// How much of the surface foam covers. Waves break where the water is hardly deeper than they are high, and foam drifts on from there,
// until it is about five times as deep. It lies in patches that go to and fro.
public float foam_on(float2 at, float depth, float height, float amount, float time, float across)
{
    height = max(height, 0.01);
    return patches_of_foam(at, 1 - depth / (5 * height), height, amount, time, across);
}
// `edge`: 1 where it lies densely, 0 where it ends.
float patches_of_foam(float2 at, float edge, float height, float amount, float time, float across)
{
    if (amount <= 0 || edge <= 0) return 0;
    float turn = 2 * kPi * time;
    at /= height * 4;
    float patches = 0.6 * noise(at + 0.7 * float2(cos(turn / 8), sin(turn / 8))) + 0.4 * noise(at * 2.7 + 0.5 * float2(sin(turn / 4), cos(turn / 4)));
    float soft = 0.2 + saturate(across / (height * 4));
    return saturate(amount) * smoothstep(-soft, soft, edge * (0.85 + 0.15 * sin(turn / 4 + at.x * 0.7 + at.y * 0.4)) - patches);
}

// What drifts with a stream. A river turns, and what is carried round a bend for long is torn apart. So a pattern goes along for a
// few seconds, from behind its place to before it, and then starts anew elsewhere. Two of them take turns: each does so while unseen.
struct Drift
{
    float2 shift[2];
    float share[2];  // together 1
    __init(float2 stream, float speed, float height, float time)
    {
        // Three of the longest waves far. A power of two, so that whole numbers of them fit into kRepeats.
        float period = exp2(clamp(round(log2(max(height, 0.01) * kLength * 3 / max(speed, 1e-3))), 0, 5));
        for (uint k = 0; k < 2; ++k)
        {
            float turn = time / period + 0.5 * k, along = frac(turn);
            uint again = uint(turn) % uint(kRepeats / period);
            share[k] = 1 - abs(2 * along - 1);
            shift[k] = stream * (period * (along - 0.5)) + float2(again * 0.37 % 1, again * 0.73 % 1) * 50 + k * 17;
        }
    }
}
// wave_slope and foam_on for water that flows with `stream` on a level, in metres per second; `speed`: the same everywhere on it.
public float2 flowing_slope(float2 at, float2 stream, float speed, float height, float time, float across, out float rough)
{
    if (all(stream == 0)) return wave_slope(at, height, time, across, rough);
    Drift d = Drift(stream, speed, height, time);
    float other;
    float2 slope = d.share[0] * wave_slope(at - d.shift[0], height, time, across, rough);
    slope += d.share[1] * wave_slope(at - d.shift[1], height, time, across, other);
    return slope * rsqrt(square(d.share[0]) + square(d.share[1]));  // as steep as one alone
}
public float flowing_foam(float2 at, float2 stream, float speed, float depth, float height, float amount, float time, float across)
{
    if (all(stream == 0)) return foam_on(at, depth, height, amount, time, across);
    if (amount <= 0 || depth >= 5 * max(height, 0.01)) return 0;
    Drift d = Drift(stream, speed, height, time);
    return d.share[0] * foam_on(at - d.shift[0], depth, height, amount, time, across) + d.share[1] * foam_on(at - d.shift[1], depth, height, amount, time, across);
}

// A sheet of water that falls.
public static const float kSheet = 0.1;  // metres it is thick where it starts
public static const float kMilky = 0.7;  // so much of the light does not pass it, for the air it has torn into it
public struct Sheet
{
    public float thick;  // metres. The same water goes through it every second, so it gets thinner the faster it is
    public float white;  // how much of it is foam
    public float there;  // 0 beyond its sides, and near 0 in the gaps that it tears into
    public float went;   // metres down since the picture before, `passed` seconds ago
}
// It has left its upper edge with `speed` and fallen `drop` metres since, or less than 0 if that is not known: then it keeps its speed and
// `y` says where it is. `u`: from 0 to 1 across it, `width` metres.
public Sheet falling_sheet(float u, float width, float y, float speed, float drop, float time, float passed, float across)
{
    // Streaks are what has left the edge within kBeat seconds. They fall as the water does, which draws them out as it gets faster.
    const float kWide = 0.09, kBeat = 0.11;
    speed = max(speed, 0.05);
    float now = sqrt(square(speed) + 2 * kGravity * max(drop, 0)), since = drop < 0 ? -y / speed : (now - speed) / kGravity;
    float beats = round(kRepeats / kBeat / 64) * 64 / kRepeats;  // in a second. They come round after 64
    float2 cell = float2(u * width / kWide, (since - time) * beats);
    float n = 0.6 * noise_round(cell) + 0.4 * noise_round(cell * float2(2.3, 2));
    float fast = saturate(now / 8), blurred = smoothstep(0.3, 1.0, across / kWide);  // too fine for the pixel, which shows the mean of it
    Sheet s;
    s.thick = kSheet * speed / now;
    s.white = lerp(0.5, 1, fast) * lerp(smoothstep(lerp(0.6, 0.15, fast), lerp(0.85, 0.5, fast), n), lerp(0.06, 0.84, fast), blurred);
    // Slow water holds together. Where it tears, thin gaps open between the streaks.
    float gap = 0.3 * fast;
    s.there = lerp(smoothstep(gap - 0.07, gap + 0.03, n), 1 - 0.083 * square(square(fast)), blurred);
    float side = u >= 0 && u <= 1 ? min(u, 1 - u) * width : 1e3;
    s.there = max(s.there, 0.004) * smoothstep(0, 0.12, side - 0.3 * n);
    s.went = passed * (drop < 0 ? speed : max(now - 0.5 * kGravity * passed, 0));
    return s;
}
// As noise, and it comes round after 64 cells of y.
float noise_round(float2 at)
{
    int2 cell = int2(floor(at));
    float2 f = at - floor(at);
    f = f * f * (3 - 2 * f);
    int2 y = int2(cell.y, cell.y + 1) & 63;
    return lerp(lerp(corner(int2(cell.x, y.x)), corner(int2(cell.x + 1, y.x)), f.x), lerp(corner(int2(cell.x, y.y)), corner(int2(cell.x + 1, y.y)), f.x), f.y);
}

// Where a fall arrives, `far` metres away; `away`: the direction from there, `fell`: how high it is, in metres.
// Foam that is driven off:
public static const float kDriven = 0.6;  // metres per second
public float driven_foam(float2 at, float2 away, float far, float fell, float height, float amount, float time, float across)
{
    float edge = 1.3 * (1 - far / (0.4 + 0.25 * fell));
    if (amount <= 0 || edge <= 0) return 0;
    height = max(height, 0.03);  // the water is churned up, however calm the rest of it may be
    Drift d = Drift(away * kDriven, kDriven, height, time);
    return d.share[0] * patches_of_foam(at - d.shift[0], edge, height, amount, time, across) + d.share[1] * patches_of_foam(at - d.shift[1], edge, height, amount, time, across);
}
// And small waves that run off, on top of those that are there.
public void driven_waves(float2 at, float2 away, float far, float fell, float time, float across, inout float2 slope, inout float rough)
{
    float reach = 1.5 + 0.5 * fell;
    if (far >= reach) return;
    float length = 0.45, dies = square(1 - far / reach);
    for (uint i = 0; i < 3; ++i)
    {
        float k = 2 * kPi / length, turns = round(sqrt(kGravity * k) * kRepeats / (2 * kPi)) / kRepeats;  // in a second
        // Crests that wander, so that they are no lines along the foot.
        float phase = far * k - 2 * kPi * frac(turns * time) + 3 * noise(at * 1.3 + i * 7.7) + i * 2.1;
        float seen = exp(-0.5 * square(k * across * 0.6)), steep = 0.16 * dies;
        slope += away * (steep * seen * cos(phase));
        rough += steep * steep * 0.5 * (1 - seen * seen);
        length *= 0.62;
    }
}
