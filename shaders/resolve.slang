// Puts the frame together, averages frames, measures brightness and maps the result to the screen.
import common;
import atmosphere;
import sky;
import air;
import brdf;
import bounced_light;
import lamp_picture;

struct Combine
{
    Frame frame;
    uint4 style;           // bands (0: realistic), local reflection, reserved, reserved
    float4 shade;          // shade tint (linear), weight
    float4 response;       // indirect saturation and gain, highlight softness, reserved
    float4 haze;           // distance tint, weight
    Sky sky;
    Air air;
    StructuredBuffer<float4> state;
    Texture2D<float4> panorama;
    SamplerState clamped;
    Texture2D<float> depth;
    Texture2D<float4> direct;
    Texture2D<float4> indirect;
    Texture2D<float4> emissive;
    RWTexture2D<float2> motion;
    RWTexture2D<float4> sum;  // the average of the frames so far
    Texture2DArray<float4> air_light;  // see air.slang
    Texture2D<float4> clouds;  // at half the size: their light with the air before them, times exposure; w: what passes. Only if sky.cover > 0
    uint average;             // else only this frame
    uint half_floats;         // are in sum, which holds one frame then. 2: rounded up or down by chance
    Texture2D<float4> layer;    // not for `combine`, see glass_pass.slang and specks_draw.slang
    Texture2D<uint4> nearest;
    // Only for `combine_lit`, instead of `indirect`; see bounced.slang.
    Texture2D<uint2> normal;
    Texture2D<float4> albedo;
    Texture2D<float4> surface;
    Texture2D<float4> gathered;
    Texture2D<float4> reflected;
    Texture2D<float2> brdf_table;
    Texture2D<float4> unlit;  // see unlit.slang
    // 0: none of it is in view. 1: `sum` gathers many frames, and the light that it covers is left out: whoever reads the sum divides by what is there.
    // 2: `sum` is of one frame, and has all light but where something opaque of it is. unlit_layer.slang fills those holes, so that whoever makes
    // the picture larger sees no edge there and needs to know nothing of this.
    uint covered;
    uint soft_sun;  // painted hosts with a shadow-casting sun first in the light buffer
    StructuredBuffer<Light> lights;
}
ParameterBlock<Combine> combine_params;

// The alpha of direct light is the first sun's visibility, a single
// ray sample. Reconstruct only this scalar. Filtering RGB instead would blur
// lettering, normal maps, reflections, lamp pools and the pavement texture.
float3 soften_sun(uint2 pixel, float depth, float4 direct)
{
    Frame frame = combine_params.frame;
    int2 p = int2(pixel), last = int2(frame.size) - 1;
    // Skip continuous sun or shade. A few isolated checks miss the rare
    // visible ray near the umbra and switch the estimate to black for a
    // frame (and conversely near full sun). Eight bilinear reads cover all
    // 24 neighbours in the inner 5 x 5. Each ray gives one of two endpoints
    // of the same sun's visibility, so opposite differences cannot cancel.
    float2 texel = 1.0 / float2(frame.size);
    float2 uv = (float2(pixel) + 0.5) * texel;
    float differences = 0;
    for (int axis = 0; axis < 4; ++axis)
    {
        float2 step = axis == 0 ? float2(1,0) : axis == 1 ? float2(0,1) : axis == 2 ? float2(1,1) : float2(-1,1);
        float2 offset = step * (1.5 * texel);
        differences += abs(combine_params.direct.SampleLevel(combine_params.clamped, uv + offset, 0).a - direct.a)
                     + abs(combine_params.direct.SampleLevel(combine_params.clamped, uv - offset, 0).a - direct.a);
    }
    if (differences < 1e-5) return direct.rgb;
    Light sun = combine_params.lights[0];
    if (sun.type != kDirectional || sun.casts_shadows == 0) return direct.rgb;
    int3 at = int3(p, 0);
    float3 n = unpack_normal(combine_params.normal.Load(at).x);
    float3 l = -sun.direction.xyz;
    float cosine = dot(n, l);
    if (cosine <= 0) return direct.rgb;
    float distance = frame.distance(depth);
    float3 position = frame.position(frame.sample_point(pixel), distance);
    float inverse_tolerance = 1.0 / max(0.002, distance * 0.002);
    float2 weight = 0, visibility = 0;
    float2 center = 0, moment = 0;
    for (int y = -3; y <= 3; ++y)
        for (int x = -3; x <= 3; ++x)
        {
            int3 q = int3(clamp(p + int2(x, y), 0, last), 0);
            float d = combine_params.depth.Load(q);
            if (d <= 0) continue;
            float3 normal = unpack_normal(combine_params.normal.Load(q).x);
            if (dot(normal, l) <= 0) continue;
            // Restrict neighbours to the receiver's plane, including a floor seen at a grazing angle.
            float3 neighbour = frame.position(frame.sample_point(uint2(q.xy)), frame.distance(d));
            float plane = saturate(6 * (dot(normal, n) - 0.8)) * saturate(1.0 - abs(dot(neighbour - position, n)) * inverse_tolerance);
            float2 w = plane * max(float2(2.5, 4.5) - abs(x), 0) * max(float2(2.5, 4.5) - abs(y), 0);
            float v = combine_params.direct.Load(q).a;
            visibility += w * v;
            weight += w;
            center += w.y * float2(x, y);
            moment += w.y * v * float2(x, y);
        }
    if (weight.x < 1) return direct.rgb;
    // A coherent transition has a first moment. There the tighter estimate
    // keeps contact edges. Where the samples alternate without a trend, a
    // broader estimate suppresses grain without touching the receiver's paint.
    float2 amount = visibility / weight;
    float2 slope = (moment - center * amount.y) / weight.y;
    float edge = smoothstep(.075, .31, dot(slope, slope));
    float share = lerp(amount.y, amount.x, edge);
    float4 rm = combine_params.surface.Load(at);
    Surface s = surface_at(frame, pixel, depth, combine_params.normal.Load(at).x, combine_params.albedo.Load(at).rgb,
                           rm.xyz, combine_params.brdf_table, combine_params.clamped);
    float radius = sun.direction.w;
    float highlight = painted_lamp(sun.type, sun.two_sided, sun.right.xyz) ? sun.right.z : 1;
    float3 response = sun.color.rgb * (frame.exposure * cosine) * (s.diffuse / kPi + highlight * specular(s, l, radius * radius / 4, unpack_turns(rm.w)));
    return max(direct.rgb + (share - direct.a) * response, 0);
}

