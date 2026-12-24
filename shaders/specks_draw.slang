// Draws the specks of specks.slang over the picture, each as a disk that is drawn out along its way.
//
// What glows only adds light, so it needs no order. What is matt covers what is behind it; among each other matt specks have no order
// either, which does not show, since those of one emitter look alike. None is ever thinner than about a pixel and a half: a smaller
// one is drawn that wide and as much fainter, or it would flicker as it passes between the pixels' centres.
import common;
import air;
import specks;

struct Params
{
    Frame frame;
    Air air;
    StructuredBuffer<Emitter> emitters;
    StructuredBuffer<float4> lit;  // of matt ones, in nits: see specks_light.slang
    Texture2D<float> depth;        // only `fly` reads it
    SamplerState clamped;
    Texture2DArray<float4> air_light;
    float2 depth_scale, depth_shift;  // from pixels of the picture to those of the depth
    float around;                     // so many pixels beyond its edge a speck is drawn: 0.5, or kAround for `fly_live`
}
ParameterBlock<Params> params;

static const float kThinnest = 0.7;          // radius in pixels
static const float kAround = 3;
static const float kClear = 0.1, kSeen = 0.4;  // metres from the eye: nearer than the first none is shown, or it would fill the picture

struct Shape
{
    float4 position : SV_Position;
    nointerpolation float4 ends : ENDS;    // of the line in its middle, in pixels
    nointerpolation float4 light : LIGHT;  // times exposure. w: the share that it covers
    nointerpolation float3 body : BODY;    // radius in pixels, distance from the eye and radius in metres
}
float2 to_pixels(float4 clip) { return (clip.xy / clip.w * float2(0.5, -0.5) + 0.5) * float2(params.frame.size); }

// The instance is the emitter's number and, in the last 15 bits, how many numbers it is older than the newest.
[shader("vertex")]
Shape place(uint vertex : SV_VertexID, uint instance : SV_InstanceID, uint first : SV_StartInstanceLocation)
{
    Shape o = {};
    uint which = first + instance, back = which & 0x7FFF;
    Emitter e = params.emitters[which >> 15];
    Speck s = e.speck(back);
    if (!s.alive()) return o;
    Frame frame = params.frame;
    float3 head = e.position(s, s.age), tail = e.falls.w > 0 ? e.position(s, max(s.age - e.falls.w, 0)) : head;
    float along = dot(head - frame.eye.xyz, frame.forward.xyz);
    if (min(along, dot(tail - frame.eye.xyz, frame.forward.xyz)) <= frame.forward.w || along >= frame.right.w) return o;
    float shows = frame.orthographic() ? 1 : smoothstep(kClear, kSeen, along);
    if (shows <= 0) return o;

    float4 clip = mul(float4(head, 1), frame.clip_from_world);
    float2 a = to_pixels(mul(float4(tail, 1), frame.clip_from_world)), b = to_pixels(clip), line = b - a;
    float across = 0.5 * e.size * (1 - s.age / s.life), radius = across * frame.size.y / (2 * length(frame.up.xyz) * (frame.orthographic() ? 1 : along));
    float drawn = max(radius, kThinnest), reach = drawn + params.around, long = length(line);
    // As much light as without the stretch, and without the least size. The soft edge adds 1/12.
    float share = min(kPi * radius * radius / (kPi * (drawn * drawn + 1.0 / 12) + 2 * drawn * long), 1) * shows;
    float2 way = long > 1e-3 ? line / long : float2(1, 0), side = float2(-way.y, way.x);
    static const uint kCorners[6] = { 0, 1, 2, 2, 1, 3 };
    uint corner = kCorners[vertex];
    float2 at = ((corner & 1) != 0 ? b + way * reach : a - way * reach) + side * ((corner & 2) != 0 ? reach : -reach);
    o.position = float4(at / float2(frame.size) * float2(2, -2) + float2(-1, 1), clip.z / clip.w, 1);
    o.ends = float4(a, b);
    o.body = float3(drawn, along, across);

    float covers = e.matt != 0 ? share : 0;
    float3 light = (e.matt != 0 ? params.lit[e.first + back].rgb : e.color.rgb) * (share * frame.exposure);
    if (params.air.any())
    {
        float2 seen = b + frame.jitter;
        float3 to = frame.view_direction(seen);
        float distance = length(to);
        float2 uv = seen / float2(frame.size);
        float3 sent = through_air(params.air, params.air_light, params.clamped, 0, uv, to.y / distance, along * distance / 1000);
        light = light * (through_air(params.air, params.air_light, params.clamped, 1, uv, to.y / distance, along * distance / 1000) - sent) + sent * covers;
    }
    o.light = float4(min(light, 65000), covers);
    return o;
}

// Of the pixel's centre from the line in its middle, in pixels.
float away(Shape i)
{
    float2 line = i.ends.zw - i.ends.xy, p = i.position.xy - i.ends.xy;
    return length(p - line * saturate(dot(p, line) / max(dot(line, line), 1e-6)));
}
// How much of the pixel it covers.
float covered(Shape i) { return saturate(i.body.x + 0.5 - away(i)); }
// It sinks into surfaces. Where the depth has fewer pixels than the picture, and other places in them each time, the edges of what stands
// before it are weighed from the four that are nearest.
float in_front(Shape i)
{
    float2 at = i.position.xy * params.depth_scale + params.depth_shift - 0.5, corner = floor(at), f = at - corner;
    int2 last = int2(round(float2(params.frame.size) * params.depth_scale)) - 1;
    float shows = 0;
    for (int k = 0; k < 4; ++k)
    {
        int2 step = int2(k & 1, k >> 1);
        float2 w = select(step != 0, f, 1 - f);
        if (w.x * w.y <= 0) continue;  // three of them, if there are as many
        float depth = params.depth.Load(int3(clamp(int2(corner) + step, 0, last), 0));
        shows += w.x * w.y * (depth > 0 ? saturate((params.frame.distance(depth) - i.body.y) / max(2 * i.body.z, 1e-4) + 0.5) : 1);
    }
    return shows;
}

// Over the layer of glass_pass.slang, or over a finished picture.
[shader("fragment")]
float4 fly(Shape i) : SV_Target0
{
    float covers = covered(i) * in_front(i);
    if (covers <= 0) discard;
    return i.light * covers;
}

// Onto a picture of a moving view, which is put together with earlier ones. Those do not count where a speck is, as far as it shows,
// nor where it is among the neighbours of a pixel: those bound what earlier pictures may add there (temporal.slang), so its light of a
// moment ago would stay beside it. So it leaves no trail, and nothing needs to know where it came from. Its own edge is smooth already.
struct Onto
{
    float4 color : SV_Target0;
    float4 reactive : SV_Target1;
}
[shader("fragment")]
Onto fly_live(Shape i)
{
    float distance = away(i), front = in_front(i);
    float covers = saturate(i.body.x + 0.5 - distance) * front;
    float reactive = saturate(i.body.x + kAround - distance) * front * saturate(16 * max(i.light.r, max(i.light.g, i.light.b)) + i.light.a);
    if (reactive <= 0) discard;
    return { i.light * covers, reactive };
}
