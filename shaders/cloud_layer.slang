// One layer of thick clouds, and the light in it, as a ray from the eye sees them. docs/research/clouds.md has the sources and
// what was measured. The shape is that of Schneider (SIGGRAPH 2015): a map of cover and kind, a tiling 3D noise for the heaps,
// and a finer one that frays their edges. The light is summed up so that it conserves energy (Hillaire, SIGGRAPH 2016).
//
// Lengths are kilometres. As for the sky, the eye is kEyeHeight above the ground wherever the camera is.
module cloud_layer;
import common;
import atmosphere;
import sky;
import air;

static const float kLayerBottom = 1.5, kLayerTop = 3.5;
static const float kDense = 30;          // extinction per km where a cloud is densest
static const float kMapRepeat = 48;      // as in clouds.cpp
// The other noises repeat every 15.2 and 0.8 km, the first every 3.8 km upwards. They are turned against the map and each other, or repeats would line up along the
// axes. Whole numbers keep them seamless where the map repeats.
static const float2 kBaseTurns = float2(3, 1), kDetailTurns = float2(48, 36);
static const float kFrays = 0.45;        // what the fine noise takes away at most
static const float kOpens = 0.04;        // less cover far away, where one looks through the layer at a slant and gaps would close
// What the ground below sends back. Less than that of the sky (kGroundAlbedo), which Unreal's cloud layer has too: the ground under clouds lies partly in their
// shadow, which is not calculated. With this the shaded sides are as bright as Unreal's.
static const float3 kUnder = float3(0.28, 0.28, 0.28);
static const float kEven = 0.7;          // Cahalan 1994, for stratocumulus over the sea
static const float kFarthest = 120;
static const uint kSunSteps = 4;
static const float kSunReach = 1.2;      // towards the sun; what lies behind hardly matters

public struct CloudLayer
{
    public Sky sky;
    public float4 over;  // where the eye is among the clouds, which the wind moves: east and south
    public StructuredBuffer<float4> state;  // see sky_light.slang
    public Texture2D<float4> panorama;      // of the sky without clouds
    public Texture2D<float4> transmittance;
    public Texture3D<float> base;
    public Texture3D<float> detail;
    public Texture2D<float2> map;
    public SamplerState clamped;
    public SamplerState repeats;

    static float3 turned(float3 q, float2 turns)
    {
        return float3(q.x * turns.x - q.z * turns.y, q.y * length(turns), q.x * turns.y + q.z * turns.x) / kMapRepeat;
    }
    // From 0 to 1. p: from the eye, but y from the ground. away: from the eye. fine: how much of the fine noise
    // counts; without it a cloud is a little too dense, which suits the way to the sun.
    float density(float3 p, float away, float fine)
    {
        float h = (p.y - kLayerBottom) / (kLayerTop - kLayerBottom);
        if (h <= 0 || h >= 1) return 0;
        float3 q = p + float3(over.x, 0, over.y);
        float2 here = map.SampleLevel(repeats, q.xz / kMapRepeat, 0);
        // The level: up to 1 it is where the map begins to count. At 1 the coarse noise still leaves a fifth of the sky open, so what is above 1 fills its holes.
        // engine/scene/src/cloud_cover.cpp has the share of the sky that each level covers: whoever changes this shape makes that table anew.
        float cover = saturate(here.x + 2 * min(sky.cover, 1) - 1 - kOpens * smoothstep(5, 30, away));
        float top = lerp(0.3, 0.9, here.y);  // flat ones and tall ones
        float profile = saturate(h / 0.12) * saturate((top - h) / (0.7 * top));
        if (cover * profile <= 0.01) return 0;
        // The fine noise also moves the coarse one about, or edges would stand upright and look drawn out from below.
        float small = fine > 0 ? detail.SampleLevel(repeats, turned(q, kDetailTurns), 0) : 0.5;
        float3 moved = q + (small - 0.5) * fine * float3(0.25, -0.2, -0.15);
        float heaps = base.SampleLevel(repeats, turned(moved, kBaseTurns) * float3(1, 4, 1), 0);
        heaps += (1 - heaps) * max(sky.cover - 1, 0);
        float d = saturate((heaps * sqrt(profile) - (1 - cover)) / cover);
        if (d <= 0 || fine <= 0) return d * d;
        small = lerp(1 - small, small, saturate(h * 5)) * kFrays * fine;  // billows on top, wisps below
        d = saturate((d - small) / (1 - small));
        return d * d;  // thin veils at the edges
    }
    float depth_to_sun(float3 p, float away)
    {
        float depth = 0;
        for (uint i = 0; i < kSunSteps; ++i)
        {
            float a = float(i) / kSunSteps, b = float(i + 1) / kSunSteps, from = a * a * kSunReach, to = b * b * kSunReach;  // finer at first
            depth += density(p + sky.sun.xyz * ((from + to) / 2), away, 0) * (to - from);
        }
        return depth * kDense;
    }

