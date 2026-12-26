// Visible geometry, as far as it is opaque.
import common;
import brdf;
import geometry;

// A layer of ground, see aether/terrain/ground.h. w: roughness, scale in metres, the seed of its borders, 0.
struct Ground { float4 color, second, knobs, emissive; }  // knobs: grain, strata, bump
struct Params { Geometry geometry; Texture3D<float4> noise; SamplerState noise_sampler; StructuredBuffer<Ground> layers; }
ParameterBlock<Params> params;

[shader("vertex")]
Varyings transform(uint vertex : SV_VertexID, uint number : SV_InstanceID, uint first : SV_StartInstanceLocation) { return place(params.geometry, vertex, first + number); }

struct Targets
{
    uint2 normal : SV_Target0;     // packed normal, instance + 1
    float4 albedo : SV_Target1;    // w: 0 if only the camera sees it
    float4 surface : SV_Target2;   // roughness, metallic, occlusion from a texture, how far the normal turns (pack_turns)
    float4 emissive : SV_Target3;  // times exposure
    float2 motion : SV_Target4;    // to the previous position, in pixels, y down
}

Targets shade(Varyings i, Material m, float3 tint)
{
    Targets o;
    Look l = look(params.geometry, i, m, tint);
    o.normal = uint2(pack_normal(l.normal), i.instance + 1);
    o.albedo = float4(l.base, params.geometry.hides(i));
    o.surface = float4(l.rough_metal, l.open, pack_turns(l.turns));
    o.emissive = float4(min(l.emissive * params.geometry.frame.exposure, 65000), 0);
    o.motion = i.motion(params.geometry.frame.size);
    return o;
}

[shader("fragment")]
Targets opaque(Varyings i) { return shade(i, params.geometry.material(i), 1); }

// Surfaces with holes. Of those that let light through, what does not; glass_pass.slang draws the rest.
Targets holed(Varyings i, float4 tint)
{
    Material m = params.geometry.material(i);
    float opacity = m.base_color.a * params.geometry.alpha(i, m, tint.a);
    if (opacity < (m.emissive.w >= 0 ? m.emissive.w : kCovers) || opacity <= 0) discard;
    return shade(i, m, tint.rgb);
}
[shader("fragment")]
Targets cut(Varyings i) { return holed(i, 1); }

// The same for meshes with vertex colours.
[shader("vertex")]
Tinted transform_tinted(uint vertex : SV_VertexID, uint number : SV_InstanceID, uint first : SV_StartInstanceLocation) { return place_tinted(params.geometry, vertex, first + number); }
[shader("fragment")]
Targets opaque_tinted(Tinted i) { return shade(i.at, params.geometry.material(i.at), i.color.rgb); }
[shader("fragment")]
Targets cut_tinted(Tinted i) { return holed(i.at, i.color); }

// ---- Ground: layers painted pixel by pixel, by weights per vertex. All of the pattern lies in the mesh's own coordinates.

struct Layered
{
    Varyings at;
    float4 color : COLOR;
    float3 local : LOCAL;
    float4 first : WEIGHTS0;
    float4 second : WEIGHTS1;
}
[shader("vertex")]
Layered transform_layered(uint vertex : SV_VertexID, uint number : SV_InstanceID, uint first : SV_StartInstanceLocation)
{
    Layered o;
    o.at = place(params.geometry, vertex, first + number);
    Instance n = params.geometry.instances[o.at.instance];
    o.color = params.geometry.vertices.color(n, vertex);
    o.local = params.geometry.vertices.position(n, vertex);
    params.geometry.vertices.weights(n, vertex, o.first, o.second);
    return o;
}