float3 indirect_light(uint2 pixel, float depth)
{
    int3 at = int3(pixel, 0);
    float3 rm = combine_params.surface.Load(at).xyz;
    Surface s = surface_at(combine_params.frame, pixel, depth, combine_params.normal.Load(at).x, combine_params.albedo.Load(at).rgb, rm, combine_params.brdf_table, combine_params.clamped);
    float3 around = combine_params.gathered.Load(at).rgb * rm.z;
    float3 glossy = combine_params.style.y != 0 ? around : combine_params.reflected.Load(at).rgb * open_share(s, rm.z);
    return bounced_light(s, around, glossy, combine_params.frame.exposure);
}

// Shape the incident light before adding self emission. Quantising the
// displayed RGB would also step the ink, reflected signage and skin paint.
// Soft shoulders between bands allow small motion without a one-frame jump.
float3 illustrated_light(int3 at, float depth, float3 direct, float3 indirect)
{
    float4 tint = combine_params.shade;
    float4 response = combine_params.response;
    float3 paint = combine_params.albedo.Load(at).rgb;
    float base = max(luminance(paint), 0.035);
    float sun = max(luminance(direct), 0.0);
    float fill = max(luminance(indirect), 0.0);
    float share = sun / max(sun + fill + base * 0.09, 1e-4);

    // Tint returning *light*, preserving the pigment under neutral light.
    // The grey floor keeps the ratio safe for black metals and ink marks.
    float3 neutral = (paint + 0.075) * (fill / (luminance(paint) + 0.075));
    float3 bounce = max(lerp(neutral, indirect, response.x), 0) * response.y;
    float shade = 1 - smoothstep(0.04, 0.77, share);
    // Treat the dimmest lit planes as a broad pool, with a gentle toe.
    // No light in either channel still produces true black.
    float toe = 1 - smoothstep(0.04, 0.48, fill / base);
    bounce *= lerp(float3(1), tint.rgb, tint.w * shade) * (1 + 0.36 * tint.w * toe);
    // A restrained complement on the key keeps warm pools distinct from
    // the skylight and follows the artist's shadow palette.
    float3 warm = clamp(1 - tint.rgb, -0.22, 0.22);
    float3 key = direct * (1 + warm * (0.81 * tint.w));
    float power = sun / base;
    float intervals = float(combine_params.style.x - 1);
    float position = saturate(power * 0.94) * intervals;
    float band = (floor(position) + smoothstep(0.23, 0.77, frac(position))) / intervals;
    // Preserve dim practical lamps in the first interval instead of
    // cutting away the low end of the light they cast on the pavement.
    float step_gain = clamp((band + 0.125) / (saturate(power * 0.94) + 0.125), 0.82, 1.42);
    float soft_key = 1 - smoothstep(.08, .64, power);
    key *= lerp(1.0, step_gain + 0.51 * soft_key, tint.w * (0.74 + 0.26 * share));
    // Roll off hot highlights without flattening the actual lamps.
    float excess = max(sun - 1.45 * base - 0.06, 0);
    key *= rcp(1 + response.z * excess / (0.34 + base));
    float3 color = key + bounce;
    // Use light from the scene for perspective. In a dark interior this
    // tends to zero instead of introducing a luminous fog in unlit corners.
    float range = combine_params.frame.distance(depth);
    float veil = smoothstep(5.0, 65.0, range) * combine_params.haze.w;
    float room = min(0.56, (fill + sun) * 0.42 / base);
    return lerp(color, room * combine_params.haze.rgb, veil);
}