    // Light towards the eye in nits, with the air before it, and what passes of the sky behind (w). d: unit direction. offset: where in
    // a step it looks, 0 to 1.
    public float4 seen(float3 d, float offset, uint most_steps)
    {
        const float r = kGround + kEyeHeight, mu = d.y;
        if (sky.cover <= 0 || to_ground(r, mu) >= 0) return float4(0, 0, 0, 1);
        float2 shells = kGround + float2(kLayerBottom, kLayerTop);
        float2 way = -r * mu + sqrt(max(r * r * (mu * mu - 1) + shells * shells, 0));
        way.y = min(way.y, kFarthest);
        if (way.x >= way.y) return float4(0, 0, 0, 1);
        uint steps = clamp(uint((way.y - way.x) / 0.12), most_steps / 2, most_steps);
        float step = (way.y - way.x) / steps, c = dot(d, sky.sun.xyz);

        // What the sun, the sky above and the ground below bring. The ground sees both of the others.
        float3 lux = sky.light.rgb * sky.scale.rgb;
        float3 sun = lux * sun_transmittance(transmittance, clamped, kGround + (kLayerBottom + kLayerTop) / 2, sky.sun.y);
        float3 above = state[kSkyOnGround].rgb;
        float3 below = kUnder * (above + lux * sun_transmittance(transmittance, clamped, r, sky.sun.y) * max(sky.sun.y, 0) / kPi);

        float3 light = 0;
        float passes = 1, distance = 0;
        for (uint i = 0; i < steps; ++i)
        {
            float t = way.x + (i + offset) * step;
            float3 p = float3(d.x * t, sqrt(r * r + t * t + 2 * r * mu * t) - kGround, d.z * t);
            float dense = density(p, t, 1 - smoothstep(20, 50, t));
            if (dense <= 0) continue;
            // A cloud absorbs nothing, so in even light it sends out just that light.
            float h = (p.y - kLayerBottom) / (kLayerTop - kLayerBottom);
            float behind = density(p - sky.sun.xyz * 0.25, t, 0) * 0.5 * kDense;
            float3 source = sun * scattered(c, depth_to_sun(p, t), behind) + lerp(below, above, 0.25 + 0.5 * h);
            float left = passes * exp(-dense * kDense * step);
            light += source * (passes - left);
            distance += t * (passes - left);
            passes = left;
            if (passes < 0.01) { passes = 0; break; }
        }
        if (passes >= 1) return float4(0, 0, 0, 1);
        // The air in front dims them, and what it sends is the share of the sky's light that lies nearer.
        float3 near = exp(-air_depth(1, sky.haze, mu, distance / (1 - passes))), whole = exp(-air_depth(1, sky.haze, mu, 400));
        float3 sky_there = clear_sky(sky, panorama, clamped, state[0].rgb, d);
        return float4(light * near + sky_there * ((1 - passes) * saturate((1 - near) / max(1 - whole, 1e-4))), passes);
    }
}

// From the eye to the lower part of the layer, where most of a cloud is.
public float way_to_clouds(float up)
{
    const float r = kGround + kEyeHeight, shell = kGround + lerp(kLayerBottom, kLayerTop, 0.3);
    return min(-r * up + sqrt(max(r * r * (up * up - 1) + shell * shell, 0)), kFarthest);
}

float lobe(float g, float c) { return (1 - g * g) / (4 * kPi * pow(max(1 + g * g - 2 * g * c, 1e-4), 1.5)); }
// Sunlight scattered once, and many times, per steradian. before, behind: optical depth towards the sun and away from it. The light
// scattered many times grows with the whole depth and falls evenly through it, as diffusion does. Both are fitted to photons in
// uniform spheres that absorb nothing: within 20 % (rms) for optical diameters from 2 to 80, except straight towards the sun.
// A real cloud is uneven, and light finds the thin places: it sends back as much as an even one of kEven times its depth.
float scattered(float c, float before, float behind)
{
    float deep = kEven * before, all = deep + kEven * behind;
    return lobe(0.846, c) * exp(-before) + lobe(0.275, c) * 3.67 * all / (all + 18.8) * max(1 - 1.417 * deep / (all + 18), 0);
}