// A tile of the noise is 8 lattice points wide. x: the value, -1 to 1; yzw: how it grows per lattice step. Its mips average
// all four towards 0, so what is finer than the pixels fades to the mean by itself.
float4 noise_at(float3 tiles, float3 dx, float3 dy)
{
    float4 s = params.noise.SampleGrad(params.noise_sampler, tiles, dx, dy);
    return float4(s.r * 2 - 1, (s.gba - 0.5) * 4);
}
// Rotations, so that the repeats of the tiles and their lattices do not line up.
static const float3x3 kTurn = float3x3(0.8, 0.36, -0.48, -0.6, 0.48, -0.64, 0.0, 0.8, 0.6);
static const float3x3 kTwice = mul(kTurn, kTurn);
// Which way each layer's border is pushed by the noise.
static const float3 kPush[8] = {
    float3(0.58, 0.58, 0.58), float3(-0.58, 0.58, -0.58), float3(0.58, -0.58, -0.58), float3(-0.58, -0.58, 0.58),
    float3(0.95, -0.2, 0.24), float3(-0.2, 0.95, 0.24), float3(0.24, -0.2, -0.95), float3(-0.9, -0.44, 0.0),
};

struct Painted { float3 albedo; float rough; float3 slope; float3 emissive; }

// The two reads every pixel makes, of the layer's noise at its broad scale and at a quarter of it. At the usual scale they also
// move the borders and bend the bands, so ground of the usual kinds costs two reads wherever no border is near.
static const float kUsualScale = 2.5;
struct Tones { float4 broad, patch; }
Tones tones(float scale, float3 p, float3 dx, float3 dy)
{
    const float per = 1 / (8 * scale);
    Tones n;
    n.broad = noise_at(mul(kTurn, p) * per, mul(kTurn, dx) * per, mul(kTurn, dy) * per);
    n.patch = noise_at(mul(kTwice, p) * (per * 4) + 0.31, mul(kTwice, dx) * (per * 4), mul(kTwice, dy) * (per * 4));
    return n;
}

void paint(inout Painted o, Ground layer, float part, float3 p, float3 dx, float3 dy, float near, Tones usual)
{
    const float scale = layer.second.w, per = 1 / (8 * scale);
    const float3 p1 = mul(kTurn, p), x1 = mul(kTurn, dx), y1 = mul(kTurn, dy);
    Tones n = usual;
    if (abs(scale - kUsualScale) > 0.01) n = tones(scale, p, dx, dy);
    const float4 broad = n.broad, patch = n.patch;
    float3 colour = lerp(layer.color.rgb, layer.second.rgb, saturate(0.5 + 0.9 * broad.x + 0.35 * patch.x));
    // Slopes, turned back into the mesh's frame.
    float3 slope = mul(broad.yzw, kTurn) * 0.06 + mul(patch.yzw, kTwice) * 0.08;
    if (near > 0 && (layer.knobs.x > 0 || layer.knobs.z > 0))
    {
        const float fine = per * 30;
        const float4 grain = noise_at(p1 * fine + 0.67, x1 * fine, y1 * fine) * near;
        colour *= 1 + layer.knobs.x * 0.5 * grain.x;
        slope += mul(grain.yzw, kTurn) * (0.1 + 0.4 * layer.knobs.x);
    }
    if (layer.emissive.w > 0)
    {
        // Broad patches of lighter and darker, a few metres across, a little warmer or cooler, and on unbanded ground
        // smaller tufts too. Every term is as often above 1 as below, so the ground keeps its colour from far away.
        const float3 warm = float3(0.06, 0.006, -0.06) * clamp(2 * broad.z, -1.0, 1.0);
        const float shade = 0.24 * clamp(2.5 * broad.x, -1.0, 1.0) + 0.24 * (1 - layer.knobs.y) * clamp(2.5 * patch.x, -1.0, 1.0);
        colour *= 1 + layer.emissive.w * (shade + warm);
    }
    if (layer.knobs.y > 0)
    {
        // Bands of rock that follow the height, bent and unevenly spaced, there on about half of the rock. Not on level
        // ground, where a height is no stripe, and gone before a band gets as thin as two pixels.
        const float3 face = cross(dx, dy);  // of the mesh, not of the picture
        const float level = abs(face.y) / max(length(face), 1e-20);
        const float here = saturate(0.5 - 2.5 * usual.broad.x) * saturate((0.9 - level) * 4) * saturate(2 - 14 * max(abs(dx.y), abs(dy.y)));
        const float y = p.y + 0.55 * usual.broad.x + 0.12 * usual.patch.x;
        const float2 turn = float2(3.1 * y + 2.5 * usual.broad.z, 6.9 * y + 1.7 - 1.5 * usual.broad.z);
        const float2 wave = sin(turn), rise = cos(turn);
        colour *= 1 + layer.knobs.y * 0.32 * here * clamp(1.6 * (wave.x + 0.7 * wave.y), -1.0, 1.0);
        slope.y += layer.knobs.y * 0.04 * here * (rise.x + rise.y);
    }
    o.albedo += part * colour;
    o.rough += part * layer.color.w;
    o.slope += (part * layer.knobs.z * 2) * slope;
    o.emissive += part * layer.emissive.rgb;
}