// The light of the sky at a pixel, which looks along d, as if nothing stood before it. `disk`: with that of the sun.
float3 sky_at(uint2 pixel, float3 d, constexpr bool disk)
{
    Frame frame = combine_params.frame;
    float3 color = clear_sky(combine_params.sky, combine_params.panorama, combine_params.clamped, combine_params.state[0].rgb, d);
    if (disk && dot(d, combine_params.sky.sun.xyz) > combine_params.sky.sun.w && d.y > combine_params.sky.disk.w) color += combine_params.sky.disk.rgb;
    color = min(color * frame.exposure, 65000);
    if (combine_params.sky.cover > 0)
    {
        float4 cloud = combine_params.clouds.SampleLevel(combine_params.clamped, frame.sample_point(pixel) / float2((frame.size + 1) / 2 * 2), 0);
        color = color * cloud.a + cloud.rgb;
    }
    return sky_through_fog(combine_params.air, combine_params.air_light, combine_params.clamped, color, frame.sample_point(pixel) / frame.size, d.y);
}

float3 put_together(uint2 pixel, constexpr bool glass, constexpr bool layered, constexpr bool lit)
{
    Frame frame = combine_params.frame;
    int3 at = int3(pixel, 0);
    float3 color;
    float depth = combine_params.depth.Load(at), hole = combine_params.covered != 0 ? combine_params.emissive.Load(at).a : 0;
    if (depth > 0)
    {
        float4 direct = combine_params.direct.Load(at);
        float3 key = combine_params.soft_sun != 0 ? soften_sun(pixel, depth, direct) : direct.rgb;
        float3 bounce = lit ? indirect_light(pixel, depth) : combine_params.indirect.Load(at).rgb;
        color = (combine_params.style.x != 0 ? illustrated_light(at, depth, key, bounce) : key + bounce)
              + combine_params.emissive.Load(at).rgb;
#ifdef ONLY_DIRECT  // for lamp_memory_test.cpp, which looks at this light alone
        color = combine_params.direct.Load(at).rgb;
#endif
        if (combine_params.air.any())
        {
            float2 p = frame.sample_point(pixel);
            float3 way = frame.view_direction(p);
            float reach = length(way);
            color = through_air(combine_params.air, combine_params.air_light, combine_params.clamped, color, p / frame.size, way.y / reach, frame.distance(depth) * reach / 1000);
        }
    }
    else
    {
        float3 d = normalize(frame.view_direction(frame.sample_point(pixel)));
        color = combine_params.sky.low.w != 0 ? combine_params.emissive.Load(at).rgb : sky_at(pixel, d, true);  // a host drew its own
        // The sky moves with the camera's rotation only.
        float4 now = mul(float4(d, 0), frame.clip_from_world_still), before = mul(float4(d, 0), frame.previous_clip_from_world);
        if (hole == 0) combine_params.motion[pixel] = before.w > 1e-6 && now.w > 1e-6 ? (before.xy / before.w - now.xy / now.w) * float2(0.5, -0.5) * float2(frame.size) : float2(0);
    }
    if (combine_params.covered != 0) color *= combine_params.covered == 1 ? 1 - hole : hole < 1 ? 1 : 0;
    if (layered)
    {
        float4 layer = combine_params.layer.Load(at);
        // Water takes some colors more than others, and many bright specks may add up to more than the layer holds.
#ifndef ONLY_DIRECT  // glass is lit by what GI gathered too
        color = max(color * (1 - layer.a) + min(layer.rgb, 65000), 0);
#endif
        // The image moves with what one sees more of.
        if (glass && layer.a > 0.5)
        {
            uint motion = combine_params.nearest.Load(at).w;
            combine_params.motion[pixel] = float2(f16tof32(motion & 0xFFFF), f16tof32(motion >> 16));
        }
    }
    // What lies over the glass as well. Where there is a hole nothing says how much of that it is, and little is left to cover.
    if (combine_params.covered == 1 && hole < 1) color *= saturate((1 - combine_params.unlit.Load(at).a) / (1 - hole));
    if (combine_params.half_floats != 0) color = min(color, 65000);
    if (combine_params.half_floats == 2)
    {
        // The store would cut the rest off, and what many frames add up to would be a little too dark.
        float3 step = asfloat(max(asuint(color) & 0x7F800000, 0x38800000)) / 1024;  // between neighbouring half floats
        color = floor(color / step + sample_2d(pixel, 61, frame.index).x) * step;
    }
    return color;
}

