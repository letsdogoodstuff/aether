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
    float edge = 1 - depth / (5 * height);
    if (amount <= 0 || edge <= 0) return 0;
    float turn = 2 * kPi * time;
    at /= height * 4;
    float patches = 0.6 * noise(at + 0.7 * float2(cos(turn / 8), sin(turn / 8))) + 0.4 * noise(at * 2.7 + 0.5 * float2(sin(turn / 4), cos(turn / 4)));
    float soft = 0.2 + saturate(across / (height * 4));
    return saturate(amount) * smoothstep(-soft, soft, edge * (0.85 + 0.15 * sin(turn / 4 + at.x * 0.7 + at.y * 0.4)) - patches);
}