[shader("fragment")]
Targets opaque_layered(Layered i)
{
    Material m = params.geometry.material(i.at);
    const float3 p = i.local;
    const float3 dx = ddx(p) * params.geometry.footprint, dy = ddy(p) * params.geometry.footprint;
    float3 smooth = normalize(i.at.normal);
    // The geometric normal decides which side is seen, as in look().
    const float3 away = params.geometry.frame.orthographic() ? params.geometry.frame.forward.xyz : i.at.world - params.geometry.frame.eye.xyz;
    const float3 facing = cross(ddy(i.at.world), ddx(i.at.world));
    if (dot(facing, smooth) * dot(facing, away) > 0) smooth = -smooth;

    float w[8] = { i.first.x, i.first.y, i.first.z, i.first.w, i.second.x, i.second.y, i.second.z, i.second.w };
    int first = 0, second = 0;
    float a = w[0], c = 0;
    for (int k = 1; k < m.layer_count; ++k)
    {
        if (w[k] > a) { c = a; second = first; a = w[k]; first = k; }
        else if (w[k] > c) { c = w[k]; second = k; }
    }
    const Tones usual = tones(kUsualScale, p, dx, dy);
    float share = 0;
    if (a - c < 0.6)  // only near a border: farther from it no push of the noise reaches
    {
        // The two heaviest weights, pushed about by noise: tongues of half a metre, their edges ragged in some places and
        // calm in others, and the whole line wandering over metres.
        const float4 fine = noise_at(p / (8 * 0.13), dx / (8 * 0.13), dy / (8 * 0.13));
        const float3 k = kPush[uint(params.layers[m.layer_first + second].knobs.w) & 7] - kPush[uint(params.layers[m.layer_first + first].knobs.w) & 7];
        const float torn = saturate(0.5 + 1.5 * usual.broad.x);
        const float push = 0.14 * dot(usual.patch.yzw, k) + 0.2 * torn * dot(fine.yzw, k) + 0.25 * dot(usual.broad.yzw, k);
        const float over = c - a + m.border * push;
        // As sharp as the pixels allow.
        share = saturate(over / clamp(5 * sqrt(max(dot(dx, dx), dot(dy, dy))), 0.08, 1.0) + 0.5);
    }
    // Fine grain is for close up: all of it to 4 m from the eye, none from 8 m on.
    const float near = params.geometry.frame.orthographic() ? saturate(2 - dot(dx, dx) / 1e-4) : saturate(2 - length(away) / 4);
    Painted o = { float3(0), 0, float3(0), float3(0) };
    if (share < 0.98) paint(o, params.layers[m.layer_first + first], 1 - share, p, dx, dy, near, usual);
    if (share > 0.02) paint(o, params.layers[m.layer_first + second], share, p, dx, dy, near, usual);

    Instance n = params.geometry.instances[i.at.instance];
    const float3 g = transform_normal(n.world, o.slope);
    const float3 normal = normalize(smooth - (g - smooth * dot(g, smooth)));
    const float3 nx = ddx(normal), ny = ddy(normal);
    Targets t;
    t.normal = uint2(pack_normal(normal), i.at.instance + 1);
    t.albedo = float4(o.albedo * i.color.rgb, params.geometry.hides(i.at));
    t.surface = float4(o.rough, 0, 1, pack_turns((dot(nx, nx) + dot(ny, ny)) * params.geometry.footprint * params.geometry.footprint / kPi));
    t.emissive = float4(min(o.emissive * params.geometry.frame.exposure, 65000), 0);
    t.motion = i.at.motion(params.geometry.frame.size);
    return t;
}