void store(uint2 pixel, constexpr bool glass, constexpr bool layered, constexpr bool lit)
{
    Frame frame = combine_params.frame;
    if (any(pixel >= frame.size)) return;
    float3 color = put_together(pixel, glass, layered, lit);
    if (combine_params.average != 0 && frame.index > 0) color = lerp(combine_params.sum[pixel].rgb, color, 1.0 / (frame.index + 1));
    combine_params.sum[pixel] = float4(color, 1);
}

[shader("compute")][numthreads(8, 8, 1)]
void combine(uint3 id : SV_DispatchThreadID) { store(id.xy, false, false, false); }

// For what goes by the sky that a backdrop hides, as automatic exposure does: for each cell of the grid of `measure` in display.slang the mean
// light of the sky where a backdrop covers it, to `sum`, and w: how much of the cell that is. Without the sun's disk, which such a
// coarse grid meets or misses.
[shader("compute")][numthreads(8, 6, 1)]
void behind_backdrops(uint3 id : SV_DispatchThreadID)
{
    const uint2 grid = uint2(160, 90);
    if (any(id.xy >= grid)) return;
    Frame frame = combine_params.frame;
    float2 cell = float2(frame.size) / float2(grid), apart = min(cell / 4, 1);
    float3 light = 0;
    uint count = 0;
    for (uint i = 0; i < 16; ++i)
    {
        uint2 pixel = uint2((float2(id.xy) + 0.5) * cell + (float2(i & 3, i >> 2) - 1.5) * apart);
        if (combine_params.depth.Load(int3(pixel, 0)) > 0 || combine_params.emissive.Load(int3(pixel, 0)).a == 0) continue;
        light += max(sky_at(pixel, normalize(frame.view_direction(frame.sample_point(pixel))), false), 0);
        ++count;
    }
    combine_params.sum[id.xy] = float4(light / max(count, 1), count / 16.0);
}
// Radiance mode: the light of the GI and the reflections comes here straight from them.
[shader("compute")][numthreads(8, 8, 1)]
void combine_lit(uint3 id : SV_DispatchThreadID) { store(id.xy, false, false, true); }
// Where surfaces that let light through are in view.
[shader("compute")][numthreads(8, 8, 1)]
void combine_with_glass(uint3 id : SV_DispatchThreadID) { store(id.xy, true, true, false); }
// Where only specks are.
[shader("compute")][numthreads(8, 8, 1)]
void combine_with_specks(uint3 id : SV_DispatchThreadID) { store(id.xy, false, true, false); }

// The same for a single frame, but drawn, so that the specks of specks_draw.slang can follow in the same pass and nothing is stored and
// loaded in between. The second target says where earlier pictures do not count: nowhere yet.
struct Drawn
{
    float4 color : SV_Target0;
    float4 reactive : SV_Target1;
}
[shader("vertex")]
float4 cover(uint number : SV_VertexID) : SV_Position { return float4(number == 1 ? 3 : -1, number == 2 ? 3 : -1, 0, 1); }
[shader("fragment")]
Drawn drawn(float4 position : SV_Position) { return { float4(put_together(uint2(position.xy), false, false, false), 1), 0 }; }
[shader("fragment")]
Drawn drawn_with_glass(float4 position : SV_Position) { return { float4(put_together(uint2(position.xy), true, true, false), 1), 0 }; }
